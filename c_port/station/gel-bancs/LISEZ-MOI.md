# Bancs de la Station figés : références du Rust

Écrit par `tools/banc_gel_lisez.py` à la fin de `make geler-bancs-station` (sortie du Rust de la
Station, étape 4 : `c_port/docs/station-sortie-du-rust.md`). Chaque fichier `<module>-<banc>.json.gz`
garde, point de mesure par point de mesure, ce que la **Station Rust seule** a donné aux deux places
du banc ; `make gel-bancs-station` rejoue chaque banc avec la **Station C seule** et juge chaque
point contre ce fichier (`tools/banc_gel.py`). Un fichier dont la SHA-256 n'est pas celle d'en bas
est refusé. `jeux-chaines/` : jeux de données du banc des chaînes, écrits par
`station-chaines-oracle --jeux` (relus au gel : ils doivent être identiques).

- Commande : `make geler-bancs-station au commit 77dbe8128, deux passages identiques (le second sous libfaketime, +25 h) ; reseau-hub.json.gz refait au commit e8024131a (masque_requete), deux passages identiques (dont un à +25 h) ; reseau-api.json.gz refait au commit 69c91c47b (attente du second relevé de la machine), deux passages identiques (dont un à +25 h) ; appairage-apply.json.gz, chaines.json.gz et cli-cli.json.gz refaits au commit 1874d08d2 (valeurs fictives, PR « B » ; chaines.json.gz avec le scénario rinex-nom), Station Rust seule aux deux places, deux passages identiques octet pour octet (le second, banc et stations à +25 h) ; les autres références viennent du programme Rust de SHA-256 6d9f7b93eb4a323ebdd45f43afbec580db339e2cb30b1781653bd29b2839bb47 ; reseau-api.json.gz refait au commit 7f97d58ef (valeurs fictives, PR « B » : pages de l'interface servies, dont la traduction corrigée), Station Rust seule aux deux places, deux passages identiques octet pour octet (le second, banc et stations à +25 h) ; appairage-apply.json.gz, chaines.json.gz et cli-cli.json.gz viennent du programme Rust de SHA-256 34fc8f65d1495c022192edeb94249775f3d4bb5f354d9df18f8e8f2d03630857 (commit 1874d08d2) ; reseau-api.json.gz et cli-cli.json.gz refaits au commit 4cd8d64e4 (lot Station 5 : commentaire d'en-tête de crates/charte/charte.css changé par main, #410), Station Rust seule aux deux places, deux passages identiques octet pour octet (le second, banc et stations à +25 h) ; les autres références viennent des programmes Rust nommés plus haut et du programme de SHA-256 fd80956dba390c310a347332bc560f34ad22c00607adcc9592ec226579ee7c5f (commit 7f97d58ef)`
- Commit des sources : `4cd8d64e43b628cbec828a5c6c457960f852860d` (sources propres ; seules les deux références refaites diffèrent)
- Date (UTC) : 2026-12-19 07:41:42
- rustc : `rustc 1.100.1 (20ddd0171 2026-11-25)`
- Programme Rust : `rtkc-station`, SHA-256 `f6732f84706220d2c24552a75e123372693b5d2e6b4f75bc1d402c103c839c30`

| Fichier | Points |
| --- | ---: |
| `appairage-apply.json.gz` | 336 |
| `chaines.json.gz` | 88 |
| `cli-baux.json.gz` | 43 |
| `cli-cli.json.gz` | 1780 |
| `cli-firmware.json.gz` | 280 |
| `jeux-chaines/rtcm.bin` | — |
| `jeux-chaines/rtcm.idx` | — |
| `jeux-chaines/rtcm2.bin` | — |
| `jeux-chaines/rtcm2.idx` | — |
| `jeux-chaines/sbf.bin` | — |
| `jeux-chaines/sbf.idx` | — |
| `jeux-chaines/ubx.bin` | — |
| `jeux-chaines/ubx.idx` | — |
| `majour-maintfw.json.gz` | 55 |
| `majour-majour.json.gz` | 77 |
| `majour-manuelle.json.gz` | 139 |
| `majour-rxjob.json.gz` | 193 |
| `miseenroute.json.gz` | 345 |
| `reseau-alertes.json.gz` | 94 |
| `reseau-api.json.gz` | 766 |
| `reseau-hub.json.gz` | 184 |

SHA-256 :

```
22ef758070dd7d93905c5912449ece5e10f26e264aa888dfcf0be78d37e212a2  appairage-apply.json.gz
ba8f3716874278770fda74ebf2ff54dc5c84a45a6b062e4c9682cf6507b20902  chaines.json.gz
cb2a0d8647f1604d2d49fde22c7b483a99bd566a49b9c0d2b5cdee822c9c82b4  cli-baux.json.gz
d717c1b24d8e019465cda7339fd33a82d9fc25c62974236652694b358719cd3e  cli-cli.json.gz
f9512b970781e85ab21916bb12c3c6b95e814180a214a75dcce12e93954dd69f  cli-firmware.json.gz
ef5338fe3d6df0833a031aaa8b8d1e385ec89b886da2b0dfaf1b22fe8b3793aa  jeux-chaines/rtcm.bin
3caadd1e19a7a71d72cc8e7c69e39533bc847f9b031d5031fdc28ebeb676b085  jeux-chaines/rtcm.idx
c092e89a0b79e19ff5e8d5d90a06a8c0e1e3cfa71f69dd2fafaedf75d5a5a79a  jeux-chaines/rtcm2.bin
684400d439252e28bbbc5da595872212bcc7ad8e385a560c5932b3a304e6eee5  jeux-chaines/rtcm2.idx
bc8d4674bdc9b736a053b5fdb7d3437a7c9f22e325e960d8c9bae712d3c750fc  jeux-chaines/sbf.bin
f9331f9499ad6c3d21a4fe07c7e0bbdb88cba58acf6246339f441e1e77325800  jeux-chaines/sbf.idx
9a4f13f78cae027ced28a658e84e8c6b564399feb43b742b5b7062a5da48001d  jeux-chaines/ubx.bin
d8e44faa19b05e94b385fe3b1f00d6d7b9bd453fd34c8948c4485ef1fda95460  jeux-chaines/ubx.idx
3d3097e2204201b4912f4344c48f9bdc83fa9db37e5635021a996e100bb56532  majour-maintfw.json.gz
12a0379c10ec7bb9d28fd73a0690a95a9a3e21512844ad8170f6ebad21c3d6ba  majour-majour.json.gz
6993fe8d42be0da198f55898d70f8326e0e54708278723aaa496dba4a63185ec  majour-manuelle.json.gz
f40268897714b1e3ce4a1b9c0c67ac702007b3956b94d9580d01cbebf09be3e9  majour-rxjob.json.gz
0d70b5fc377366b18c98c45731ab9853373b05e84a8525ef85c3b35c52547e53  miseenroute.json.gz
2635b68acda1cee945b8ed1b1d551d758cda89c6255fa6880ea4bfac4c963caa  reseau-alertes.json.gz
48c14b0c5053368960d13cd2e323b683a09577a25f2bf9127c8bef5d8a2505e3  reseau-api.json.gz
5f0c6e5d9a0da2fe302ba08f29f907e7a2f0f9f426c9b3893e2423c650cf4069  reseau-hub.json.gz
```
