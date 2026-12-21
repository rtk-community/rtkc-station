# Contrat 22 — État du moteur réseau, lu par le back-office

**Objet.** Le back-office du hub (écrans « VBS / réseau » : état et rovers, couverture, bases,
coordonnées, sondes) affiche l'état du moteur réseau du dépôt (`gnss-vrs` : VRS par rover et VBS
par tuiles, PR #248 à #267) **sans jamais le piloter**. Le moteur écrit un fichier ; le hub le lit.
Aucune commande ne remonte du hub vers le moteur par ce contrat.

Version du schéma : `rtkc.reseau.etat/1`. Toute évolution incompatible change le numéro ;
le hub refuse un numéro qu'il ne connaît pas et le dit à l'écran (« moteur plus récent que le hub »).

**Champs ajoutés sans changer le numéro.** Des champs peuvent s'ajouter à `/1` : ils sont
**additifs et facultatifs**. Un lecteur qui ignore les champs qu'il ne connaît pas lit toujours
le fichier, et le hub doit lire un fichier qui ne les a pas (moteur plus ancien) sans erreur :
champ absent = information inconnue, il n'affiche alors rien de plus qu'avant. Ajoutés à ce jour
(novembre 2026, PR #269) : `reglages.tuiles` et `tuiles[].sommets` (géométrie exacte des
tuiles), `bases[].raison_code` (code fermé de la raison), `position_proposee.repere`, `.point`,
`.ecart_plan_cm`, `.ecart_h_cm`, `temoins[].lat` et `.lon`. Retirer ou changer le sens d'un champ
reste une évolution incompatible.

## 1. Le fichier

- Chemin donné au moteur par `--etat-service FICHIER` (service et `repetition reseau`) et au hub
  par la variable `RESEAU_ETAT_FICHIER`. Défaut proposé : `/var/lib/rtkc/reseau/etat.json`.
  Commandes qui l'écrivent : voir § 2 bis.
- Écrit **toutes les 10 s** (`--etat-cadence-s`, entier de 2 à 60 s ; hors de ces bornes le moteur
  refuse de démarrer) et à chaque changement important (base mise de côté ou rendue, zone retirée
  ou rendue), **par remplacement atomique** (fichier temporaire caché du même dossier,
  `.NOM.<pid>.tmp`, `fsync`, droits, `rename`, `fsync` du dossier). Le hub ne lit jamais un
  fichier à moitié écrit, et ignore les fichiers cachés du dossier. JSON compact, UTF-8.
- Taille bornée : 4 Mio au plus ; au-delà, le moteur tronque `rovers` (champ `rovers_tronques`).
  Si l'état dépassait 4 Mio même sans rover, le moteur n'écrirait pas (et le dirait) : le hub
  verrait le fichier vieillir.
- Lisible par le hub, pas par tous : mode `0640` imposé quel que soit le masque du processus. Le
  groupe est celui du processus du moteur (ou du dossier si le bit `setgid` y est posé) : c'est à
  l'installation de donner au moteur et au hub un groupe commun.
- **Aucune donnée personnelle** : pas d'adresse IP, pas de nom d'utilisateur, pas de position
  exacte de rover. Un rover est un identifiant de session tiré au hasard, et sa position est
  arrondie à la tuile.
- Fraîcheur : si `ecrit_le` a plus de 60 s, le hub affiche « moteur muet depuis … » en rouge ;
  il n'invente aucun état. Le moteur réécrit le fichier même quand aucune époque n'arrive : si
  `ecrit_le` avance et `epoque` non, le moteur tourne mais ne reçoit plus de mesures.
- **Deux horloges.** `ecrit_le` et `moteur.demarre_le` sont l'heure du PC. `epoque` et tous les
  `depuis` sont l'heure des **données** (UTC, à l'époque près : le moteur voit chaque époque même
  quand il n'écrit pas). En direct elles ne diffèrent que du délai de la chaîne ; en rejeu accéléré
  ou en démonstration elles peuvent s'écarter de plusieurs jours. Le hub calcule donc « depuis
  combien de temps » par rapport à `epoque`, et la fraîcheur par rapport à `ecrit_le`.

## 2. Contenu

