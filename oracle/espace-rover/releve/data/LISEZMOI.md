# Grilles altimétriques de l'IGN

- `raf20.bin` : RAF20, France continentale, NGF-IGN69 → RGF93 v2b (version 2021).
- `rac23.bin` : RAC23, Corse, NGF-IGN78 → RGF93 v2b.

Source : IGN (Institut national de l'information géographique et forestière),
https://geodesie.ign.fr/index.php?page=grilles, par les GeoTIFF de PROJ-data
(`fr_ign/fr_ign_RAF20.tif`, SHA-256 `dc0cc2a38f0ea1029fe72cca3b5b7ed6dfe7e1db2a8d8482b7326ce3d6f25605` ;
`fr_ign/fr_ign_RAC23.tif`, SHA-256 `075c061558c091f0e188256d62523e95b00deb90e2436550581f041b60811bab`),
téléchargés le 5 novembre 2026. Licence Ouverte Etalab 2.0
(https://www.etalab.gouv.fr/licence-ouverte-open-licence/) : réutilisation libre, source à citer.

Converties sans changer une valeur par `scripts/grilles-ign.py` (format décrit dans le script et
dans `src/geoide.rs`).
