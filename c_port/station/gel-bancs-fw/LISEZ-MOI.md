# Bancs de la Station figés : références du Rust

Écrit par `tools/banc_gel_lisez.py` à la fin de `make geler-bancs-station` (sortie du Rust de la
Station, étape 4 : `c_port/docs/station-sortie-du-rust.md`). Chaque fichier `<module>-<banc>.json.gz`
garde, point de mesure par point de mesure, ce que la **Station Rust seule** a donné aux deux places
du banc ; `make gel-bancs-station` rejoue chaque banc avec la **Station C seule** et juge chaque
point contre ce fichier (`tools/banc_gel.py`). Un fichier dont la SHA-256 n'est pas celle d'en bas
est refusé. `jeux-chaines/` : jeux de données du banc des chaînes, écrits par
`station-chaines-oracle --jeux` (relus au gel : ils doivent être identiques).

- Commande : `make geler-banc-firmware-station`
- Commit des sources : `6f32f51a222216d7b7ed02e3ed3bb91cf6012131`
- Date (UTC) : 2026-12-17 13:14:44
- rustc : `rustc 1.100.1 (20ddd0171 2026-11-25)`
- Programme Rust : `station-majour-oracle`, SHA-256 `b323bc05eea06cabb7a7ae6ed4d11f31d1d471e300f57cbcd7b67ec5061a216c`

| Fichier | Points |
| --- | ---: |
| `majour-firmware.json.gz` | 155 |

SHA-256 :

```
23d91fde328240831da2b146e12b5d6516470d0f4883cc3edd6d444b4aedc75d  majour-firmware.json.gz
```
