//! Script-thread ownership of pending remote characters. No network thread
//! can access the registry. A snapshot alone never activates a game entity.
use super::{
    network::{self, RemotePlayerSnapshot},
    registry::{Change, Phase, Registry},
};
use std::{
    cell::RefCell,
    time::{Duration, Instant},
};

/// Metres: a player of a lower id this near keeps the zone's pedestrians; one this near sees them.
const CROWD_ZONE: f32 = 150.;
const CROWD_NEAR: f32 = 250.;
/// Metres and count: the other players shown here, the nearest first (like other multiplayer
/// platforms, the farther ones stay connected and appear once they come this near).
const PLAYERS_RANGE: f32 = 424.;
const PLAYERS_MOST: usize = 64;

thread_local! { static ROSTER: RefCell<Roster> = RefCell::new(Roster::default()); }

#[derive(Default)]
pub(super) struct Roster {
    actors: std::collections::BTreeMap<u32, super::characters::Actor>,
    entries: Registry<Option<RemotePlayerSnapshot>>,
    last_report: Option<Instant>,
    arrivals: usize,
    departures: usize,
}

impl Roster {
    pub(super) fn pending(&self) -> usize {
        self.entries.count(Phase::Pending)
    }

    #[cfg(test)]
    pub(super) fn target(&mut self, id: u32) -> Option<&RemotePlayerSnapshot> {
        self.entries.get_mut(id)?.data.as_ref()
    }

    pub(super) fn update(&mut self, frame: Option<Vec<RemotePlayerSnapshot>>, now: Instant) {
        let Some(players) = frame else { return };
        // A departure and rejoin may both happen between two script ticks.
        for p in &players {
            if self.entries.get_mut(p.player_id).is_some_and(|s| {
                s.data
                    .as_ref()
                    .is_some_and(|old| old.incarnation != p.incarnation)
            }) {
                self.entries.remove(p.player_id);
                self.departures += 1;
            }
        }
        let present: Vec<_> = players
            .iter()
            .map(|p| (p.player_id, p.name.as_str()))
            .collect();
        for change in self.entries.reconcile(&present) {
            match change {
                Change::Create(_) => self.arrivals += 1,
                Change::Retire(id) => {
                    // Only pending targets exist until a native handle is available.
                    self.entries.remove(id);
                    self.departures += 1;
                }
            }
        }
        for p in players {
            if let Some(slot) = self.entries.get_mut(p.player_id) {
                slot.data = Some(p);
            }
        }
        if (self.arrivals + self.departures > 0 || self.pending() > 0)
            && self
                .last_report
                .is_none_or(|t| now.saturating_duration_since(t) >= Duration::from_secs(5))
        {
            tracing::info!(
                arrivals = self.arrivals,
                departures = self.departures,
                pending = self.pending(),
                "VIEngine: remote position targets on script thread"
            );
            self.arrivals = 0;
            self.departures = 0;
            self.last_report = Some(now);
        }
    }
}

pub(super) fn tick(now: Instant, local: Option<[u64; 2]>) {
    ROSTER.with(|state| {
        if let Ok(mut roster) = state.try_borrow_mut() {
            let Some(frame) = network::try_players(now) else {
                return;
            };
            let me = network::local_player_id();
            let here = super::local_player_position();
            // The crowd of a zone is the game's of its lowest player id; it is told only when someone sees it.
            let (leads, near) = here.map_or((true, false), |pos| {
                let mut leads = true;
                let mut near = false;
                for p in frame.iter().filter(|p| Some(p.player_id) != me) {
                    let [x, y, z] = p.position;
                    let d = (x - pos.x).powi(2) + (y - pos.y).powi(2) + (z - pos.z).powi(2);
                    near |= d <= CROWD_NEAR * CROWD_NEAR;
                    leads &= d > CROWD_ZONE * CROWD_ZONE || me.is_none_or(|me| p.player_id > me);
                }
                (leads, near)
            });
            roster.update(Some(frame), now);
            let Some(local) = local else { return };
            let Some(pos) = here else {
                return;
            };
            let crowd = super::replica::tick_crowd([pos.x, pos.y, pos.z], leads, near, now);
            super::replica::tick_traffic([pos.x, pos.y, pos.z], leads, near, now);
            let ids = roster.entries.ids();
            let mut candidates = Vec::new();
            for id in ids {
                let Some(slot) = roster.entries.get_mut(id) else {
                    continue;
                };
                slot.phase = Phase::Pending;
                if Some(id) == me {
                    continue;
                }
                let Some(p) = slot.data.as_ref() else {
                    continue;
                };
                let [x, y, z] = p.position;
                let distance = (x - pos.x).powi(2) + (y - pos.y).powi(2) + (z - pos.z).powi(2);
                if distance <= PLAYERS_RANGE * PLAYERS_RANGE && p.heading.is_finite() && p.speed.is_finite() {
                    candidates.push((distance, id));
                }
            }
            candidates.sort_unstable_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
            // A pending ticket must keep its pinned storage even after a departure.
            candidates.truncate(PLAYERS_MOST);
            // Players first, then the copies of the pedestrians another game shares.
            let mut wanted: Vec<(u32, Option<RemotePlayerSnapshot>)> =
                candidates.into_iter().map(|(_, id)| (id, None)).collect();
            wanted.extend(crowd.into_iter().map(|(_, w)| (w.player_id, Some(w))));
            let occupants = super::replica::occupant_targets();
            wanted.extend(occupants.iter().map(|(p, _)| (p.player_id, Some(p.clone()))));
            roster.actors.retain(|id, actor| {
                if wanted.iter().any(|(want, _)| want == id) {
                    return true;
                }
                actor.step(None, local, now, None);
                !actor.retired()
            });
            let mut created = false;
            for (id, walker) in wanted {
                let player = walker.is_none();
                let target = walker.or_else(|| {
                    roster
                        .entries
                        .get_mut(id)
                        .and_then(|slot| slot.data.clone())
                });
                if !roster.actors.contains_key(&id) {
                    if created || roster.actors.len() >= PLAYERS_MOST + super::replica::CROWD_SHOWN + super::replica::OCCUPANTS_SHOWN {
                        continue;
                    }
                    created = true;
                }
                let active = roster
                    .actors
                    .entry(id)
                    .or_default()
                    .step(target.as_ref(), local, now, if player { None } else {
                        occupants.iter().find(|(p, _)| p.player_id == id).map(|(_, car)| *car)
                    });
                if active && player {
                    roster.entries.activate(id);
                }
            }
            let shown: Vec<[u64; 2]> = roster.actors.values().filter_map(|a| a.ped()).collect();
            super::replica::tick_world([pos.x, pos.y, pos.z], &shown, now);
        }
    });
}

