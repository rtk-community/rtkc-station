# Épreuve du seuil PRIDE : résultats

Seuil gelé avant l'épreuve : **10 mm à plat, 20 mm en hauteur**. Jouée une seule fois le 01/01/2027, dans
un conteneur x86_64 (pas sur un Raspberry Pi). Règles : `protocole-seuil.md` et `epreuve-preparation.md`.

## Verdict : réussie selon les trois critères

| Critère | Demandé | Obtenu |
|---|---|---|
| Mauvais cas déclaré en accord (cas 1 à 5) | aucun | aucun |
| Faux désaccord sur les cas bons | au plus 10 % | 0 sur 25 |
| PRIDE rend un résultat | au moins 90 % | 102 sur 102 (150 sur 150 avec les cas hors critère) |

## Ce que cette réussite ne prouve pas

- **Aucun mauvais cas ne s'est produit.** « Aucun mauvais cas en accord » est donc vrai sans rien prouver
  sur la capacité de PRIDE à en repérer un.
- Notre calcul n'a dit « ok » que dans 25 des 102 cas du critère (77 « à confirmer »). Aucun « ok » en 12 h,
  avec un trou de 6 h, ni avec l'antenne déplacée.
- La borne haute du taux de faux désaccord (13,7 %, 0 sur 25) **dépasse la limite de 10 %** : la mesure est
  sous la limite, le petit nombre de cas ne permet pas de l'assurer.
- Le réglage a été joué avec le programme de `d55eed1b`, l'épreuve avec `8b8afcd1`. Une seule différence de
  code de calcul, dans `pr_calcul.c` : `d55eed1b` acceptait toute table d'antennes que PRIDE annonce d'après
  le fichier ; `8b8afcd1` exige qu'elle soit du même repère que celle des horloges et pas plus ancienne.
  Les tables du réglage (IGS20_2447, horloges IGS20_2425 et 2437) passent les deux règles.
- La vérité (solution quotidienne de CODE) partage orbites et horloges avec les deux calculs.
- Aucune charge océanique donnée à PRIDE, alors que HERS, MAS1 et REUN sont côtières.
- Hauteur déclarée fausse : les deux calculs restent d'accord. Autre antenne : désaccord dans 10 cas sur 24
  seulement.

## Intervalles de confiance à 95 % (Clopper-Pearson)

- Faux désaccord, 0 sur 25 : de 0 à 13.7 % (borne unilatérale 11.3 %).
- Mauvais cas, 0 sur 102 : de 0 à 3.6 % (borne unilatérale 2.9 %).
- PRIDE rend un résultat, 102 sur 102 : au moins 96.4 % (borne unilatérale 97.1 %).

## Avant le calcul : deux arrêts à la préparation

