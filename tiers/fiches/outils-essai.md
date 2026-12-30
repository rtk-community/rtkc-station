<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Outils de construction et d'essai

Ils servent dans la CI ou sur la machine d'un développeur. Ils ne sont jamais livrés, ni appelés par une
installation ordinaire. Une installation avec `--from-source` emploie les compilateurs.

| Outil | Version | Licence |
|---|---|---|
| gitleaks | 8.30.1, dans `.github/workflows/station.yml` | MIT, lue |
| cargo-deny | 0.22.3, dans `.github/workflows/station.yml` | MIT OR Apache-2.0, lues |
| playwright-core | 1.63.0, dans `.github/workflows/station.yml` | Apache-2.0, lue |
| clang, lld, gcc, make, valgrind, libfaketime, QEMU, mmdebstrap, outils de disque | celle d'Ubuntu ou de Debian | non vérifié |
| Chrome | celui de la machine de CI | non vérifié |
| Rust et ses paquets | `rust-toolchain.toml` et les `Cargo.lock` | [`docs/tiers-rust.md`](../../docs/tiers-rust.md), contrôlées par cargo-deny |

« Lue » : dans le fichier de licence du projet, à l'étiquette de cette version, le 29/12/2026.
