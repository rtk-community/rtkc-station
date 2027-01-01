# Réglage du seuil PRIDE : résultats

Selon `protocole-seuil.md` (avec sa correction écrite avant toute mesure). Mesures des 31/12/2026 et
01/01/2027 UTC, dans un conteneur x86_64, pas sur un Raspberry Pi. **L'épreuve n'est pas faite : rien
ne s'appelle « vérifiée par PRIDE ».**

## Seuil retenu

**10 mm à plat, 20 mm en hauteur**, le plus strict de la liste : aucun faux désaccord sur le jeu de
réglage, aux quatre couples essayés.

## Ce que ce résultat vaut

- 81 cas au critère, PRIDE a rendu un résultat dans les 81. Notre calcul n'a rendu « ok » que dans
  26 : les autres demandent une confirmation (session courte, trou, moitiés différentes) ou sont
  refusés. Le choix repose donc sur 26 cas.
- Aucun mauvais cas (notre résultat « ok » à plus de 20 mm à plat ou 40 mm en hauteur de la vérité).
- La vérité (CODE) partage orbites et horloges avec les deux calculs.
- Hauteur fausse : les deux calculs placent le bas de l'antenne au même endroit, l'accord ne la voit pas.
- Autre antenne : l'accord la voit parfois (WTZR, écart en hauteur de 26 à 29 mm) et pas toujours (MATE,
  8 cm d'erreur en hauteur pour 3 à 7 mm d'écart entre les deux calculs).

## Tableaux

Écarts en mm : à plat / en hauteur. « Vérité » : écart de notre résultat à la vérité.

### 1. Journée entière

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| BRST | 250 | confirm | 1.5 / +9.1 | 0.7 / +5.3 | 2.0 / +3.8 |
| BRST | 280 | confirm | 3.2 / +7.1 | 0.5 / +2.7 | 2.8 / +4.3 |
| BRST | 310 | confirm | 6.6 / +3.4 | 0.5 / +2.3 | 6.7 / +1.0 |
| GRAS | 250 | ok | 0.9 / -0.4 | 1.4 / -5.3 | 2.0 / +4.8 |
| GRAS | 280 | ok | 3.4 / +5.2 | 0.6 / +6.3 | 4.0 / -1.1 |
| GRAS | 310 | ok | 0.2 / +3.2 | 2.3 / -0.4 | 2.1 / +3.7 |
| ZIM2 | 250 | ok | 4.6 / +4.1 | 1.8 / +9.6 | 2.9 / -5.5 |
| ZIM2 | 280 | ok | 2.1 / +2.8 | 0.6 / +3.5 | 1.4 / -0.7 |
| ZIM2 | 310 | ok | 1.5 / +4.3 | 1.0 / +3.2 | 0.5 / +1.0 |
| WTZR | 250 | ok | 2.5 / +4.7 | 0.9 / +5.1 | 2.7 / -0.4 |
| WTZR | 280 | ok | 2.8 / +2.3 | 0.7 / +0.5 | 2.2 / +1.8 |
| WTZR | 310 | ok | 1.5 / +8.2 | 0.1 / +4.5 | 1.5 / +3.7 |
| MATE | 250 | ok | 5.6 / -3.5 | 1.5 / -0.5 | 5.4 / -3.0 |
| MATE | 280 | ok | 3.2 / -0.5 | 1.0 / +0.2 | 2.2 / -0.6 |
| MATE | 310 | ok | 5.4 / +4.3 | 0.9 / +2.9 | 4.5 / +1.4 |
| GOPE | 250 | ok | 3.1 / +1.3 | 1.6 / +4.9 | 1.5 / -3.6 |
| GOPE | 280 | ok | 1.7 / +3.8 | 0.9 / +2.9 | 1.2 / +0.9 |
| GOPE | 310 | ok | 1.0 / +3.6 | 0.7 / +3.4 | 0.3 / +0.2 |