```json
{
  "schema": "rtkc.reseau.etat/1",
  "moteur": { "nom": "gnss-vrs", "version": "0.1.0+abc1234", "demarre_le": "2026-11-20T08:00:00Z" },
  "ecrit_le": "2026-11-20T08:12:30Z",
  "epoque": "2026-11-20T08:12:30Z",
  "cadence_s": 1,
  "reglages": { "mode": "vrs+tuiles", "tuile_km": 10, "pente_max_cm": 2, "refus_avant_renvoi_s": 3,
                "tuiles": { "forme": "hexagone", "taille_km": 10, "taille_deg": null, "orientation_deg": 0 } },
  "bases": [
    { "nom": "AGDE", "lat": 43.31, "lon": 3.47, "dans_le_reseau": true,
      "etat": "mise_de_cote", "raison": "nouvelle position stable, proposée à l'administrateur",
      "raison_code": "position_proposee", "depuis": "2026-11-20T08:05:00Z",
      "liaisons": 3, "liaisons_fixees": 3,
      "position_proposee": { "lat": 43.31000012, "lon": 3.47000019, "h": 52.081, "ecart_cm": 20.0,
        "repere": "declare", "point": "arp", "ecart_plan_cm": 2.0, "ecart_h_cm": -19.9 } },
    { "nom": "SET1", "lat": 43.40, "lon": 3.70, "dans_le_reseau": true,
      "etat": "en_service", "raison": null, "raison_code": null, "depuis": "2026-11-20T06:00:00Z",
      "liaisons": 3, "liaisons_fixees": 3, "position_proposee": null }
  ],
  "liaisons": [
    { "a": "AGDE", "b": "SET1", "km": 22.2, "fixee": true, "satellites_fixes": 14, "depuis": "…" }
  ],
  "triangles": [
    { "bases": ["AGDE", "SET1", "MTP2"], "ferme": true, "ecart_max_cycles": 0.0 }
  ],
  "temoins": [
    { "nom": "SETX", "lat": 43.397512, "lon": 3.692087, "zone_retiree": false, "ecart_cm": 1.2,
      "depuis": "…" }
  ],
  "tuiles": [
    { "id": 1234, "lat": 43.40, "lon": 3.60, "servie": true, "regle": "OK",
      "bases": ["AGDE", "SET1", "MTP2"], "pente_cm": 0.8, "abonnes": 2,
      "sommets": [[43.49001, 3.6], [43.445, 3.7069], [43.355, 3.7069],
                  [43.30999, 3.6], [43.355, 3.4931], [43.445, 3.4931]] }
  ],
  "rovers": [
    { "session": "r-7f3a", "mode": "vbs", "tuile": 1234, "regle": "OK",
      "servi_par": "tuile", "depuis": "…", "fixe_annonce": null }
  ],
  "rovers_tronques": 0,
  "charge": { "rovers": 2, "flux_tuiles": 1, "flux_personnels": 1, "cpu_ms_par_s": 0.9, "memoire_mio": 130 }
}
```

### Valeurs fermées

- `bases[].etat` : `en_service` | `mise_de_cote` (déplacement vu par les voisines, #248 ; aussi
  revenue ou repositionnée mais pas encore réintégrée, et position proposée en attente) |
  `suivi_perdu` (reste de côté, décision de l'administrateur) | `hors_reseau` (dans aucun triangle
  du maillage : moins de deux liaisons, ou liaisons et stations de surveillance seulement) |
  `muette` (aucune mesure livrée depuis plus de deux époques et demie dans le service en continu ;
  aucune à la dernière époque dans les autres commandes). Si plusieurs s'appliquent, la
  première de cet ordre l'emporte : `mise_de_cote`/`suivi_perdu`, `hors_reseau`, `muette`.
- `bases[].dans_le_reseau` : la base est dans au moins un triangle du maillage (faux exactement
  quand `etat` vaut `hors_reseau`).
- `bases[].raison` : texte court en français, ou `null` (en service). Le texte reste écrit ; il
  peut changer d'une version du moteur à l'autre (nombre de centimètres compris) : pour traduire
  ou trier, le hub lit `raison_code`.
