//! Registre des entités natives distantes, par identifiant serveur.
//!
//! Logique pure, sans accès au jeu : elle décide seulement quelles entités
//! créer ou retirer. L'exécution (appels natifs) reste dans `native_entities`,
//! sur le thread de script. Une entité passe par trois états :
//! en attente (création demandée), active (entité du jeu existante),
//! en retrait (départ du joueur : l'entité doit être supprimée avant que
//! l'identifiant puisse servir de nouveau).

use std::collections::HashMap;

/// Plafond d'entités gérées (aligné sur la limite du parseur réseau).
pub const MAX_ENTITIES: usize = 64;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Phase {
    Pending,
    Active,
    Retired,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Change {
    /// Une entrée en attente vient d'être ouverte : créer l'entité du jeu.
    Create(u32),
    /// L'entité doit être supprimée, puis `remove` appelé.
    Retire(u32),
}

pub struct Slot<T> {
    pub name: String,
    pub phase: Phase,
    pub data: T,
}

pub struct Registry<T> {
    slots: HashMap<u32, Slot<T>>,
}

impl<T> Default for Registry<T> {
    fn default() -> Self {
        Self { slots: HashMap::new() }
    }
}

impl<T: Default> Registry<T> {
    /// Compare les joueurs présents au registre et rend les changements.
    ///
    /// - un joueur nouveau ouvre une entrée en attente (jamais deux pour le même identifiant) ;
    /// - un joueur absent retire son entrée ;
    /// - un identifiant recyclé (autre nom) retire l'ancienne entrée ;
    /// - un joueur qui revient alors que son ancienne entité n'est pas encore
    ///   supprimée n'est pas recréé avant `remove` (pas de doublon).
    pub fn reconcile(&mut self, present: &[(u32, &str)]) -> Vec<Change> {
        let mut changes = Vec::new();
        for (id, slot) in self.slots.iter_mut() {
            if slot.phase == Phase::Retired {
                continue;
            }
            match present.iter().find(|(p, _)| p == id) {
                Some((_, name)) if *name == slot.name => {}
                _ => {
                    slot.phase = Phase::Retired;
                    changes.push(Change::Retire(*id));
                }
            }
        }
        for (id, name) in present {
            if self.slots.contains_key(id) || self.slots.len() >= MAX_ENTITIES {
                continue;
            }
            self.slots.insert(
                *id,
                Slot { name: (*name).to_owned(), phase: Phase::Pending, data: T::default() },
            );
            changes.push(Change::Create(*id));
        }
        changes.sort_by_key(|c| match c {
            Change::Retire(id) | Change::Create(id) => (matches!(c, Change::Create(_)), *id),
        });
        changes
    }
}

impl<T> Registry<T> {
    pub fn get_mut(&mut self, id: u32) -> Option<&mut Slot<T>> {
        self.slots.get_mut(&id)
    }
    /// Libère l'entrée une fois l'entité du jeu supprimée.
    pub fn remove(&mut self, id: u32) -> Option<Slot<T>> {
        self.slots.remove(&id)
    }
    pub fn activate(&mut self, id: u32) {
        if let Some(slot) = self.slots.get_mut(&id) {
            if slot.phase == Phase::Pending {
                slot.phase = Phase::Active;
            }
        }
    }
    pub fn ids(&self) -> Vec<u32> {
        let mut ids: Vec<u32> = self.slots.keys().copied().collect();
        ids.sort_unstable();
        ids
    }
    pub fn len(&self) -> usize {
        self.slots.len()
    }
    pub fn count(&self, phase: Phase) -> usize {
        self.slots.values().filter(|s| s.phase == phase).count()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_new_player_is_created_once() {
        let mut r = Registry::<()>::default();
        assert_eq!(r.reconcile(&[(7, "Ana")]), vec![Change::Create(7)]);
        assert!(r.reconcile(&[(7, "Ana")]).is_empty());
        assert_eq!(r.len(), 1);
    }

    #[test]
    fn a_departure_retires_and_blocks_a_duplicate_until_removed() {
        let mut r = Registry::<()>::default();
        r.reconcile(&[(7, "Ana")]);
        r.activate(7);
        assert_eq!(r.reconcile(&[]), vec![Change::Retire(7)]);
        // Retour immédiat : l'ancienne entité n'est pas encore supprimée.
        assert!(r.reconcile(&[(7, "Ana")]).is_empty());
        assert_eq!(r.count(Phase::Retired), 1);
        r.remove(7);
        assert_eq!(r.reconcile(&[(7, "Ana")]), vec![Change::Create(7)]);
    }

    #[test]
    fn a_recycled_id_retires_the_old_entity_first() {
        let mut r = Registry::<()>::default();
        r.reconcile(&[(3, "Ana")]);
        assert_eq!(r.reconcile(&[(3, "Bob")]), vec![Change::Retire(3)]);
        r.remove(3);
        assert_eq!(r.reconcile(&[(3, "Bob")]), vec![Change::Create(3)]);
    }

    #[test]
    fn two_players_are_independent_and_the_cap_holds() {
        let mut r = Registry::<()>::default();
        let names: Vec<String> = (0..80).map(|i| format!("p{i}")).collect();
        let present: Vec<(u32, &str)> = names.iter().enumerate().map(|(i, n)| (i as u32, n.as_str())).collect();
        let changes = r.reconcile(&present);
        assert_eq!(changes.len(), MAX_ENTITIES);
        assert_eq!(r.len(), MAX_ENTITIES);
    }

    #[test]
    fn a_full_reset_retires_everyone() {
        let mut r = Registry::<()>::default();
        r.reconcile(&[(1, "a"), (2, "b")]);
        let mut gone = r.reconcile(&[]);
        gone.sort_by_key(|c| format!("{c:?}"));
        assert_eq!(gone, vec![Change::Retire(1), Change::Retire(2)]);
    }
}