### 2. 12 premières heures

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| BRST | 250 | confirm | 5.7 / +4.8 | 1.1 / -3.1 | 5.0 / +7.9 |
| BRST | 280 | refuse | — | 1.2 / +2.4 | — |
| BRST | 310 | refuse | — | 0.5 / +4.8 | — |
| GRAS | 250 | confirm | 1.8 / -0.4 | 1.6 / -1.8 | 0.8 / +1.4 |
| GRAS | 280 | confirm | 2.6 / +9.3 | 0.5 / +9.8 | 2.8 / -0.5 |
| GRAS | 310 | confirm | 3.1 / +5.5 | 1.4 / +0.5 | 4.3 / +5.1 |
| ZIM2 | 250 | confirm | 3.5 / +8.6 | 2.3 / +11.2 | 1.8 / -2.6 |
| ZIM2 | 280 | confirm | 2.8 / +2.6 | 1.3 / +5.0 | 1.5 / -2.4 |
| ZIM2 | 310 | confirm | 3.1 / +9.1 | 0.9 / +5.1 | 3.0 / +4.0 |
| WTZR | 250 | confirm | 1.3 / +6.6 | 1.7 / +5.9 | 2.5 / +0.7 |
| WTZR | 280 | confirm | 2.8 / +1.3 | 1.5 / -2.5 | 1.3 / +3.8 |
| WTZR | 310 | confirm | 2.5 / +10.8 | 0.9 / +5.7 | 1.8 / +5.1 |
| MATE | 250 | confirm | 5.1 / -0.1 | 1.7 / +0.9 | 4.9 / -1.0 |
| MATE | 280 | confirm | 3.6 / -1.7 | 2.1 / +0.0 | 1.6 / -1.7 |
| MATE | 310 | refuse | — | 1.7 / +5.2 | — |
| GOPE | 250 | confirm | 2.7 / +3.0 | 2.0 / +2.9 | 0.7 / +0.1 |
| GOPE | 280 | confirm | 1.9 / +9.3 | 2.1 / +4.2 | 2.2 / +5.1 |
| GOPE | 310 | confirm | 1.5 / +4.6 | 1.0 / +4.4 | 0.7 / +0.2 |

### 3. 6 h retirées

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| BRST | 250 | confirm | 2.2 / +16.7 | 0.1 / +6.6 | 2.3 / +10.1 |
| BRST | 280 | confirm | 7.6 / +11.9 | 0.9 / +3.1 | 7.5 / +8.8 |
| BRST | 310 | confirm | 9.5 / +7.3 | 1.2 / +2.9 | 9.9 / +4.4 |
| GRAS | 250 | confirm | 2.1 / +0.6 | 2.1 / -6.1 | 1.8 / +6.7 |
| GRAS | 280 | confirm | 1.8 / +7.5 | 0.8 / +4.2 | 2.4 / +3.4 |
| GRAS | 310 | confirm | 1.3 / +1.6 | 2.4 / -1.2 | 2.1 / +2.8 |
| ZIM2 | 250 | confirm | 3.6 / +9.8 | 1.8 / +10.4 | 2.0 / -0.6 |
| ZIM2 | 280 | confirm | 2.8 / +3.8 | 0.3 / +1.5 | 2.5 / +2.3 |
| ZIM2 | 310 | confirm | 2.6 / +4.6 | 1.6 / +3.1 | 1.0 / +1.5 |
| WTZR | 250 | confirm | 2.7 / +7.6 | 1.2 / +5.7 | 2.4 / +2.0 |
| WTZR | 280 | confirm | 3.5 / +2.9 | 0.4 / +0.5 | 3.3 / +2.4 |
| WTZR | 310 | confirm | 1.6 / +8.3 | 0.4 / +4.1 | 2.1 / +4.2 |
| MATE | 250 | confirm | 5.2 / -2.6 | 2.7 / -4.4 | 5.8 / +1.8 |
| MATE | 280 | confirm | 1.9 / +1.5 | 1.5 / +1.2 | 0.7 / +0.3 |
| MATE | 310 | confirm | 3.9 / +4.4 | 1.3 / +3.2 | 2.8 / +1.2 |
| GOPE | 250 | confirm | 3.2 / +1.8 | 1.9 / +4.6 | 1.6 / -2.8 |
| GOPE | 280 | confirm | 1.9 / +4.5 | 1.8 / +3.1 | 0.5 / +1.5 |
| GOPE | 310 | confirm | 2.6 / +0.8 | 1.3 / +0.4 | 1.3 / +0.3 |