- `bases[].raison_code` (ajouté) : code fermé, un par texte du moteur, `null` exactement quand
  `raison` l'est (base `en_service`) :

  | Code | `etat` | Texte du moteur | Sens |
  |---|---|---|---|
  | `deplacement_vu` | `mise_de_cote` | « déplacement de N cm vu par ses voisines » | saut confirmé par les liaisons vers ses voisines (#248) |
  | `position_proposee` | `mise_de_cote` | « nouvelle position stable, proposée à l'administrateur » | pas de retour : `position_proposee` est rempli, l'administrateur décide |
  | `position_appliquee` | `mise_de_cote` | « nouvelle position appliquée, réintégration après le calme » | nouvelle position appliquée d'office (jumeau par défaut ; service en continu avec `--bases-position-auto oui`), la base rentre après le calme |
  | `revenue` | `mise_de_cote` | « revenue à sa position déclarée, réintégration après le calme » | saut inverse vu : la base est revenue, elle rentre après le calme (le « retour attendu » est donc déjà vu) |
  | `mise_de_cote` | `mise_de_cote` | « mise de côté par la surveillance des bases » | tenue de côté par la surveillance sans que l'état en ait vu l'événement (écrivain lancé après) |
  | `suivi_perdu` | `suivi_perdu` | « plus suivie (liaisons défixées ou muettes) : décision de l'administrateur » | on ne sait plus où elle est |
  | `station_surveillance` | `hors_reseau` | « station de surveillance seulement » | déclarée station de surveillance dans le maillage |
  | `liaison_surveillance` | `hors_reseau` | « liaison de surveillance seulement » | toutes ses liaisons sont de surveillance |
  | `hors_maillage` | `hors_reseau` | « dans aucun triangle du maillage » | moins de deux liaisons, ou dans aucun triangle |
  | `muette` | `muette` | « aucune mesure reçue récemment » | voir `muette` ci-dessus |

  Liste fermée pour `/1` ; si un moteur plus récent en ajoutait un, le hub qui ne le connaît pas
  affiche le texte `raison` (il ne refuse pas le fichier).
- `bases[].position_proposee` : `{ "lat", "lon", "h", "ecart_cm", "repere", "point",
  "ecart_plan_cm", "ecart_h_cm" }` après un déplacement confirmé, sinon `null` (le hub l'affiche,
  l'administrateur décide ; aucune écriture par ce contrat). Degrés et mètres (latitude,
  longitude et hauteur sur l'ellipsoïde WGS84) ; `ecart_cm` : longueur du saut en trois
  dimensions (gardé pour compatibilité). Ajoutés :
  - `repere` : `declare` (seule valeur aujourd'hui). La position proposée est la **position
    déclarée de la base plus le saut mesuré** : elle est dans le repère de la position déclarée,
    sans transformation. Le moteur reçoit cette position telle quelle (message RTCM 1005/1006 de
    la base ; dans le jumeau sur données publiques, coordonnées du SINEX quotidien EPN ou RGP,
    solutions en principe IGS20 ≈ ITRF2020 à l'époque des données ; sur un réseau simulé, les
    coordonnées du simulateur) et ne connaît pas le nom de son repère (il ne lit pas le champ ITRF
    du 1005). Le hub, lui, le connaît (repère déclaré de la base ; le plus souvent RGF93 v2b =
    ETRF2000 à l'époque 2019.0, voir `docs/rtcm-transformation.md`) : c'est celui-là qu'il
    affiche. Une valeur explicite (`etrf2000`, `itrf2020_epoque`) ne viendra que le jour où le
    moteur transformera lui-même.
  - `point` : `arp` (point de référence de l'antenne) — vrai dans toutes les commandes : le
    repère d'une base du cœur est la position de son 1005, qui est l'ARP par définition (et l'ARP
    tiré du SINEX et de la hauteur d'antenne du RINEX dans le jumeau) ; le moteur n'y ajoute
    aucun décalage d'antenne. `centre_phase_l1` est réservé, aucune commande ne l'écrit.
  - `ecart_plan_cm` : saut horizontal (cm, positif) ; `ecart_h_cm` : saut vertical (cm, **signé**,
    positif vers le haut). `ecart_cm` vaut √(plan² + h²) à l'arrondi près.
- `reglages.mode` : `vrs` (une station virtuelle par rover) | `tuiles` (une par tuile) |
  `vrs+tuiles` (les deux écoutes à la fois).
- `reglages.tuiles.forme` (ajouté) : `hexagone` (VBS RTK Community, `tuiles charge --mode tuiles`) |
  `carre` (case de la grille de 0,05° en degrés).
- `tuiles[].regle` et `rovers[].regle` : `OK` | `BASE` (base mise de côté dans la zone) |
  `TEMOIN` (zone retirée par une station témoin) | `PEU` (trop peu de satellites ou de bases
  fixées) | `HORS` (hors du réseau) | `PENTE` (atmosphère trop variable : le rover reçoit sa
  propre station virtuelle) | `OUVERT` (le triangle ne ferme pas à cette époque : une
  fermeture d'entiers non nulle ; c'est un refus à part entière du moteur, en-tête
  `X-VBS-Rule: OUVERT`, ajouté ici pour ne pas le confondre avec `PEU`).
- `rovers[].mode` : `vrs` (demande à sa position) | `vbs` (demande par tuile).
- `rovers[].servi_par` : `tuile` | `personnelle` (VRS) | `base_proche` (repli NEAR par le caster).

### Sens des champs

- `cadence_s` : intervalle entre deux époques du réseau (s), pas la cadence d'écriture.
- `reglages.tuile_km` : rayon (centre-sommet, km) de la tuile hexagonale du VBS RTK Community ;
  `null` pour la grille fixe de 0,05° du mode écoute (`gnss-vrs ecoute`, `--ecoute-tuile`).
- `reglages.pente_max_cm` : écart prévu au-delà duquel un rover reçoit sa station personnelle.
- `reglages.tuiles` (ajouté) : la géométrie des tuiles que le moteur utilise vraiment, pour que
  le hub trace exactement la même chose (`null` : aucune tuile ; aucune commande actuelle ne
  l'écrit `null`) :
  - `hexagone` : `taille_km` = rayon centre-sommet (le même nombre que `tuile_km`), `taille_deg`
    `null`. Hexagones réguliers posés sur le plan tangent à l'origine du pavage, un sommet au
    nord de ce plan : `orientation_deg` `0`. Loin de l'origine, la convergence des méridiens les
    tourne un peu par rapport au nord local (≈ Δlon·sin lat : 0,15° à 17 km à l'est, vers 43° N) ;
    les `sommets` en tiennent compte.
  - `carre` : la grille de 0,05° du service en continu (`repetition reseau`, écoute
    `--ecoute-tuile`) et de `ecoute`/`simule`. Une case est un carré **en degrés** : 0,05° de
    latitude sur 0,05° de longitude, centré sur un multiple de 0,05° (un point va à la case de
    centre le plus proche) ; `taille_deg` `0.05`, `taille_km` `null` (en km, la case fait 5,6 km
    du nord au sud et environ 4,0 km d'est en ouest à 43° N : ce n'est pas un carré en km).
    `orientation_deg` `0` : côtés le long des méridiens et des parallèles.
  - `orientation_deg` : rotation (degrés, sens des aiguilles d'une montre) par rapport à la
    position de référence (hexagone : un sommet au nord ; carré : côtés nord-sud et est-ouest).
    `0` dans les deux cas aujourd'hui.
- `liaisons[].fixee` : au moins 4 satellites ont leur entier de voie étroite à cette époque (le
  seuil du cœur pour sa première fixation) ; `satellites_fixes` : leur nombre.
- `triangles[]` : `ferme` vrai si ses trois liaisons sont fixées et qu'aucune fermeture n'échoue ;
  `ecart_max_cycles` : la plus grande fermeture non nulle (cycles) s'il y en a une, `0.0` s'il
  ferme, `null` si l'on ne peut pas le dire (une liaison n'est pas fixée).
- `temoins[]` : `zone_retiree` vrai si ce témoin a retiré au moins une zone ; `ecart_cm` : écart
  en trois dimensions à sa position connue, à sa dernière époque fixée (`null` avant la première).
  `lat`, `lon` (ajoutés) : position du témoin en degrés (celle de son message 1005, son ARP,
  arrondie à 1e-6°), `null` tant qu'elle n'est pas reçue. La station témoin n'est pas une base du
  réseau : elle n'est pas dans `bases[]`.
- `tuiles[]` : `id` est l'identifiant RTCM de la station de la tuile ; `lat`, `lon` son centre.
  `pente_cm` : écart prévu au **bord** de la tuile (à son rayon), pour le pire satellite, dans le
  triangle de son centre. `abonnes` : rovers rattachés à la tuile. `sommets` (ajouté) : liste de
  `[lat, lon]` en degrés, arrondis à 1e-5° (environ 1 m), dans le sens des aiguilles d'une
  montre, polygone **non refermé** (le premier point n'est pas répété) : 6 points pour un
  hexagone (le premier au nord du plan du pavage), 4 pour une case de 0,05° (nord-ouest,
  nord-est, sud-est, sud-ouest). Ce sont les bords exacts que le moteur utilise pour ranger un
  rover dans la tuile (sur l'ellipsoïde, à l'arrondi près ; la marge qui évite les bascules d'un
  rover en bordure n'y est pas). Deux tuiles voisines ont des sommets communs.
- `rovers[]` : `session` vaut `r-` et 8 chiffres hexadécimaux tirés au hasard à la connexion,
  oubliés à la déconnexion ; `tuile` : `id` de sa tuile (sa seule position) ; `depuis` : début de
  la session ; `fixe_annonce` : vrai si sa dernière GGA annonce « RTK fixe » (qualité 4), faux pour
  une autre qualité, `null` sans GGA.
- `charge` : `rovers` compte **tous** les rovers, même ceux retirés par la troncature ;
  `flux_tuiles` : tuiles servies ; `flux_personnels` : stations personnelles servies ;
  `cpu_ms_par_s` : temps de calcul du processus depuis l'écriture précédente ; `memoire_mio` :
  mémoire résidente.
- `moteur.version` : version du moteur (`0.1.0`) ; la partie `+commit` est facultative, le moteur
  ne l'écrit pas encore.

### Valeurs nulles

Seuls ces champs peuvent valoir `null` : `epoque` et `cadence_s` (avant la première époque),
`reglages.tuile_km`, `reglages.pente_max_cm`, `reglages.refus_avant_renvoi_s`,
`reglages.tuiles` (aucune tuile), `reglages.tuiles.taille_km` (carré), `reglages.tuiles.taille_deg`
(hexagone), `bases[].raison`, `bases[].raison_code` (les deux ensemble),
`bases[].position_proposee`, `triangles[].ecart_max_cycles`, `temoins[].lat` et `temoins[].lon`
(position du témoin pas encore reçue), `temoins[].ecart_cm`,
`tuiles[].pente_cm`, `rovers[].tuile`, `rovers[].fixe_annonce`, `charge.cpu_ms_par_s` et
`charge.memoire_mio` (hors Linux). Une liste vide veut dire « rien de ce genre » : pas de témoin,
pas de tuile occupée, pas de rover. Un champ ajouté **absent** (moteur plus ancien) n'est pas un
`null` : c'est « inconnu » ; `tuiles[].sommets` n'est jamais vide quand il est écrit. Avant la
naissance du cœur (les premières époques au démarrage), `bases`, `liaisons` et `triangles` sont vides et `epoque` est `null`.

## 2 bis. Ce que chaque commande remplit

| Commande | Rempli | `null` ou vide, et pourquoi |
|---|---|---|
| `gnss-vrs repetition reseau` (le service en continu) | tout : bases avec surveillance (#248) et `raison_code`, liaisons, triangles, témoin (`--temoin`) avec sa position, rovers des deux écoutes, tuiles de 0,05° des rovers par tuile avec leurs 4 `sommets`, `reglages.tuiles` = `carre` 0,05° (dans tous les modes : `rovers[].tuile` est une case de cette grille, même pour un rover VRS), charge | `tuile_km`, `pente_max_cm`, `tuiles[].pente_cm` : pas de contrôle de pente sur la grille de 0,05° ; `reglages.tuiles.taille_km` : la case n'a pas de taille fixe en km. `temoins[].lat`/`lon` : `null` jusqu'au 1005 du témoin. `servi_par` n'y vaut jamais `base_proche` : un rover refusé est rendu au caster, qui le sert de la base la plus proche, et le moteur ne le voit plus (il sort de `rovers`). |
| `gnss-vrs repetition jumeau` (rejeu hors ligne, même chemin) | bases, liaisons, triangles, témoin (`--temoin oui`), écrit une dernière fois à la fin ; `reglages.tuiles` comme le service en continu | pas de rover ni de tuile (le jumeau n'en a pas) ; une nouvelle position de base y est appliquée d'office par défaut (`raison_code` `position_appliquee`), `position_proposee` reste alors `null` (`--bases-position-auto non` : proposée, `position_proposee`, avec `repere` `declare` : ici le repère du SINEX du jour). |
| `gnss-vrs ecoute` / `simule` (démonstration, une époque en mémoire) | bases, liaisons, triangles de l'époque en mémoire, rovers servis le temps de leur connexion ; `reglages.tuiles` = `carre` 0,05°, 4 `sommets` par tuile | pas de surveillance des bases ni de témoin (`raison_code` seulement `hors_*` ou `muette`) ; une connexion n'y dure que quelques dixièmes de seconde : `rovers` est presque toujours vide. `cadence_s`, `refus_avant_renvoi_s` : `null`. |
| `gnss-vrs tuiles charge --mode tuiles` (banc du VBS par tuiles) | tout le service par tuiles : tuiles hexagonales avec `pente_cm` et leurs 6 `sommets`, `reglages.tuiles` = `hexagone` (rayon, orientation 0), rovers servis par tuile, station personnelle ou base la plus proche | pas de surveillance des bases ni de témoin dans ce banc (`temoins` vide, pas de `position_proposee`) ; `reglages.tuiles.taille_deg` : `null` ; `fixe_annonce` : `null` (pas de GGA) ; `refus_avant_renvoi_s` : `null` (repli immédiat). |

## 3. Ce que le hub en fait

- Écran **État et rovers** : `charge`, `rovers` (sans position), fraîcheur, règle de chaque rover.
- Écran **Couverture** : `tuiles` sur la carte (servie / règle), tracées avec `tuiles[].sommets`
  (à défaut, fichier plus ancien : un symbole au centre), `temoins` à leur `lat`/`lon`.
- Écran **Bases du réseau** : `bases` (raison traduite d'après `raison_code`, texte `raison` à
  défaut ; position proposée avec son repère et son point, sauts en plan et en hauteur),
  `liaisons`, `triangles` ; bouton « Remettre en service » et
  « Accepter la position proposée » seulement **affichés**, désactivés, avec la mention « à venir »
  (ces actions passeront par un contrat d'écriture séparé, plus tard).
- Écran **Coordonnées** : inchangé (import, qualification) ; la colonne « dans le moteur » vient de
  `bases[].dans_le_reseau`.
- Écran **Sondes** : `temoins` et rovers de contrôle.

## 4. Essais exigés

- Moteur : le fichier respecte le schéma (essai de sérialisation sur le réseau simulé), remplacement
  atomique (lecteur concurrent qui ne voit jamais de JSON invalide), taille bornée, aucune IP.
  Champs ajoutés : présents dans ce qu'écrit le moteur ; un lecteur de la première version (sans
  ces champs, qui ignore les inconnus) lit les deux exemples et le fichier du moteur ; un fichier
  sans ces champs se lit dans les types du moteur ; sommets des hexagones à un rayon du centre,
  deux voisines avec deux sommets communs, coins des cases de 0,05° ; un code par raison.
- Hub : lire aussi un fichier sans les champs ajoutés (moteur plus ancien) et un `raison_code`
  inconnu (afficher `raison`).
- Hub : lecture d'un fichier valide, d'un fichier absent, périmé, tronqué, d'un schéma inconnu,
  d'un fichier trop gros ; aucun plantage, message clair dans chaque cas.
- Un fichier exemple versionné : `docs/contrat-api/exemples/etat-moteur-reseau.json` (écrit à la
  main, montre une base mise de côté) et `docs/contrat-api/exemples/etat-moteur-reseau-rejeu.json`
  (écrit par le moteur sur le rejeu du triangle simulé, deux rovers : essai
  `le_service_ecrit_l_etat_du_moteur_pour_le_hub` avec `ETAT_REJEU_SORTIE=FICHIER`).
- Côté moteur, ces essais sont dans `crates/gnss-vrs/src/etat_service/essais.rs`,
  `repetition/reseau.rs` et `service.rs` (essais `etat_service::…`, dont
  `les_champs_ajoutes_ne_genent_pas_un_lecteur_de_la_premiere_version`,
  `la_geometrie_des_tuiles_est_celle_du_moteur`, `codes_de_raison_et_position_du_temoin`,
  `le_service_ecrit_l_etat_du_moteur_pour_le_hub`, `le_rover_servi_est_inscrit_le_temps_de_sa_connexion`).
