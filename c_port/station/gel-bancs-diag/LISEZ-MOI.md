# Bancs de la Station figés : références du Rust

Écrit par `tools/banc_gel_lisez.py` à la fin de `make geler-bancs-station` (sortie du Rust de la
Station, étape 4 : `c_port/docs/station-sortie-du-rust.md`). Chaque fichier `<module>-<banc>.json.gz`
garde, point de mesure par point de mesure, ce que la **Station Rust seule** a donné aux deux places
du banc ; `make gel-bancs-station` rejoue chaque banc avec la **Station C seule** et juge chaque
point contre ce fichier (`tools/banc_gel.py`). Un fichier dont la SHA-256 n'est pas celle d'en bas
est refusé. `jeux-chaines/` : jeux de données du banc des chaînes, écrits par
`station-chaines-oracle --jeux` (relus au gel : ils doivent être identiques).

- Commande : `make geler-banc-diag-station`
- Commit des sources : `c881dce8c47244bf2d1ba1e1e7f8d8f6797b3cf1`
- Date (UTC) : 2026-12-17 15:23:22
- rustc : `rustc 1.100.1 (20ddd0171 2026-11-25)`
- Programme Rust : `rtkc-station`, SHA-256 `6d9f7b93eb4a323ebdd45f43afbec580db339e2cb30b1781653bd29b2839bb47`

| Fichier | Points |
| --- | ---: |
| `diag.json.gz` | 482 |

SHA-256 :

```
bae5ff9b835061d520e8eed8aee83ee77a1a81ee8cdff81b20ed007cda6bd653  diag.json.gz
```