### 4. Antenne déplacée à midi (3 cm)

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| BRST | 250 | confirm | 1.3 / +25.8 | 0.9 / +22.0 | 2.0 / +3.8 |
| BRST | 280 | confirm | 3.5 / +21.1 | 0.5 / +17.4 | 3.1 / +3.7 |
| BRST | 310 | confirm | 6.7 / +18.4 | 0.4 / +17.4 | 6.9 / +1.1 |
| GRAS | 250 | confirm | 1.0 / +15.8 | 1.4 / +10.3 | 2.1 / +5.5 |
| GRAS | 280 | ok | 3.5 / +20.9 | 0.8 / +21.5 | 4.3 / -0.6 |
| GRAS | 310 | confirm | 0.2 / +18.1 | 2.4 / +14.2 | 2.4 / +3.8 |
| ZIM2 | 250 | confirm | 4.5 / +20.1 | 1.8 / +25.6 | 2.9 / -5.5 |
| ZIM2 | 280 | confirm | 1.9 / +17.8 | 0.6 / +18.6 | 1.3 / -0.8 |
| ZIM2 | 310 | confirm | 1.3 / +18.5 | 1.0 / +17.7 | 0.4 / +0.7 |
| WTZR | 250 | confirm | 2.4 / +20.3 | 0.9 / +20.9 | 2.6 / -0.6 |
| WTZR | 280 | confirm | 2.8 / +17.5 | 0.7 / +15.5 | 2.2 / +1.9 |
| WTZR | 310 | confirm | 1.6 / +22.5 | 0.2 / +19.0 | 1.6 / +3.5 |
| MATE | 250 | confirm | 5.5 / +11.6 | 1.6 / +15.2 | 5.3 / -3.6 |
| MATE | 280 | confirm | 3.1 / +14.6 | 0.9 / +15.2 | 2.3 / -0.7 |
| MATE | 310 | confirm | 5.4 / +19.4 | 0.8 / +17.4 | 4.7 / +2.0 |
| GOPE | 250 | confirm | 3.0 / +16.7 | 1.5 / +20.3 | 1.5 / -3.6 |
| GOPE | 280 | ok | 1.6 / +18.8 | 1.0 / +17.5 | 1.0 / +1.3 |
| GOPE | 310 | confirm | 1.0 / +18.4 | 0.6 / +17.9 | 0.4 / +0.5 |

### 5. Radôme déclaré NONE

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| WTZR | 250 | ok | 2.4 / +12.5 | 0.9 / +9.0 | 2.9 / +3.5 |
| WTZR | 280 | ok | 3.8 / +10.1 | 2.1 / +4.4 | 2.4 / +5.7 |
| WTZR | 310 | ok | 3.4 / +15.8 | 1.6 / +8.4 | 1.9 / +7.4 |
| MATE | 250 | ok | 5.1 / +2.8 | 1.7 / +5.0 | 5.2 / -2.3 |
| MATE | 280 | ok | 2.6 / +5.7 | 0.8 / +5.5 | 1.9 / +0.2 |
| MATE | 310 | ok | 4.7 / +10.5 | 0.5 / +8.5 | 4.3 / +2.0 |
| GOPE | 250 | ok | 3.8 / -10.4 | 2.0 / -5.3 | 1.9 / -5.2 |
| GOPE | 280 | ok | 3.3 / -7.9 | 1.5 / -7.4 | 1.8 / -0.5 |
| GOPE | 310 | ok | 2.2 / -7.9 | 1.4 / -6.7 | 0.8 / -1.2 |

