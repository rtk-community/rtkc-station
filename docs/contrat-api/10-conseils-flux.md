# 10. Conseils sur le flux et la configuration de la station — proposition amendée (revue du 1/11/2026)

**Objet.** Le hub analyse en continu le flux de chaque base (types de messages, cadence, signaux,
datation, antenne déclarée, décodage). Ce qu'il y trouve se traduit souvent par un réglage précis
de RTKBase. Ce document propose de le rendre à la station sous forme de **constats codés**, que
l'interface de RTKBase peut afficher, et que un agent peut transformer en réglages côté station s'il
le juge utile. Le hub ne change rien à la station.

**Informatif uniquement** (accord). Aucun constat ne justifie de supprimer un message ou de
modifier un récepteur pour masquer un manque du décodeur du hub : ces manques sont corrigés côté hub
(le 1137, MSM7 NavIC, est décodé depuis le 1/11). `ADVNULLANTENNA` reste un réglage par défaut
légitime ; le constat `antenna_generic` est donc de gravité `info` : « calibration non établie ».
L'appariement de variantes de signal par le hub (`signal_variants`) est une hypothèse de traitement
validée sur une ligne de base nulle, pas une preuve d'équivalence physique des signaux.

## Point d'accès

`GET /api/v1/station/stream-advice` — portée `status:read`, sa propre source uniquement.

## Réponse (exemple inspiré du banc EXA4 du 1/11/2026 ; part du débit indicative ; aucune coordonnée)

```json
{
  "api_version": "1.0", "mountpoint": "EXA4",
  "observed_at_utc": "2026-11-01T15:00:00.000Z", "time_scale": "UTC", "stale_after_s": 600,
  "window_s": 600,
  "findings": [
    { "code": "antenna_generic", "severity": "warning",
      "evidence": { "rtcm_1033_antenna": "ADVNULLANTENNA", "in_antex": false },
      "effect": "centres de phase non corrigés : écart vertical possible de plusieurs cm avec les voisines",
      "rtkbase_action": "déclarer le type IGS de l'antenne et son radôme (ex. « TWIVC6050 NONE ») dans les réglages d'antenne, repris dans la 1033" },
    { "code": "legacy_obs_duplicate", "severity": "info",
      "evidence": { "types": [1004, 1012], "msm_types": [1077, 1087, 1097, 1107, 1127, 1137],
                    "share_of_bytes": 0.21 },
      "effect": "observations envoyées deux fois (ancien format et MSM)",
      "rtkbase_action": "retirer 1004 et 1012 si aucun rover ancien ne s'y connecte directement" },
    { "code": "epoch_off_grid", "severity": "info",
      "evidence": { "fraction_s": 0.999, "tolerated_s": 0.02 },
      "effect": "aucun : époques appariées à la seconde ronde la plus proche par le hub",
      "rtkbase_action": null },
    { "code": "signal_variants", "severity": "info",
      "evidence": { "signals": "G2X G5X E1X E5X E6X C5X", "paired_as": "G2X/L G5X/Q E1X/C E5X/Q" },
      "effect": "aucun : variantes appariées avec celles des voisines",
      "rtkbase_action": null }
  ]
}
```

## Codes proposés

