# Oracles de parité de la Station figés (sortie du Rust, étapes 5 à 8)

Écrit par `python3 -I station/geler_oracles.py` (`make geler-oracles-station`, avec le Rust) ;
à relire avec `station/gel-oracles/README.md`. Ne pas modifier à la main.

- Commit des sources : `1874d08d29f8799e112399dab5fa13274f5f210f`
- Date : 19/12/2026 05:07 UTC
- Rust : `rustc 1.100.1 (20ddd0171 2026-11-25)`
- Oracles refaits à ce gel : station-appairage, station-chaines, station-diag, station-reseau
- Gardés tels quels du gel précédent (Commit des sources : `3b1b4f6b1a11df8192e84a9145259079f025d873` ; Date : 18/12/2026 00:34 UTC) : station-miseenroute, station-rinex, station-cli, station-socle, station-majour

| Oracle | Fonctions | Cas | Octets du corpus | SHA-256 du corpus | SHA-256 du programme oracle |
| --- | ---: | ---: | ---: | --- | --- |
| `station-miseenroute-oracle` | 10 | 30400 | 35473232 | `4b78ca6c9cde744606ba42fc7e8b08c7e508a211f166857af13de858f5e09628` | `6f92788e54824286b70102c6ff788e7fea6f9b0e92860a486985b1f7b3fbad79` |
| `station-appairage-oracle` | 12 | 48000 | 73823422 | `3c2e50326f58116765e4a2e08f5894d33b8b583c5ec07b3a98bcc3e5dfe8d10f` | `7248df6c1b479bc146c2f01d4ae5ef71caf50ac19b62f5d4c3592bda62803597` |
| `station-rinex-oracle` | 6 | 1076 | 60078771 | `8e3e306631fc2cf4dd90863eaaf02f87faf2e3ce61055db105baf9d209aabc4a` | `ab1f02e966a6a34c5d84772de7a0edcc6eae5d02972853a0ef7be0c4ac2ee7d8` |
| `station-cli-oracle` | 6 | 49000 | 150656333 | `b3a3a67e29cff79b8e131b22a0c353b8d3595e4352680a42732b88116e5d709c` | `9415e619b88772cafe00d8e86ba4cf13d6aa1561d03f745eb85ca9810fcc97f6` |
| `station-chaines-oracle` | 6 | 22000 | 102839983 | `9e2aa460ec1e858c9b04a4cd231e2c3d8001c74c1fa9d92ed66d9b2a84b4534b` | `99c4e708af83f486c0148c777db34f906cde90d3f666418b2b69491c58bcc9c0` |
| `station-diag-oracle` | 45 | 30697 | 207533398 | `4027cb2ece875f82131e16955ee6f88fe5b69d631626845bdd09f995ee09dbe8` | `1e9469e5b7e6798daa2fde124c0e88d78a8005d5f0bba171099dd0eb7ba1096b` |
| `station-reseau-oracle` | 43 | 184300 | 316004644 | `041d17fb8ffd7263bd29aa07aa6332e240415df95a7ba0adf2cb24847b4111f3` | `490b8b34d190a3addb682df4aa7514fa3a4d4be25872afa0d2ddc7c411e480f9` |
| `station-oracle` | 85 | 746437 | 1166641603 | `a52c6adc058660102286e33cfd22e938007656bd8bbb27c53721dc6944aefff7` | `1daa98c45d13636e47f51b10c7038fd3ce916a3ac249202cd8e2edcc92d6a869` |
| `station-majour-oracle` | 32 | 82556 | 524936306 | `e4389fb88b3319904cd682f0ec16f5dd257162c24b5375cebf778af7be9510d0` | `6fab9a9864ce0abd0fde72c32f0683942f9469e8be6982ee3effc327ed05a611` |

Fonctions mises à part :

- `station-socle` : `st_garde_oubli`, sorties seules (l'entrée porte un jeton tiré au hasard par l'oracle Rust à chaque passage (OsRng) ; le générateur C tire les siens d'un tirage à part ; les sorties n'en dépendent pas)
- `station-diag` : `sd_bk_archive` retirée du gel (clés age et archive chiffrée tirées au hasard par l'oracle Rust à chaque passage ; vérifiée sans Rust par l'aller-retour de station-diag/tests/c_bk_archive.c : chiffrer, lister, restaurer et refuser, sur les mêmes 40 arborescences que l'oracle)
- `station-diag` : `sd_bk_run`, sorties seules (l'entrée porte une clé publique age tirée au hasard, par l'oracle Rust comme par le générateur C ; les sorties n'en dépendent pas)

SHA-256 des fichiers figés :

```
96d316c4872ee0b5d30c1e909fbc21fa876709590fe161247bacaa5e5e414545  station-appairage.blocs.tsv
96e696b4acd28c73dd016e0e13d1f040f97e483fe12947b49a2df0bd4ff238d2  station-appairage.sommes.tsv
70392c53cf0ff72a3e0e43eedba7f87d5df235e5c75d5f547c5f7e7d43c5e954  station-chaines.blocs.tsv
3557199bb13083037f52724e731e236fdc192ede55dc0c23f24adba42a47b38b  station-chaines.sommes.tsv
ce43c252496bad59f0da72ec5f8569b9da736e21ff99e2f8cfc827fe6aee339b  station-cli.blocs.tsv
a0e7fc87212541fadae4bffdc2fffcb31105aa7c65ee29c0dc79ace97d63f937  station-cli.sommes.tsv
7974faef82a43096f8d17a6fdea053dfbb04547e170308ce136c22cf46bb4f71  station-diag.blocs.tsv
d389c6404cb7fb5192df887494c22b4384d7b7bdd694ac0cc3703f8480f20e77  station-diag.sommes.tsv
ad5ec57c07d61e2e20669341530892ffa8308ccf3f0d1b652b092bc9fb428da2  station-majour.blocs.tsv
844dea39d703a28e16247b3ed64177705b988989161d93e749a0a60b17bb97d4  station-majour.lus
3df191063fd5c7d515de568b5c16505525c0e786d1c6becb21f7d1e0a7dcee62  station-majour.sommes.tsv
6bcd36890c5f9a11ad9c13d15e7cddaa5f154da1475d13d9a840ad1833b84c46  station-miseenroute.blocs.tsv
5482251f9156f97042651564d29b03a8d8bce7e2afaeeb494f08f325329855b8  station-miseenroute.sommes.tsv
8c1fba37c7f25d31afa516a9b9be2a92cc0aa098b6c9c3d1da8b11ae1e57149a  station-reseau.blocs.tsv
d7dfe9c6555967a484dba69f264807947b87e5fa53e19908dcd7c1740b6730a2  station-reseau.sommes.tsv
87bcde258e3dbb063f1a71812480d405f7059001bb10c09ab812050d29f979a0  station-rinex.blocs.tsv
bbe343622cf155171365e6e1ffdcd9243d0f46f728192f6b44d8c96d0880e59b  station-rinex.instants
154ca953f83871df3032414d5459eed2ced2d6756dbde1e2979555f4dccc3c79  station-rinex.sommes.tsv
eb33e158bad846431b247d012dc6b1d7caed097a9967fbed88b9077cd7c2326c  station-socle.blocs.tsv
5073b6e7560685237a37f04b68f5c551ae85936d1491677209359f55f4ec5c3f  station-socle.lus
1a98ae6d0d28cf55cd5b963b27f2a0905afce6cb9345aeec90fc826bb0c6854c  station-socle.sommes.tsv
```