### Hors critère : hauteur fausse de 10 cm

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| BRST | 250 | confirm | 1.5 / +9.1 | 0.7 / +5.3 | 2.0 / +3.8 |
| BRST | 280 | confirm | 3.2 / +7.1 | 0.5 / +2.8 | 2.8 / +4.3 |
| BRST | 310 | confirm | 6.6 / +3.4 | 0.5 / +2.3 | 6.7 / +1.0 |
| GRAS | 250 | ok | 0.9 / -0.4 | 1.4 / -5.3 | 2.0 / +4.8 |
| GRAS | 280 | ok | 3.4 / +5.2 | 0.6 / +6.3 | 4.0 / -1.1 |
| GRAS | 310 | ok | 0.2 / +3.2 | 2.3 / -0.4 | 2.1 / +3.7 |
| ZIM2 | 250 | ok | 4.6 / +4.1 | 1.8 / +9.6 | 2.9 / -5.5 |
| ZIM2 | 280 | ok | 2.1 / +2.8 | 0.6 / +3.5 | 1.4 / -0.7 |
| ZIM2 | 310 | ok | 1.5 / +4.3 | 1.0 / +3.2 | 0.5 / +1.0 |
| WTZR | 250 | ok | 2.5 / +4.7 | 0.9 / +5.1 | 2.7 / -0.4 |
| WTZR | 280 | ok | 2.8 / +2.3 | 0.7 / +0.5 | 2.2 / +1.8 |
| WTZR | 310 | ok | 1.5 / +8.2 | 0.1 / +4.5 | 1.5 / +3.7 |
| MATE | 250 | ok | 5.6 / -3.5 | 1.5 / -0.5 | 5.4 / -3.0 |
| MATE | 280 | ok | 3.2 / -0.5 | 1.1 / +0.2 | 2.2 / -0.6 |
| MATE | 310 | ok | 5.4 / +4.3 | 0.9 / +2.9 | 4.5 / +1.4 |
| GOPE | 250 | ok | 3.1 / +1.3 | 1.6 / +4.9 | 1.5 / -3.6 |
| GOPE | 280 | ok | 1.7 / +3.8 | 0.9 / +2.9 | 1.2 / +0.9 |
| GOPE | 310 | ok | 1.0 / +3.6 | 0.7 / +3.4 | 0.3 / +0.2 |

### Hors critère : autre antenne déclarée

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| BRST | 250 | confirm | 4.6 / +70.4 | 3.5 / +57.6 | 2.0 / +12.8 |
| BRST | 280 | confirm | 0.7 / +67.9 | 3.6 / +53.9 | 3.0 / +14.0 |
| BRST | 310 | confirm | 3.5 / +63.4 | 4.3 / +53.6 | 7.0 / +9.8 |
| GRAS | 250 | ok | 7.0 / -1.6 | 6.5 / -5.8 | 2.1 / +4.3 |
| GRAS | 280 | ok | 3.7 / +4.5 | 6.4 / +5.7 | 2.7 / -1.2 |
| GRAS | 310 | ok | 6.7 / +2.5 | 8.1 / -1.0 | 1.4 / +3.5 |
| ZIM2 | 250 | ok | 5.5 / -164.6 | 1.8 / -138.0 | 3.7 / -26.6 |
| ZIM2 | 280 | ok | 3.0 / -167.0 | 1.3 / -144.5 | 2.2 / -22.5 |
| ZIM2 | 310 | ok | 2.4 / -165.2 | 1.3 / -145.2 | 1.5 / -20.1 |
| WTZR | 250 | ok | 1.8 / +178.8 | 1.8 / +152.4 | 2.8 / +26.4 |
| WTZR | 280 | ok | 2.6 / +175.7 | 0.1 / +147.6 | 2.5 / +28.2 |
| WTZR | 310 | ok | 2.0 / +180.2 | 0.6 / +151.2 | 2.4 / +29.0 |
| MATE | 250 | ok | 3.4 / +79.6 | 3.2 / +76.8 | 4.9 / +2.8 |
| MATE | 280 | ok | 2.1 / +82.1 | 2.0 / +76.7 | 1.9 / +5.5 |
| MATE | 310 | ok | 2.6 / +86.3 | 1.7 / +79.7 | 4.1 / +6.5 |
| GOPE | 250 | ok | 4.7 / -22.8 | 3.2 / -13.0 | 2.6 / -9.8 |
| GOPE | 280 | ok | 5.5 / -19.9 | 3.3 / -15.0 | 2.7 / -4.9 |
| GOPE | 310 | ok | 4.5 / -19.6 | 3.5 / -14.2 | 1.6 / -5.4 |

## Durées et mémoire

Trois cas calculés en même temps sur 4 cœurs. PRIDE : au plus 153 s et 279 Mio.
Notre calcul : au plus 32 s et 118 Mio.