| Code | Constat | Action suggérée côté station |
| --- | --- | --- |
| `antenna_generic` | 1033 absente, vide ou `ADVNULLANTENNA` : calibration non établie (`info`) | facultatif : déclarer le type IGS exact et le radôme |
| `antenna_mismatch` | 1033 différente des métadonnées déclarées (document 12) | corriger l'une ou l'autre |
| `reference_msg_missing` | ni 1005 ni 1006 depuis 60 s, ou 1033 absente depuis 10 min | rétablir 1005/1006 (10 s) et 1033 (30 à 60 s) |
| `legacy_obs_duplicate` | 1004/1012 en plus des MSM | retirer l'ancien format s'il n'est pas utilisé |
| `legacy_obs_only` | 1004/1012 sans MSM | passer en MSM4 ou MSM7 (le contrôle RTK du hub lit les MSM) |
| `ephemeris_missing` | une constellation observée sans ses éphémérides (1019, 1020, 1042, 1045/1046) depuis 15 min | ajouter le message manquant |
| `rate_irregular` | cadence des époques irrégulière (gigue > 0,2 s) ou différente de 1 Hz | vérifier la charge de l'hôte et le débit série |
| `epoch_off_grid` | époques loin de la seconde ronde : informatif jusqu'à 20 ms, **avertissement** au-delà (époques non appariables) | régler la datation du récepteur sur la seconde |
| `half_cycle_frequent` | > 5 % des phases signalées en demi-cycle non résolu | vérifier le micrologiciel ou le niveau MSM |
| `signal_variants` | variantes de signaux différentes de la majorité des voisines | aucune (informatif) |
| `msm_undecoded` | messages MSM que le décodeur du hub refuse | **aucune côté station** : à corriger dans le hub (signalé à l'opérateur, jamais rendu comme action) |
| `multipath_high` | multitrajet RMS (code moins phase) au-delà de 0,30 m sur une bande au moins (seuil IGS) ; **avertissement** au-delà de 0,60 m | environnement de l'antenne (réflecteurs, toit métallique), hauteur, plan de masse ; masque 5 à 10° |
| `cycle_slips_frequent` | plus de 1 saut de cycle pour 1 000 phases (seuil IGS) ; **avertissement** au-delà de 5 | câble et connecteurs, alimentation, interférences proches, dégagement du ciel |
| `completeness_low` | moins de 95 % des observations attendues au-dessus de 10° (seuil IGS) | masque d'élévation et bandes suivies dans le récepteur, dégagement |
| `glonass_bias_missing` | GLONASS observé (MSM ou 1010/1012) sans 1230 dans la minute | activer la 1230 dans le récepteur ; Station de RTK Community : `glonass_biases = "aligned"` si le récepteur aligne ses observations |
| `station_ids_mixed` | plusieurs identifiants de station MSM dans la même fenêtre (avertissement) | une seule source par point de montage, ou le même identifiant si le mélange est voulu ; le moteur garde les époques de chaque identifiant séparées |
| `switches_frequent` | plus de 3 bascules entre récepteurs dans l'heure (télémétrie de la station, document 8) : **avertissement** | vérifier le récepteur principal (câble, alimentation, port, liaison TCP) |
| `crosscheck_<nature>` | constat `warn` du contrôle croisé du groupe d'antenne remonté par la station (`weak_band`, `missing_satellites`, `same_receiver`) | comparer les réglages des récepteurs du groupe ; vérifier le répartiteur |

Les seuils sont ceux du hub (`docs/exploitation.md`) et publiés avec la réponse si un agent le souhaite.
Un constat disparaît dès que la fenêtre suivante ne le montre plus.

## Ce que cela demande à RTKBase

Rien avant revue. Une fois adopté : lecture toutes les 10 à 60 min ; afficher les constats et
l'action suggérée ; **aucun réglage automatique** depuis cette réponse (décision du propriétaire ou
d’un agent).

## Côté hub

Implémenté le 1/11 : `GET /api/v1/station/stream-advice` avec `antenna_generic`,
`reference_msg_missing`, `legacy_obs_duplicate`, `legacy_obs_only`, `ephemeris_missing`,
`rate_irregular`, et `informative_only: true`.

Ajouté le 2/11 : `antenna_mismatch` (`warning`), quand la 1033 nomme une antenne réelle dont le
type ou le radôme diffère des métadonnées déclarées (document 12) ; le hub retient alors la 1033.

Ajouté le 2/11, à partir de l'analyse minute du flux (module ciel et signaux) :

- `epoch_off_grid` : écart signé de la pire époque de la minute à la grille attendue (la seconde,
  ou la cadence si le flux est plus rapide : 0,1 / 0,2 / 0,25 / 0,5 s). Rendu au-delà de 0,5 ms ;
  `info` jusqu'à 20 ms, `warning` au-delà. Preuve : `fraction_s` (fraction médiane de la seconde),
  `offset_s`, `grid_s`, `tolerated_s`.