// Candidate names from the historical client. A unique match proves neither
// the argument layout nor ownership of the async result. Never invoke here.
pub(super) const CANDIDATES: &[(&str, u64)] = &[
    ("GET_ENTITY_HEADING", 0x91D0AAF83DCF226A),
    ("GET_ENTITY_MODEL", 0x6DEF2C9A2589560C),
    ("REQUEST_MODEL", 0x9DB903CF05D701C5),
    ("HAS_MODEL_LOADED", 0x622A2E49ED7C4747),
    ("_CREATE_PED_OUTFIT_VARIANT", 0x84FAC91ED5FE7B56),
    ("DOES_ENTITY_EXIST", 0xD1F0E9882BD42914),
    ("DELETE_ENTITY", 0x42E65B68B32C7387),
    ("SET_ENTITY_COORDS_NO_OFFSET", 0x53E25C7ADC65CCAE),
    ("SET_ENTITY_HEADING", 0xBA3B9AE430D463F9),
    ("TASK_GO_STRAIGHT_TO_COORD", 0xB0E190742894A84B),
    ("SET_ENTITY_VISIBLE", 0x37B27ED0E86B4B03),
    ("SET_ENTITY_VISIBLE_REAL", 0x7CD027BC15860A21),
    ("RESET_ENTITY_ALPHA", 0xB88626548BB4610B),
    ("SET_ENTITY_AS_MISSION_ENTITY", 0xF7D1A79123E63D77),
    ("SET_BLOCKING_OF_NON_TEMPORARY_EVENTS", 0x9268240B607556B2),
    ("SET_PED_KEEP_TASK", 0xF043FD1068E2C789),
    ("GET_VEHICLE_MODEL_FROM_ITEM", 0x745232A5EAF4CDBF),
    ("CREATE_ITEMSET", 0xCCDFF9A55E50E9F7),
    ("DESTROY_ITEMSET", 0xEFAB646D8ED43960),
    ("GET_ITEMSET_SIZE", 0x539FE756AA0D1C8A),
    ("GET_INDEXED_ITEM_IN_ITEMSET", 0xF05489EDD8A5D1D3),
    ("GET_ENTITIES_NEAR_POINT", 0xF9ACE1E1A64A83B4),
    ("GET_VEHICLE_FROM_INDEXED_ITEM", 0xE8C8E64C1A873751),
    ("IS_VEHICLE_SEAT_FREE", 0x355B131B1FAD3E4E),
    ("TASK_ENTER_VEHICLE", 0xB92F63573DF1AF55),
    ("IS_PED_IN_VEHICLE", 0xD86446245C11B5F8),
    ("SET_ENTITY_VELOCITY", 0x91692E90E3664484),
    ("DELETE_VEHICLE", 0x73B58F071DF56F62),
];

pub(super) fn report(hits: &[super::scan::Hit]) {
    for &(name, hash) in CANDIDATES {
        let matches = hits.iter().filter(|h| h.hash == hash).count();
        tracing::info!(
            name,
            matches,
            "VIEngine: native character candidate, signature unverified"
        );
    }
}