## Écarts au protocole et incidents

- Vérité et position autonome : voir la correction du protocole.
- Un premier passage a été jeté en entier : PRIDE refusait tout à cause d'un défaut de la Station (table
  d'antennes plus récente que celle des horloges), corrigé (`d55eed1b`, resserré en `8b8afcd1`). Les
  horloges de ces jours annoncent IGS20_2425 ou IGS20_2437 et la table est IGS20_2447 : la règle
  resserrée accepte les mêmes résultats.
- ONSA remplacée par ZIM2 (réserve) : AOAD/M_B avec radôme OSOD n'est pas étalonnée dans la table.

## Retouches des fichiers

- ONSA00SWE 250 : antenne AOAD/M_B OSOD absente de la table

## Fichiers employés

Observations et éphémérides : `https://igs.bkg.bund.de/root_ftp/IGS/` (`obs/2026/<jour>/`,
`BRDC/2026/<jour>/`). Produits CODE : `https://www.aiub.unibe.ch/download/CODE/2026/`. Table
`https://files.igs.org/pub/station/general/igs20.atx`. Outil : `seuil-mesures.py`.

| Fichier | SHA-256 |
|---|---|
| `BRST00FRA_250.crx.gz` | `558c152276b5f0e3dec4dd0603b417e0bb554fc864c4a840ec2e4f327a8245b4` |
| `BRST00FRA_280.crx.gz` | `1c52bb87247fd955a69920d41830912c729fc0947d76712aa324a784762379fc` |
| `BRST00FRA_310.crx.gz` | `7113f01fc0376196a0c2bd19b41ba72493ade1b9fd61b7a56347ea473e4723ff` |
| `COD0OPSFIN_20262500000_01D_01D_ERP.ERP.gz` | `17a499b53cd2032022fbb5c36f73273b36dac8c9218048a4a3fb05bbe44f70d7` |
| `COD0OPSFIN_20262500000_01D_01D_OSB.BIA.gz` | `ee118d92651ea4388ad9829514878e197dee16c5d4c698ef3dda075575416cf2` |
| `COD0OPSFIN_20262500000_01D_01D_SOL.SNX.gz` | `ab7d5a8978009712ddcfacbc7acdb1040e8e2884d392d477843247a2279da6b6` |
| `COD0OPSFIN_20262500000_01D_05M_ORB.SP3.gz` | `0b512710fa25202b5e5b25b7f8d2d681901639d97b0c113ba29564ae1243a0f1` |
| `COD0OPSFIN_20262500000_01D_30S_CLK.CLK.gz` | `9c0c3fb55dbc27a86206bd0bb2736928b600953cfe7d6fa1a80261ac3dbf311b` |
| `COD0OPSFIN_20262800000_01D_01D_ERP.ERP.gz` | `e07412e882755e791b9de7f3ca9522a921b0b15513df3642631acfd994e7ed9b` |
| `COD0OPSFIN_20262800000_01D_01D_OSB.BIA.gz` | `3e30e9027925fc1f9396f503aab8c013f02a03ce9ccc3066db47d252572c89df` |
| `COD0OPSFIN_20262800000_01D_01D_SOL.SNX.gz` | `072cbd00038b5f79454d21a9cd7aa485c2306aab81dee2ed2f787447b80faf7d` |
| `COD0OPSFIN_20262800000_01D_05M_ORB.SP3.gz` | `3d9fb6d0ac7430b87061707c48f5dccaf786f82d25ed1c9e3b0ddad0cfd072ab` |
| `COD0OPSFIN_20262800000_01D_30S_CLK.CLK.gz` | `68ab2406aae019d400c5b723633bb56a3cd0dc16347aed0db44e15e05dfd02a3` |
| `COD0OPSFIN_20263100000_01D_01D_ERP.ERP.gz` | `d30d9a02106dd34cfe2581212a3f5cbd5431c2a09cb38e5c9da2ff4bc222b5b8` |
| `COD0OPSFIN_20263100000_01D_01D_OSB.BIA.gz` | `46ce2047c2b9e4af13a7bed6fdca44d4aa01e7ff27c90cc33e67880d823ada69` |
| `COD0OPSFIN_20263100000_01D_01D_SOL.SNX.gz` | `5fe0928318074e9be51dd3eac1022ee3a99995aac65b605c0a5ddd5e8eb2baec` |
| `COD0OPSFIN_20263100000_01D_05M_ORB.SP3.gz` | `91498433cf21726a770cb7bc81026cf7967b02c5f4b6951c09ddb14c7c9adb74` |
| `COD0OPSFIN_20263100000_01D_30S_CLK.CLK.gz` | `5d62c14cf1ce4d410500d8705a492f382e81208499ac530d7d2ca279208cbb5f` |
| `GOPE00CZE_250.crx.gz` | `27062f8eaa79e6df385a2d8e3eccc2db6e56595c2f89adcb73f83a14c762dc74` |
| `GOPE00CZE_280.crx.gz` | `1afb9480f377f8ae25652f47bf2c75ce7c9091e7fa5ea03fe5e6057be8b59a4a` |
| `GOPE00CZE_310.crx.gz` | `29c6effe7b7929b04d9c448cb8f7a90e994bfab3e0bf05672a5c628d98354292` |
| `GRAS00FRA_250.crx.gz` | `eb367908c56bc058bbe521ff88f1b33db99d931769bbec40a3dad61eb6ad7767` |
| `GRAS00FRA_280.crx.gz` | `e512a3e597c5abc1e4c041b8c606dd5ac32c1b3c08c95fbda8afa43906f763c6` |
| `GRAS00FRA_310.crx.gz` | `064b94fa96a13850a84abf4296435a3e4c3dd9adfb82f6277caf98b24fa8e7af` |
| `MATE00ITA_250.crx.gz` | `abff73382e938b6c2416d1d964fc731347236665e47a4bb36d811a375db7aab8` |
| `MATE00ITA_280.crx.gz` | `d653f49ea17b9608f50fd7fbb68f7eea9cd361aa9b88b6f89c1206a91d22e306` |
| `MATE00ITA_310.crx.gz` | `f7639aaaaba7141dcea65f8891aa524bf7e6a2c5abb480013c952a78ef95809f` |
| `ONSA00SWE_250.crx.gz` | `1a6808cf62d4a41954c3040e7790cd038c2b738e421e0dc99714c24bca29b9fd` |
| `ONSA00SWE_280.crx.gz` | `885a1d2a17331afd9fa12ff38224daf34022e5ec820c461a80560b9a388e4f22` |
| `ONSA00SWE_310.crx.gz` | `85081cd57b41363998ac4d41de22c87b8fd095bae7368a073c69f20d73d9606d` |
| `WTZR00DEU_250.crx.gz` | `afd98417b56b4f5a2262b9fb37654af4a0b854e389104d94ad5bb53d87953233` |
| `WTZR00DEU_280.crx.gz` | `a20dc59e16cddc7f8920df78a8fc40c0d2236aa5907f524b013b20fa368a4e6c` |
| `WTZR00DEU_310.crx.gz` | `899336d7c4cc3a4d632e45f7717b252edfe67fd08f59e26217ad1c8cdf1fe993` |
| `ZIM200CHE_250.crx.gz` | `ab1380211f3ea2c65dbdca92fa123cd41e8990fea2b52b06546fe415500c2107` |
| `ZIM200CHE_280.crx.gz` | `138ed7b60a257e1e7ac487eb4b6bb4cf0275899a2d36a47485d1a2df8d1c5e7c` |
| `ZIM200CHE_310.crx.gz` | `64d24de08a966178f929a275374eaf02fe508b10fe6bef52513b592e912fc7b5` |
| `brdc250.rnx.gz` | `27f206b7b0d2817c2469d22fd274c16b4a1173403144115aa9b81bab52913cff` |
| `brdc280.rnx.gz` | `94ea6dc3a7b4e699ecdaf12e4ebe051a2f301342f0387cd81ebecaa048b6cde8` |
| `brdc310.rnx.gz` | `340675274be0013383a0362ffba65e2c27165e7ec80c16367d426a080beb38aa` |
| `igs20.atx` (IGS20_2447) | `cc99f064f99a03db28ab5f8c45e31465ce8857313ab151826f57e11c45c63f2c` |