Aucun cas n'avait été rendu. Preuves : au premier arrêt, le journal finit par `HatanakaException: […]
This software can deal with only Compact RINEX format ver.1.0-2.0` dans `preparer_station`, avant la liste
des cas ; au second, par `plus de réserve pour NKLG00GAB`, `rc=1`, avant la liste des cas. Juste avant le
lancement retenu, le dossier des résultats ne contenait que `reglage` (aucun `epreuve`). Les journaux de
ces deux arrêts ont été réécrits par le lancement suivant : ils sont rapportés d'après leur affichage.
Le commit de l'outil retenu (`13071b49`, 06:06:46 UTC) précède le premier résultat (06:08:50 UTC).

## Remplacements

Règle du protocole gelé : « Stations, dans l'ordre ; réserve employée dans l'ordre quand un fichier manque
ou ne convient pas » et « Une excentricité horizontale de l'en-tête d'au plus 2 mm est mise à zéro ; au-delà,
la station est remplacée. »

| Remplacement | Ce qui l'a déclenché |
|---|---|
| NKLG → HOFN | en-tête `ANTENNA: DELTA H/E/N` : E = −2,5 mm, N = −1,5 mm (plus de 2 mm) |
| KOKV → FUNC | observations du jour 330 absentes du miroir (erreur 404) |
| FUNC → THTG | observations des jours 200, 230 et 330 absentes du miroir (erreur 404) |

## Écarts entre les deux calculs, par type de cas (mm)

| Cas | Nombre | Notre « ok » | Désaccords au seuil | Écart max à plat | Écart max en hauteur |
|---|---|---|---|---|---|
| 1. Journée entière | 24 | 20 | 0 | 6.6 | 10.0 |
| 2. 12 premières heures | 24 | 0 | 0 | 9.6 | 10.1 |
| 3. 6 h retirées | 24 | 0 | 0 | 9.3 | 9.2 |
| 4. Antenne déplacée à midi (3 cm) | 24 | 0 | 0 | 6.5 | 10.1 |
| 5. Radôme déclaré NONE | 6 | 5 | 0 | 6.1 | 5.1 |
| Hors critère : hauteur fausse de 10 cm | 24 | 20 | 0 | 6.6 | 10.0 |
| Hors critère : autre antenne déclarée | 24 | 16 | 10 | 6.7 | 30.0 |

## Par station (cas 1 à 5)

| Station | Cas | Notre « ok » | Écart max à plat | Écart max en hauteur | Pire écart de notre résultat à la vérité (plat / hauteur) |
|---|---|---|---|---|---|
| POTS | 12 | 3 | 8.3 | 4.2 | 10.7 / 16.9 |
| HERS | 12 | 3 | 3.3 | 5.2 | 4.5 / 17.6 |
| VILL | 12 | 2 | 9.0 | 7.9 | 11.7 / 21.1 |
| JOZ2 | 12 | 3 | 3.3 | 2.2 | 5.7 / 15.9 |
| MAS1 | 12 | 1 | 6.4 | 10.1 | 9.8 / 21.7 |
| REUN | 12 | 3 | 6.1 | 9.2 | 5.6 / 26.4 |
| HOFN | 15 | 6 | 9.6 | 6.8 | 9.7 / 20.6 |
| THTG | 15 | 4 | 9.1 | 10.1 | 15.0 / 25.7 |

Pire accord au critère : HOFN, jour 330, 12 h : 9,6 mm à plat et 6,8 mm en hauteur (seuil à plat : 10 mm).
Pire écart à la vérité : 15,0 mm à plat (THTG 230, 12 h) et 26,4 mm en hauteur (REUN 330, antenne déplacée).

## Tous les cas

Écarts en mm : à plat / en hauteur.

### 1. Journée entière

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| POTS | 200 | ok | 8.2 / -6.4 | 1.7 / -4.8 | 6.6 / -1.6 |
| POTS | 230 | ok | 5.0 / -2.4 | 3.1 / -1.6 | 2.1 / -0.8 |
| POTS | 330 | ok | 2.4 / +1.5 | 0.5 / -2.4 | 2.1 / +4.0 |
| HERS | 200 | ok | 1.1 / +2.3 | 1.1 / +1.7 | 1.3 / +0.5 |
| HERS | 230 | ok | 1.8 / -0.5 | 1.5 / -1.5 | 0.6 / +1.0 |
| HERS | 330 | ok | 2.7 / +0.7 | 1.4 / +1.1 | 1.8 / -0.4 |
| VILL | 200 | confirm | 6.3 / +6.8 | 3.4 / +6.5 | 3.4 / +0.3 |
| VILL | 230 | ok | 6.1 / +4.8 | 3.9 / +2.7 | 3.7 / +2.1 |
| VILL | 330 | ok | 9.2 / +3.7 | 3.0 / +4.5 | 6.2 / -0.8 |
| JOZ2 | 200 | ok | 3.7 / -2.8 | 3.1 / -1.1 | 1.3 / -1.7 |
| JOZ2 | 230 | ok | 4.3 / -2.8 | 3.8 / -1.7 | 0.6 / -1.2 |
| JOZ2 | 330 | ok | 3.9 / +0.9 | 0.9 / +0.1 | 3.1 / +0.8 |
| MAS1 | 200 | ok | 3.8 / +6.1 | 2.6 / -3.9 | 4.1 / +10.0 |
| MAS1 | 230 | confirm | 6.7 / +7.4 | 3.9 / +1.8 | 3.6 / +5.7 |
| MAS1 | 330 | confirm | 2.8 / +1.7 | 0.6 / +0.1 | 2.2 / +1.5 |
| REUN | 200 | ok | 1.9 / +9.6 | 1.7 / +7.4 | 2.0 / +2.2 |
| REUN | 230 | ok | 2.6 / +10.8 | 1.9 / +5.8 | 4.5 / +5.1 |
| REUN | 330 | ok | 1.1 / +12.0 | 3.1 / +4.5 | 4.2 / +7.6 |
| HOFN | 200 | ok | 1.1 / +5.4 | 2.5 / +5.3 | 1.5 / +0.2 |
| HOFN | 230 | ok | 1.7 / -1.0 | 0.9 / +1.4 | 2.6 / -2.4 |
| HOFN | 330 | ok | 6.1 / -4.4 | 0.5 / -4.5 | 5.6 / +0.1 |
| THTG | 200 | ok | 3.9 / +2.8 | 0.2 / +1.9 | 3.7 / +0.9 |
| THTG | 230 | confirm | 2.0 / -3.2 | 2.8 / +2.0 | 2.1 / -5.2 |
| THTG | 330 | ok | 1.8 / +11.5 | 1.2 / +8.7 | 1.5 / +2.8 |

### 2. 12 premières heures

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| POTS | 200 | confirm | 10.7 / -3.3 | 2.4 / -2.5 | 8.3 / -0.8 |
| POTS | 230 | confirm | 5.6 / -5.4 | 2.1 / -3.7 | 3.6 / -1.7 |
| POTS | 330 | confirm | 2.7 / +2.4 | 0.6 / -0.2 | 2.4 / +2.6 |
| HERS | 200 | confirm | 1.0 / +6.4 | 1.4 / +1.2 | 2.2 / +5.2 |
| HERS | 230 | confirm | 4.5 / +4.1 | 3.0 / +1.3 | 3.2 / +2.9 |
| HERS | 330 | confirm | 1.3 / -2.1 | 1.2 / +0.8 | 0.7 / -3.0 |
| VILL | 200 | confirm | 7.9 / +13.5 | 2.7 / +14.7 | 5.4 / -1.2 |
| VILL | 230 | confirm | 11.7 / +6.1 | 3.4 / +6.0 | 8.9 / +0.1 |
| VILL | 330 | confirm | 11.7 / -0.3 | 2.8 / +3.7 | 9.0 / -4.0 |
| JOZ2 | 200 | confirm | 3.6 / +1.0 | 3.0 / +1.8 | 1.2 / -0.7 |
| JOZ2 | 230 | confirm | 5.7 / -3.9 | 3.5 / -2.7 | 2.8 / -1.2 |
| JOZ2 | 330 | confirm | 3.7 / -1.0 | 0.5 / +0.4 | 3.3 / -1.4 |
| MAS1 | 200 | confirm | 3.4 / +6.0 | 3.5 / -2.6 | 1.9 / +8.6 |
| MAS1 | 230 | confirm | 3.3 / +1.5 | 2.1 / -0.5 | 1.2 / +1.9 |
| MAS1 | 330 | confirm | 4.0 / -2.4 | 1.0 / -2.8 | 4.8 / +0.4 |
| REUN | 200 | confirm | 1.4 / +12.0 | 1.9 / +7.5 | 3.3 / +4.5 |
| REUN | 230 | confirm | 5.6 / +8.3 | 4.0 / +3.5 | 4.3 / +4.8 |
| REUN | 330 | confirm | 2.9 / +8.2 | 3.3 / +2.9 | 6.1 / +5.3 |
| HOFN | 200 | confirm | 2.2 / +2.7 | 3.1 / +2.4 | 2.2 / +0.2 |
| HOFN | 230 | confirm | 4.1 / -6.5 | 0.6 / -1.0 | 4.5 / -5.6 |
| HOFN | 330 | confirm | 9.7 / -5.0 | 0.4 / +1.7 | 9.6 / -6.8 |
| THTG | 200 | confirm | 8.3 / -5.9 | 2.3 / -4.3 | 6.1 / -1.6 |
| THTG | 230 | confirm | 15.0 / -1.0 | 5.9 / +9.1 | 9.1 / -10.1 |
| THTG | 330 | confirm | 4.3 / +14.4 | 1.1 / +13.1 | 3.3 / +1.4 |

### 3. 6 h retirées

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| POTS | 200 | confirm | 7.7 / -4.4 | 1.3 / -1.6 | 6.4 / -2.8 |
| POTS | 230 | confirm | 4.2 / -2.9 | 2.1 / -2.6 | 2.2 / -0.4 |
| POTS | 330 | confirm | 2.2 / -0.1 | 0.7 / -2.8 | 1.8 / +2.7 |
| HERS | 200 | confirm | 3.1 / +2.8 | 0.5 / +2.4 | 3.3 / +0.4 |
| HERS | 230 | confirm | 1.8 / +2.4 | 1.2 / -0.8 | 1.4 / +3.2 |
| HERS | 330 | confirm | 2.1 / +1.0 | 0.9 / +0.2 | 2.2 / +0.8 |
| VILL | 200 | confirm | 7.7 / +2.1 | 2.5 / +5.1 | 5.9 / -2.9 |
| VILL | 230 | confirm | 4.8 / +0.4 | 2.0 / +1.8 | 3.1 / -1.3 |
| VILL | 330 | confirm | 8.9 / -2.8 | 2.6 / +5.1 | 6.8 / -7.9 |
| JOZ2 | 200 | confirm | 4.7 / -2.1 | 2.9 / -0.2 | 1.9 / -1.9 |
| JOZ2 | 230 | confirm | 4.7 / -2.4 | 2.4 / -3.2 | 2.6 / +0.8 |
| JOZ2 | 330 | confirm | 3.9 / -0.8 | 0.8 / -0.3 | 3.3 / -0.5 |
| MAS1 | 200 | confirm | 3.1 / +1.9 | 1.8 / -2.7 | 2.2 / +4.6 |
| MAS1 | 230 | confirm | 9.8 / +1.9 | 3.5 / +2.7 | 6.4 / -0.8 |
| MAS1 | 330 | confirm | 2.8 / +6.0 | 0.5 / +3.7 | 2.9 / +2.3 |
| REUN | 200 | confirm | 2.6 / +10.1 | 2.0 / +7.8 | 2.5 / +2.2 |
| REUN | 230 | confirm | 2.9 / +9.9 | 1.9 / +4.9 | 4.7 / +5.0 |
| REUN | 330 | confirm | 1.6 / +12.0 | 1.9 / +2.8 | 3.3 / +9.2 |
| HOFN | 200 | confirm | 1.0 / +4.3 | 2.2 / +0.3 | 3.1 / +4.0 |
| HOFN | 230 | confirm | 4.0 / +3.7 | 1.0 / +0.4 | 3.5 / +3.3 |
| HOFN | 330 | confirm | 9.5 / -8.7 | 0.2 / -6.6 | 9.3 / -2.2 |
| THTG | 200 | confirm | 6.2 / -1.4 | 1.3 / +1.5 | 4.9 / -3.0 |
| THTG | 230 | confirm | 5.7 / -1.9 | 2.1 / +5.3 | 4.0 / -7.1 |
| THTG | 330 | confirm | 4.0 / +15.0 | 2.2 / +7.5 | 2.1 / +7.5 |

### 4. Antenne déplacée à midi (3 cm)

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| POTS | 200 | confirm | 8.1 / +8.6 | 1.7 / +10.3 | 6.5 / -1.7 |
| POTS | 230 | confirm | 5.2 / +12.4 | 3.2 / +13.8 | 2.2 / -1.4 |
| POTS | 330 | confirm | 2.0 / +16.9 | 0.6 / +12.7 | 1.8 / +4.2 |
| HERS | 200 | confirm | 1.2 / +17.6 | 1.0 / +16.6 | 1.4 / +1.0 |
| HERS | 230 | confirm | 1.7 / +14.8 | 1.5 / +14.1 | 0.8 / +0.7 |
| HERS | 330 | confirm | 2.7 / +16.0 | 1.4 / +16.4 | 1.8 / -0.4 |
| VILL | 200 | confirm | 6.3 / +21.1 | 3.3 / +21.6 | 3.5 / -0.5 |
| VILL | 230 | confirm | 6.2 / +18.7 | 3.8 / +17.6 | 3.9 / +1.1 |
| VILL | 330 | confirm | 9.4 / +18.6 | 3.0 / +19.8 | 6.4 / -1.3 |
| JOZ2 | 200 | confirm | 3.7 / +11.6 | 3.1 / +13.7 | 1.3 / -2.2 |
| JOZ2 | 230 | confirm | 4.3 / +12.6 | 3.9 / +13.9 | 0.8 / -1.3 |
| JOZ2 | 330 | confirm | 3.6 / +15.9 | 0.8 / +14.9 | 2.8 / +1.0 |
| MAS1 | 200 | confirm | 4.0 / +21.7 | 2.7 / +11.6 | 4.2 / +10.1 |
| MAS1 | 230 | confirm | 6.7 / +21.2 | 3.9 / +17.0 | 3.5 / +4.3 |
| MAS1 | 330 | confirm | 3.0 / +16.0 | 0.6 / +15.3 | 2.3 / +0.7 |
| REUN | 200 | confirm | 1.9 / +24.4 | 1.7 / +22.7 | 2.0 / +1.7 |
| REUN | 230 | confirm | 2.4 / +25.4 | 2.0 / +20.7 | 4.4 / +4.7 |
| REUN | 330 | confirm | 1.1 / +26.4 | 3.3 / +18.8 | 4.3 / +7.6 |
| HOFN | 200 | confirm | 0.9 / +20.6 | 2.6 / +19.8 | 1.7 / +0.8 |
| HOFN | 230 | confirm | 1.8 / +15.7 | 0.9 / +16.5 | 2.7 / -0.8 |
| HOFN | 330 | confirm | 6.0 / +9.9 | 0.4 / +10.1 | 5.6 / -0.2 |
| THTG | 200 | confirm | 3.6 / +17.3 | 0.1 / +16.4 | 3.6 / +0.9 |
| THTG | 230 | confirm | 2.1 / +14.6 | 2.8 / +17.3 | 2.4 / -2.7 |
| THTG | 330 | confirm | 1.8 / +25.7 | 1.2 / +23.0 | 1.6 / +2.7 |

### 5. Radôme déclaré NONE

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| HOFN | 200 | ok | 2.4 / +5.8 | 3.8 / +4.4 | 1.4 / +1.5 |
| HOFN | 230 | ok | 0.9 / -0.6 | 2.2 / +0.4 | 2.6 / -1.0 |
| HOFN | 330 | ok | 5.6 / -3.9 | 1.8 / -5.4 | 6.1 / +1.5 |
| THTG | 200 | ok | 4.2 / +6.5 | 1.4 / +3.2 | 3.5 / +3.3 |
| THTG | 230 | confirm | 1.8 / +0.5 | 3.4 / +3.1 | 1.8 / -2.6 |
| THTG | 330 | ok | 1.4 / +15.2 | 0.2 / +10.0 | 1.6 / +5.1 |

### Hors critère : hauteur fausse de 10 cm

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| POTS | 200 | ok | 8.2 / -6.4 | 1.7 / -4.8 | 6.6 / -1.7 |
| POTS | 230 | ok | 5.0 / -2.4 | 3.1 / -1.6 | 2.1 / -0.8 |
| POTS | 330 | ok | 2.4 / +1.5 | 0.5 / -2.4 | 2.1 / +4.0 |
| HERS | 200 | ok | 1.1 / +2.3 | 1.1 / +1.7 | 1.3 / +0.5 |
| HERS | 230 | ok | 1.8 / -0.5 | 1.5 / -1.5 | 0.6 / +1.0 |
| HERS | 330 | ok | 2.7 / +0.7 | 1.4 / +1.1 | 1.8 / -0.3 |
| VILL | 200 | confirm | 6.3 / +6.8 | 3.4 / +6.5 | 3.4 / +0.3 |
| VILL | 230 | ok | 6.1 / +4.8 | 3.9 / +2.7 | 3.7 / +2.1 |
| VILL | 330 | ok | 9.2 / +3.7 | 3.0 / +4.5 | 6.2 / -0.8 |
| JOZ2 | 200 | ok | 3.7 / -2.8 | 3.1 / -1.1 | 1.3 / -1.7 |
| JOZ2 | 230 | ok | 4.3 / -2.8 | 3.8 / -1.7 | 0.6 / -1.2 |
| JOZ2 | 330 | ok | 3.9 / +0.9 | 0.9 / +0.1 | 3.1 / +0.8 |
| MAS1 | 200 | ok | 3.8 / +6.1 | 2.6 / -3.9 | 4.1 / +10.0 |
| MAS1 | 230 | confirm | 6.7 / +7.4 | 3.9 / +1.8 | 3.6 / +5.6 |
| MAS1 | 330 | confirm | 2.8 / +1.7 | 0.6 / +0.1 | 2.2 / +1.5 |
| REUN | 200 | ok | 1.9 / +9.6 | 1.7 / +7.4 | 2.0 / +2.2 |
| REUN | 230 | ok | 2.6 / +10.8 | 1.9 / +5.8 | 4.5 / +5.1 |
| REUN | 330 | ok | 1.1 / +12.0 | 3.1 / +4.5 | 4.2 / +7.6 |
| HOFN | 200 | ok | 1.1 / +5.4 | 2.5 / +5.3 | 1.5 / +0.2 |
| HOFN | 230 | ok | 1.7 / -1.0 | 0.9 / +1.4 | 2.6 / -2.4 |
| HOFN | 330 | ok | 6.1 / -4.4 | 0.5 / -4.5 | 5.6 / +0.1 |
| THTG | 200 | ok | 3.9 / +2.8 | 0.2 / +1.9 | 3.7 / +0.9 |
| THTG | 230 | confirm | 2.0 / -3.2 | 2.8 / +2.0 | 2.1 / -5.2 |
| THTG | 330 | ok | 1.8 / +11.5 | 1.3 / +8.7 | 1.5 / +2.8 |

### Hors critère : autre antenne déclarée

| Station | Jour | Notre verdict | Nous - vérité | PRIDE - vérité | Nous - PRIDE |
|---|---|---|---|---|---|
| POTS | 200 | ok | 3.0 / +5.2 | 5.7 / +1.3 | 6.7 / +3.9 |
| POTS | 230 | ok | 8.4 / +8.6 | 6.5 / +4.5 | 2.9 / +4.2 |
| POTS | 330 | ok | 4.8 / +13.0 | 6.8 / +4.0 | 2.1 / +8.9 |
| HERS | 200 | confirm | 1.9 / +164.3 | 3.2 / +141.1 | 2.7 / +23.2 (désaccord) |
| HERS | 230 | ok | 4.1 / +162.2 | 3.6 / +138.0 | 0.7 / +24.3 (désaccord) |
| HERS | 330 | ok | 4.0 / +162.2 | 2.7 / +140.2 | 1.3 / +22.0 (désaccord) |
| VILL | 200 | confirm | 5.5 / +107.0 | 2.6 / +95.9 | 3.0 / +11.1 |
| VILL | 230 | confirm | 3.1 / +105.1 | 3.6 / +90.9 | 3.5 / +14.2 |
| VILL | 330 | ok | 5.5 / +102.5 | 0.7 / +91.9 | 5.6 / +10.5 |
| JOZ2 | 200 | ok | 4.4 / -174.6 | 3.0 / -147.5 | 1.5 / -27.1 (désaccord) |
| JOZ2 | 230 | ok | 4.4 / -174.8 | 3.9 / -148.8 | 1.3 / -26.0 (désaccord) |
| JOZ2 | 330 | ok | 4.3 / -168.4 | 1.3 / -145.5 | 3.8 / -22.9 (désaccord) |
| MAS1 | 200 | confirm | 6.7 / +160.9 | 3.5 / +130.9 | 3.7 / +30.0 (désaccord) |
| MAS1 | 230 | confirm | 6.7 / +163.7 | 3.6 / +137.7 | 3.2 / +26.0 (désaccord) |
| MAS1 | 330 | confirm | 2.4 / +160.6 | 2.9 / +136.5 | 2.8 / +24.1 (désaccord) |
| REUN | 200 | ok | 3.9 / +57.7 | 5.1 / +50.3 | 2.4 / +7.4 |
| REUN | 230 | ok | 0.6 / +58.9 | 5.3 / +48.6 | 5.0 / +10.3 |
| REUN | 330 | ok | 3.0 / +60.1 | 6.2 / +47.0 | 4.5 / +13.1 |
| HOFN | 200 | ok | 2.1 / +154.0 | 4.3 / +136.9 | 2.3 / +17.1 |
| HOFN | 230 | ok | 1.5 / +146.6 | 2.6 / +132.9 | 4.0 / +13.8 |
| HOFN | 330 | ok | 6.1 / +144.2 | 2.2 / +127.3 | 5.9 / +16.9 |
| THTG | 200 | ok | 3.6 / +149.4 | 2.2 / +129.8 | 3.4 / +19.6 |
| THTG | 230 | confirm | 2.5 / +142.7 | 3.2 / +128.7 | 0.7 / +14.0 |
| THTG | 330 | confirm | 3.2 / +157.6 | 3.6 / +136.9 | 2.5 / +20.7 (désaccord) |

## Durées, mémoire, retouches, fichiers

Trois cas en même temps sur 4 cœurs. PRIDE : au plus 146 s et 279 Mio. Notre calcul : au plus 34 s et 124 Mio.

- VILL00ESP 200 : en-tête RINEX 4 réétiqueté 3.04
- VILL00ESP 230 : en-tête RINEX 4 réétiqueté 3.04
- VILL00ESP 330 : en-tête RINEX 4 réétiqueté 3.04
- MAS100ESP 200 : en-tête RINEX 4 réétiqueté 3.04
- MAS100ESP 230 : en-tête RINEX 4 réétiqueté 3.04
- MAS100ESP 330 : en-tête RINEX 4 réétiqueté 3.04
- NKLG00GAB 200 : excentricité horizontale -0.0025 -0.0015 m, station remplacée

| Fichier | SHA-256 |
|---|---|
| `COD0OPSFIN_20262000000_01D_01D_ERP.ERP.gz` | `c6daa700f60fa2c3fa8afa51ee03e73740fac1ea2b4332702f09efbd7aa5e549` |
| `COD0OPSFIN_20262000000_01D_01D_OSB.BIA.gz` | `8c5b81958c19961f3646492ca561ab9be57c5df6559d88f6be2ebbf03f839459` |
| `COD0OPSFIN_20262000000_01D_01D_SOL.SNX.gz` | `23fe46476a9bff2420439d8bcce4e1883a16864542186ab8ae0677886d3224e9` |
| `COD0OPSFIN_20262000000_01D_05M_ORB.SP3.gz` | `e3f9ed198617d1d0d29198fb671295ffa6b16eb9f6585e9267fb927bc177f04f` |
| `COD0OPSFIN_20262000000_01D_30S_CLK.CLK.gz` | `60ab2e72f9d3cf7da69e77886bfac715570e6172430bc67b395d3bd74ef2214a` |
| `COD0OPSFIN_20262300000_01D_01D_ERP.ERP.gz` | `b797b576c2f8c866f6802bacb9cfdb25bc265fcffc5f10b42339e5a2ed7ccc8b` |
| `COD0OPSFIN_20262300000_01D_01D_OSB.BIA.gz` | `48e5c020f39a2b983ae45bc8d96fd17dea55bb3cca0869ed8b3761b82972c625` |
| `COD0OPSFIN_20262300000_01D_01D_SOL.SNX.gz` | `7388a05e124e3b08ad89c96704edeae4f2bea8190d3e75fdd1b8700849d0d1ea` |
| `COD0OPSFIN_20262300000_01D_05M_ORB.SP3.gz` | `a05243b17521cb6bb3d5619625ebf6d3157915e5b26126936912f339f25cde6f` |
| `COD0OPSFIN_20262300000_01D_30S_CLK.CLK.gz` | `111185e3c5536f8fdf48cc7c9d3b448b2e582123eae604e43c72580168130817` |
| `COD0OPSFIN_20263300000_01D_01D_ERP.ERP.gz` | `0bb14561517de40428491ee816e45e7790941c94693c12c0a51c491b72d9dd3a` |
| `COD0OPSFIN_20263300000_01D_01D_OSB.BIA.gz` | `2b4f4d01df8617da359d3dd1969a591dab29bfb96c6a277fcd30f071e13136a0` |
| `COD0OPSFIN_20263300000_01D_01D_SOL.SNX.gz` | `d26cd34e317a55f3a24163c67afd6efbebe5ed210f6d663d16adf62833b97350` |
| `COD0OPSFIN_20263300000_01D_05M_ORB.SP3.gz` | `4a29fbe9ead8d78065b6804cf602f96d07fe802281d3476c1b81d4781aebf93a` |
| `COD0OPSFIN_20263300000_01D_30S_CLK.CLK.gz` | `9732ea129622a3af9003c6037363ea661dd3158f187b7cfd49d39c05e4f1f104` |
| `HERS00GBR_200.crx.gz` | `f22e406c3bcc627697e38228bd598ad1fa1e3b9de735f81d7652a136158a2070` |
| `HERS00GBR_230.crx.gz` | `b38b0892a5fe801a33bfb4c2d607272c1abf0e5dc4d6d1c31890b6ec63fa8e82` |
| `HERS00GBR_330.crx.gz` | `c345d1e81c310f4517ee944bc24747023a35638216d88208a2a8e76a327fcce6` |
| `HOFN00ISL_200.crx.gz` | `4f8695ef7346c52b197ab9c74812b0d69970863feba6e45527be72df7d3ef88b` |
| `HOFN00ISL_230.crx.gz` | `fdcd4547cea0b5f85b93672671f1059080291bbfc3565a1f2ae5ab07ae5df786` |
| `HOFN00ISL_330.crx.gz` | `6ec9eff474b62254952c5c8cadeddeed95c02a0e09cf962e7caaae4676eba890` |
| `JOZ200POL_200.crx.gz` | `e03cb0ae1e4f593b4eb927dc6263ab96be791ad0944bf8b0fc03b8afa90ef6b8` |
| `JOZ200POL_230.crx.gz` | `e9d240983cfe76de376912d6a09354ba07559131daa1aedc893feda35f31d263` |
| `JOZ200POL_330.crx.gz` | `86230987910a400ce3306e3e0212c61c350b8b94acd5198225c432c8666546e9` |
| `KOKV00USA_200.crx.gz` | `67902e75f32bbf2c0fd0469b4384b2508690f91856e9520110a3c9c98f79d74c` |
| `KOKV00USA_230.crx.gz` | `2128eb3a82242511433de58f34deb6dff3b9a436e3d32f9fd86fa34afe1ae5c4` |
| `MAS100ESP_200.crx.gz` | `04792c887e686c2fd38e9d0c3d314cfff885f2aa3e1afa4736e2ed2f0f5a871c` |
| `MAS100ESP_230.crx.gz` | `10279611a4006624be1c1a7f8f4964a63a414d105f4a0e2d59c55fc22e735233` |
| `MAS100ESP_330.crx.gz` | `a0980714e532f2c9aec30b8c31614ab7eec9fb29d258efc7b16a35ff7522493f` |
| `NKLG00GAB_200.crx.gz` | `e7880bbadb1418674ccc02b3618b8733723d7af6064caf21c74660a672d3eefe` |
| `NKLG00GAB_230.crx.gz` | `1bde6ad608bc70fa47ad21abd4a1bd155b0dae3c1a9b67da98210aeadb6b9ac4` |
| `NKLG00GAB_330.crx.gz` | `3233c83139706e92f422bf63115b6a15618aacdde50258030c2425906cb516de` |
| `POTS00DEU_200.crx.gz` | `7fe121b7f2b60bf51c610c1b0439f4f022a22e5d3063963e2b9e5a24e820a038` |
| `POTS00DEU_230.crx.gz` | `c000c2aa426bf5e3589c30eb3eb53090d00b0c3ca98d6f1fbb984e6f8b206069` |
| `POTS00DEU_330.crx.gz` | `4ba056d22e72f1f442b02cf62df9bca17a7ffd5640d4b0f57e9b1777ccbfe96f` |
| `REUN00REU_200.crx.gz` | `58b237925743424c4dbb024ed4a8d414e13d1462c66e1a2778d813e74246eeee` |
| `REUN00REU_230.crx.gz` | `0116343c8bcac43f2ff2ece29c2e644da32284b2ad4ab000a51b3f1127b0caab` |
| `REUN00REU_330.crx.gz` | `b10ba33cc4a4fd60262ec50b189512356c7dbb6701b6af4e3dc4c44adc4208e7` |
| `THTG00PYF_200.crx.gz` | `1e5d51c391b649e189af08e88de397020d22deafcabb0105ebd692cd91dadbbd` |
| `THTG00PYF_230.crx.gz` | `9352781398bb3e7c4ed58d261a726492b1463d1a4d8ae378238a8bdea1bfa506` |
| `THTG00PYF_330.crx.gz` | `0c405ef1c824d9e35d82a6dde69528b12bec1bb62e70ab064defc1730e5a2fd2` |
| `VILL00ESP_200.crx.gz` | `19766a775d517ac1611840f59f0f544524142243fd598729b2b8db7931c7c878` |
| `VILL00ESP_230.crx.gz` | `7df938fc351d7886282094a7f65e2c88459f46ef9243ea02141d2f61b5f946a5` |
| `VILL00ESP_330.crx.gz` | `7d26de0b988c30d8e49832d674816c630088a8dba6dd1c7ed4536ebe22f4788d` |
| `brdc200.rnx.gz` | `31631d88753a7462fcdb644244e54e57e33d05cdf6dcd9f8eeb69db0b6af6225` |
| `brdc230.rnx.gz` | `f1a23a2dcd3c0e3692de91d8e71c2fa51f2e4b9cbeab3cb0203841cfbf2a07d8` |
| `brdc330.rnx.gz` | `ceeef29e5f27943f29231a2f8a6f12f339a6f92582add7e453b3a2befb302492` |
