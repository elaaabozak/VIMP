//! Résolution hachage -> gestionnaire des natives du titre (build 1.0.2.1).
//!
//! Chaque gestionnaire de native a la même forme dans le code du titre :
//! prologue sûr, `cmp dword [rcx+10h], 0`, `js stub`, corps, et un `stub` qui
//! écrit le hachage 64 bits (`movabs rcx, HASH ; mov [rax], rcx ; jmp corps`).
//! Le hachage se lit donc directement dans le code. Cette analyse est pure :
//! elle ne lit que l'octet tampon qu'on lui donne et ne modifie rien.

/// Un gestionnaire trouvé : son hachage et son offset dans le tampon analysé.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Hit {
    pub hash: u64,
    pub start: usize,
}

/// Longueur d'une instruction de prologue connue pour être indépendante de la
/// position, 0 sinon.
fn prologue_insn(p: &[u8]) -> usize {
    let g = |i: usize| p.get(i).copied().unwrap_or(0);
    if (0x50..=0x57).contains(&g(0)) {
        return 1;
    }
    if g(0) == 0x41 && (0x50..=0x57).contains(&g(1)) {
        return 2;
    }
    if g(0) == 0x48 && g(1) == 0x83 && g(2) == 0xEC {
        return 4;
    }
    if g(0) == 0x48 && g(1) == 0x81 && g(2) == 0xEC {
        return 7;
    }
    if g(0) == 0xC5 && (g(1) == 0xF8 || g(1) == 0x78) && g(2) == 0x29 {
        let modrm = g(3);
        if (modrm & 7) != 4 || g(4) != 0x24 {
            return 0;
        }
        return match modrm >> 6 {
            1 => 6,
            2 => 9,
            0 => 5,
            _ => 0,
        };
    }
    if g(0) == 0x48 && g(1) == 0x8D && g(2) == 0x6C && g(3) == 0x24 {
        return 5;
    }
    if g(0) == 0x48 && g(1) == 0x8D && g(2) == 0xAC && g(3) == 0x24 {
        return 8;
    }
    0
}

fn prologue_reaches(b: &[u8], start: usize, cmp: usize) -> bool {
    let mut p = start;
    while p < cmp {
        let n = prologue_insn(&b[p..]);
        if n == 0 {
            return false;
        }
        p += n;
    }
    p == cmp
}

fn rel32(b: &[u8], at: usize) -> i64 {
    i32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]]) as i64
}

/// Parcourt `b` et rend les gestionnaires dont le hachage est dans `wanted`.
pub fn scan(b: &[u8], wanted: &[u64]) -> Vec<Hit> {
    let mut wanted = wanted.to_vec();
    wanted.sort_unstable();
    scan_with(b, |hash| wanted.binary_search(&hash).is_ok())
}

/// Every handler in `b`, whatever its hash (the native study hooks them all).
pub fn scan_all(b: &[u8]) -> Vec<Hit> {
    scan_with(b, |_| true)
}

