//! Tables engendrées depuis la bibliothèque standard de Rust (sous-commande `tables-casse`) :
//! classes des caractères pour la règle du sigma final de `str::to_lowercase` (Unicode
//! `Case_Ignorable` et `Cased`, non exposées par Rust), lues par sondage :
//! - `c` + « Σ » finit par « ς » ⇔ `c` est `Cased` et pas `Case_Ignorable` ;
//! - « Α » + `c` + « Σ » finit par « ς » ⇔ `c` est `Case_Ignorable`, ou `Cased`.
//!
//! Classe 1 : `Case_Ignorable` (sauté) ; classe 2 : `Cased` non `Case_Ignorable` ; 0 : autre.

pub fn tables_casse() {
    let class = |c: char| -> u8 {
        let p1 = format!("{c}Σ").to_lowercase().ends_with('ς');
        let p2 = format!("Α{c}Σ").to_lowercase().ends_with('ς');
        if p2 && !p1 {
            1
        } else if p1 {
            2
        } else {
            0
        }
    };
    let mut ranges: Vec<(u32, u32, u8)> = Vec::new();
    for cp in 0..=0x10FFFFu32 {
        let Some(c) = char::from_u32(cp) else { continue };
        // « Σ » lui-même : Cased ; sa classe se lit comme celle des autres.
        let k = class(c);
        if k == 0 {
            continue;
        }
        match ranges.last_mut() {
            Some(r) if r.1 + 1 == cp && r.2 == k => r.1 = cp,
            _ => ranges.push((cp, cp, k)),
        }
    }
    println!("/* SPDX-License-Identifier: AGPL-3.0-or-later");
    println!(" * Copyright (C) 2024-2026 Jean-Charles Lavaux */");
    println!("/* Engendré par oracle-station-diag (`station-diag-oracle tables-casse`) depuis la bibliothèque");
    println!(" * standard de Rust : classes de la règle du sigma final de `str::to_lowercase` (1 :");
    println!(" * Case_Ignorable, 2 : Cased). Ne pas modifier à la main. */");
    println!("static const struct {{ uint32_t lo, hi; uint8_t k; }} ST_CASSE[] = {{");
    for (lo, hi, k) in &ranges {
        println!("    {{0x{lo:x}, 0x{hi:x}, {k}}},");
    }
    println!("}};");
}