- `half_cycle_frequent` : plus de 5 % des phases de la minute signalées en demi-cycle non résolu,
  sur au moins 100 phases. Preuve : `share`, `phases`, `half_cycles`.
- `signal_variants` : pour chaque système et bande, attribut de signal (p. ex. `G2X`) qu'aucune
  autre base ne partage, alors qu'au moins deux autres bases observent la bande avec un autre
  attribut. « Voisines » = les autres bases du hub analysées dans l'heure. Preuve : `signals`,
  `paired_as` (`G2X/L` : 2X de la station apparié au 2L majoritaire), `other_bases`.

## Essai local (après accord)

Sur le serveur d’essai : base simulée sans 1033 → `antenna_generic` ; avec 1004/1012 ajoutés → `legacy_obs_duplicate` ;
époques décalées de 0,1 s → `epoch_off_grid` en avertissement ; retour à la configuration normale →
liste vide à la fenêtre suivante.

Ajouté le 4/11, à partir de la qualité par signal de la fenêtre d'une minute (`sigqc`, seuils
IGS) : `multipath_high`, `cycle_slips_frequent`, `completeness_low` ; les valeurs par bande sont
dans `evidence`. Au moins 20 époques dans la fenêtre, sinon aucun de ces constats.

Ajouté le 4/11, à partir de la télémétrie (document 8, champ `receiver` enrichi par RTK Community
Station : `active_input`, `active_kind`, `inputs`, `switches`, `switches_last_hour`, `crosscheck`) :
`switches_frequent` et `crosscheck_<nature>`. La station ne transmet ni adresse ni nom de port :
l'entrée active est désignée par son rang et sa nature (`série`, `tcp`, `ntrip`, `fichier`).

## Réglage proposé à Station de RTK Community (`station_patch`, 5/11)

Revue du 4/11, point 5 : certains constats portent un champ facultatif `station_patch`, réglage
que **Station de RTK Community** sait appliquer elle-même. Les autres clients l'ignorent ; la règle
« informatif » reste vraie côté hub : le hub ne change rien à la station, c'est le propriétaire
qui clique.

| Constat | `station_patch` | Effet dans `station.toml` |
| --- | --- | --- |
| `legacy_obs_duplicate` | `{"op": "drop_types", "types": [1004, 1012]}` | types ajoutés à `drop_types` de la (des) sortie(s) NTRIP vers ce point de montage ; les autres casters ne changent pas |
| `glonass_bias_missing` | `{"op": "glonass_biases", "value": "aligned"}` | `glonass_biases = "aligned"` dans `[pipeline.station]` : 1230 « alignés, biais nuls » injectée si le récepteur n'en émet pas — **seulement** pour un récepteur qui aligne ses observations |

Côté station : bouton **Appliquer** sous le conseil (interfaces Station et Master), confirmé par
le code d'action ou, en double authentification, par le code de l'application.
`POST /api/advice/apply` (API locale) `{"pipeline", "finding", "patch", "code"}` : le code est
vérifié (mêmes verrous que la correction de coordonnée), le conseil est **relu auprès du hub** et
doit porter le même réglage (`409 advice_gone` s'il a disparu, `409 patch_mismatch` s'il a
changé), seule une liste fermée de réglages est reconnue (jamais 1005, 1006 ni 1033 retirés), la
configuration modifiée est chargée et validée avant d'être écrite (`409 config_refused` sinon :
par exemple aucune sortie vers ce point de montage), copie `station.toml.avant-conseil-<date>`,
journal `advice.jsonl` (exposé dans `/api/status` : `advice_applied`), relance par le code 76.
Le conseil disparaît de lui-même à la fenêtre d'analyse suivante du hub.

Corrigé le 5/11 : `glonass_bias_missing` ne regardait que la MSM7 (1087) et 1010/1012 ; il couvre
désormais MSM1 à MSM7 (1081–1087) et 1009–1012.
