//! Session-scoped data from Launch Server. Lua sources stay in memory and are never
//! treated as local paths or executed on the transport thread ([`super::lua`] runs them).
use anyhow::{Result, ensure};
use std::collections::BTreeMap;
use std::sync::{Arc, Mutex};

#[derive(Debug, Clone)]
pub struct Script {
    pub name: String,
    pub source: Arc<str>,
}
#[derive(Default)]
struct Resources {
    pending: BTreeMap<String, Vec<Script>>,
    active: BTreeMap<String, Vec<Script>>,
    /// Those still running from before a lost connection, until the server tells them again.
    kept: BTreeMap<String, Vec<Script>>,
}
static RESOURCES: Mutex<Resources> = Mutex::new(Resources {
    pending: BTreeMap::new(),
    active: BTreeMap::new(),
    kept: BTreeMap::new(),
});

pub fn snapshot() -> Option<BTreeMap<String, Vec<Script>>> {
    Some(RESOURCES.try_lock().ok()?.active.clone())
}
pub(crate) fn reset() {
    super::network::reset_character_menu();
    super::lua::reset();
    if let Ok(mut state) = RESOURCES.lock() {
        *state = Resources::default();
    }
}
/// The connection is lost and waited for: the scripts go on, with what the player chose in them.
pub(crate) fn connection_lost() {
    super::lua::connection_lost();
    RESOURCES.lock().unwrap_or_else(|e| e.into_inner()).lost();
}
/// The server told all its resources again: those it did not are stopped.
pub(crate) fn synced() {
    let gone = RESOURCES.lock().unwrap_or_else(|e| e.into_inner()).forget_kept();
    for name in gone {
        super::lua::stop(&name);
    }
    super::lua::synced();
}
fn component(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 128
        && s != "."
        && s != ".."
        && s.bytes()
            .all(|c| c.is_ascii_alphanumeric() || b"_.-".contains(&c))
}
pub(super) fn decode_bytes(data: &str) -> Result<Vec<u8>> {
    ensure!(
        data.len() <= 8 * 1024 * 1024 && data.len() % 4 == 0,
        "Invalid Lua payload length"
    );
    let body = data.strip_suffix("==").or(data.strip_suffix('=')).unwrap_or(data);
    let mut buffer = Vec::with_capacity(data.len() / 4 * 3);
    let (mut bits, mut held) = (0u32, 0u32);
    for c in body.bytes() {
        let six = match c {
            b'A'..=b'Z' => c - b'A',
            b'a'..=b'z' => c - b'a' + 26,
            b'0'..=b'9' => c - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            _ => anyhow::bail!("Invalid Lua payload"),
        };
        bits = bits << 6 | u32::from(six);
        held += 6;
        if held >= 8 {
            held -= 8;
            buffer.push((bits >> held) as u8);
        }
    }
    Ok(buffer)
}
fn decode(data: &str) -> Result<Arc<str>> {
    ensure!(data.len()<=1024*1024,"Lua file too large");
    let buffer=decode_bytes(data)?;
    let text = std::str::from_utf8(&buffer)?.trim_start_matches('\u{feff}');
    ensure!(
        !text.contains('\0') && !text.starts_with('\u{1b}'),
        "Expected Lua text"
    );
    Ok(Arc::from(text))
}
pub(crate) fn receive(fields: &[&str]) -> Result<()> {
    let mut state = RESOURCES
        .lock()
        .map_err(|_| anyhow::anyhow!("resource lock unavailable"))?;
    state.apply(fields)
}
impl Resources {
    fn lost(&mut self) {
        self.pending.clear();
        self.kept.append(&mut self.active);
    }
    fn forget_kept(&mut self) -> Vec<String> {
        std::mem::take(&mut self.kept).into_keys().collect()
    }
    /// Whether these very files run already, from before a lost connection.
    fn runs(&mut self, name: &str, files: &[Script]) -> bool {
        self.kept.remove(name).is_some_and(|old| {
            old.len() == files.len() && old.iter().zip(files).all(|(a, b)| a.name == b.name && a.source == b.source)
        })
    }
    fn apply(&mut self, fields: &[&str]) -> Result<()> {
        let name = *fields
            .get(1)
            .ok_or_else(|| anyhow::anyhow!("Missing resource name"))?;
        ensure!(component(name), "Invalid resource name");
        match fields {
            ["CSCRIPT", _, path, data] => {
                ensure!(
                    path.len() <= 256 && path.ends_with(".lua") && path.split('/').all(component),
                    "Invalid Lua filename"
                );
                let source = decode(data)?;
                let mut count = 0;
                let mut size = source.len();
                for file in self.pending.values().chain(self.active.values()).flatten() {
                    count += 1;
                    size += file.source.len();
                }
                ensure!(
                    count < 512 && size <= 8 * 1024 * 1024,
                    "Resource budget exceeded"
                );
                let files = self.pending.entry(name.into()).or_default();
                ensure!(!files.iter().any(|f| f.name == *path), "Duplicate Lua file");
                files.push(Script {
                    name: path.to_string(),
                    source,
                });
            }
            ["CSTART", _] => {
                let files = self
                    .pending
                    .remove(name)
                    .ok_or_else(|| anyhow::anyhow!("No staged files"))?;
                let kept = self.kept.contains_key(name);
                let runs = self.runs(name, &files);
                #[cfg(not(test))]
                if !runs {
                    if kept {
                        super::lua::stop(name);
                    }
                    super::lua::start(name, files.clone());
                }
                let _ = (kept, runs);
                self.active.insert(name.into(), files);
            }
            ["CSTOP", _] => {
                self.pending.remove(name);
                #[cfg(not(test))]
                super::lua::stop(name);
                self.active.remove(name);
                self.kept.remove(name);
            }
            _ => anyhow::bail!("Malformed resource message"),
        }
        Ok(())
    }
}
#[test]
fn lua_payloads_decode() {
    assert_eq!(&*decode("").unwrap(), "");
    assert_eq!(&*decode("YQ==").unwrap(), "a");
    assert_eq!(&*decode("w6k=").unwrap(), "\u{e9}");
    assert_eq!(&*decode("cHJpbnQoJ2EvYj8+Jyk=").unwrap(), "print('a/b?>')");
    assert!(decode("YQ=").is_err() && decode("Y*==").is_err() && decode("G0x1").is_err());
}
#[test]
fn scripts_go_on_through_a_lost_connection() {
    let script = |text: &str| vec![Script { name: "a.lua".into(), source: text.into() }];
    let mut r = Resources::default();
    for name in ["same", "changed", "gone"] {
        r.active.insert(name.into(), script("a"));
    }
    r.lost();
    // Lost again before the server had told everything: nothing is forgotten.
    r.lost();
    assert!(r.active.is_empty() && r.runs("same", &script("a")) && !r.runs("changed", &script("b")));
    assert!(!r.runs("same", &script("a")), "once only: a restart is a restart");
    assert_eq!(r.forget_kept(), ["gone"]);
}
#[test]
fn resource_lifecycle() {
    let mut r = Resources::default();
    assert!(r.apply(&["CSCRIPT", "map", "../bad.lua", "YQ=="]).is_err());
    r.apply(&["CSCRIPT", "map", "config.lua", "YQ=="]).unwrap();
    assert!(r.active.is_empty());
    r.apply(&["CSTART", "map"]).unwrap();
    assert_eq!(&*r.active["map"][0].source, "a");
    r.apply(&["CSTOP", "map"]).unwrap();
    assert!(r.active.is_empty());
}