fn scan_with(b: &[u8], keep: impl Fn(u64) -> bool) -> Vec<Hit> {
    let mut out = Vec::new();
    if b.len() < 256 {
        return out;
    }
    let end = b.len() - 32;
    let mut p = 64usize;
    while p < end {
        let this = p;
        p += 1;
        // movabs r64, imm64
        if (b[this] != 0x48 && b[this] != 0x49) || (b[this + 1] & 0xF8) != 0xB8 {
            continue;
        }
        let hash = u64::from_le_bytes(b[this + 2..this + 10].try_into().unwrap());
        if !keep(hash) {
            continue;
        }
        let q = this + 10;
        // mov [reg], reg
        if (b[q] & 0xF8) != 0x48 || b[q + 1] != 0x89 || b[q + 2] >= 0x40 {
            continue;
        }
        let tgt = if b[q + 3] == 0xE9 {
            q as i64 + 8 + rel32(b, q + 4)
        } else if b[q + 3] == 0xEB {
            q as i64 + 5 + b[q + 4] as i8 as i64
        } else {
            continue;
        };
        if tgt < 64 || tgt as usize >= this || this - tgt as usize > 0x40000 {
            continue;
        }
        let tgt = tgt as usize;
        // le `js` juste avant le corps
        let (js, js_dest) = if b[tgt - 2] == 0x78 {
            (tgt - 2, tgt as i64 + b[tgt - 1] as i8 as i64)
        } else if b[tgt - 6] == 0x0F && b[tgt - 5] == 0x88 {
            (tgt - 6, tgt as i64 + rel32(b, tgt - 4))
        } else {
            continue;
        };
        if js_dest > this as i64 || this as i64 - js_dest > 8 {
            continue;
        }
        // cmp dword ptr [rcx+10h], 0 peu avant le js
        let Some(cmp) = (js.saturating_sub(12)..=js.saturating_sub(4))
            .rev()
            .find(|&c| b[c..c + 4] == [0x83, 0x79, 0x10, 0x00])
        else {
            continue;
        };
        // début de fonction : aligné sur 16 octets, peu au-dessus du cmp
        let mut start = None;
        let mut soft = None;
        let mut a = cmp & !15usize;
        for _ in 0..6 {
            if a < 16 {
                break;
            }
            if prologue_reaches(b, a, cmp) {
                start = Some(a);
            }
            if b[a - 1] == 0xCC && a != cmp {
                if start.is_none() {
                    soft = Some(a);
                }
                break;
            }
            a -= 16;
        }
        let Some(start) = start.or(soft) else { continue };
        out.push(Hit { hash, start });
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Un gestionnaire synthétique de la forme décrite en tête de module.
    fn handler(hash: u64) -> Vec<u8> {
        let mut b = vec![0xCC; 0x40];
        b.resize(0x40, 0xCC); // le début de fonction est aligné sur 0x40
        b.extend([0x53]); // push rbx
        b.extend([0x48, 0x83, 0xEC, 0x20]); // sub rsp, 0x20
        b.extend([0x83, 0x79, 0x10, 0x00]); // cmp dword [rcx+10h], 0
        let js = b.len();
        b.extend([0x78, 0x00]); // js stub (corrigé plus bas)
        let body = b.len();
        b.extend([0x90; 10]); // corps
        b.extend([0xC3]);
        let stub = b.len();
        b.extend([0x48, 0x8B, 0x06]); // mov rax, [rsi]
        b.extend([0x48, 0xB9]); // movabs rcx, hash
        b.extend(hash.to_le_bytes());
        b.extend([0x48, 0x89, 0x08]); // mov [rax], rcx
        let jmp = b.len();
        b.extend([0xEB, 0x00]); // jmp corps
        b[js + 1] = (stub - (js + 2)) as u8;
        b[jmp + 1] = (body as i64 - (jmp as i64 + 2)) as i8 as u8;
        b.resize(b.len() + 0x100, 0xCC);
        b
    }

    #[test]
    fn a_handler_is_found_by_its_hash() {
        let mut image = vec![0xCC; 0x100];
        image.extend(handler(0x9DB9_03CF_05D7_01C5));
        let hits = scan(&image, &[0x9DB9_03CF_05D7_01C5]);
        assert_eq!(hits.len(), 1);
        assert_eq!(hits[0].start, 0x100 + 0x40);
    }

    #[test]
    fn only_the_wanted_hashes_are_reported() {
        let mut image = vec![0xCC; 0x100];
        image.extend(handler(0x1111_1111_1111_1111));
        assert!(scan(&image, &[0x2222_2222_2222_2222]).is_empty());
    }

    #[test]
    fn noise_and_short_buffers_give_nothing() {
        assert!(scan(&[0x90; 100], &[1]).is_empty());
        assert!(scan(&vec![0x48; 4096], &[1]).is_empty());
    }
}
