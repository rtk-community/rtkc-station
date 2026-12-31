# 12. Métadonnées déclarées de la station — proposition amendée (revue du 1/11/2026)

**Objet.** Que le hub connaisse l'antenne et le récepteur réels de chaque base, même quand le flux
ne les porte pas (1033 vide ou `ADVNULLANTENNA`, comme sur le banc EXA du 1/11/2026), pour
appliquer les corrections de centre de phase de l'ANTEX IGS, générer une sourcetable exacte
(format, systèmes, porteuses) et repérer une incohérence entre ce qui est déclaré et ce qui est
émis (document 10).

## Points d'accès

- `GET /api/v1/station/metadata` — portée `status:read`.
- `PUT /api/v1/station/metadata` — portée `metadata:write` (nouvelle, facultative), `If-Match` sur
  la génération courante (document 6) ; idempotent.

## Contenu (valeurs fictives)

```json
{
  "api_version": "1.0", "mountpoint": "CT01", "generation": 7341,
  "antenna": { "igs_type": "TWIVC6050", "radome": "NONE", "serial": "12345",
               "arp_height_m": 0.065, "height_reference": "ARP" },
  "receiver": { "model": "UM980", "firmware": "11833", "serial": null,
                "msm_level": 7, "rate_hz": 1 },
  "signals_declared": { "G": ["1C", "2W", "5Q"], "E": ["1C", "5Q", "7Q", "6C"], "C": ["2I", "6I", "1P", "5P"] },
  "updated_at_utc": "2026-11-01T15:00:00.000Z", "time_scale": "UTC"
}
```

| Champ | Règle |
| --- | --- |
| `antenna.igs_type`, `radome` | noms de l'ANTEX IGS (20 caractères au plus, radôme `NONE` si aucun) ; le hub répond `422 antenna_unknown` si le couple n'y figure pas, avec les types proches |
| `arp_height_m` | voir « Hauteur et excentricités » ci-dessous ; jamais de coordonnée |
| `receiver` | informatif ; sert au diagnostic (document 8) et à reconnaître les comportements propres à un modèle |
| `signals_declared` | ce que la station pense émettre ; comparé à ce que le hub reçoit |

## Hauteur, excentricités et signe (amendement)

- **Ce que porte la 1005** : la position du point de référence d'antenne (ARP). La 1006 y ajoute la
  hauteur de l'ARP au-dessus du repère au sol.
- **`arp_height_m`** : distance verticale **du repère au sol jusqu'à l'ARP**, positive vers le haut
  (convention RINEX `ANTENNA: DELTA H/E/N`, composante H).
- **`eccentricity_en_m`** (facultatif) : `[est, nord]` de l'ARP par rapport au repère, en mètres
  (composantes E et N de la même convention).
- **Règle contre la double application** : le hub ne retranche ni n'ajoute jamais `arp_height_m`
  ou les excentricités à la 1005, qui est déjà à l'ARP. Ces valeurs ne servent qu'à exprimer un
  résultat au repère au sol, et cette conversion est toujours indiquée dans la réponse. Seul cas
  inverse : une référence du hub enregistrée au repère au sol est ramenée à l'ARP avant diffusion
  (`docs/hub-c/point-reference.md`). Les
  corrections ANTEX (décalage et variations du centre de phase) s'appliquent **à partir de l'ARP**,
  séparément.
- **Antenne générique ou inconnue** : calibration non établie ; aucune obligation ANTEX. Le hub
  n'applique alors aucune correction et le dit dans le détail de chaque liaison.

## Ce que le hub en fait

- **ANTEX** : si la 1033 est vide ou générique, le type déclaré est utilisé pour corriger les
  lignes de base RTK et le PPP (aujourd'hui : correction seulement si les deux antennes d'une
  liaison sont connues par leur 1033) ; la source est indiquée dans le détail de la liaison.
- **Sourcetable** : champs `format-details`, `nav-system`, `carrier` générés à partir de ce qui est
  **reçu**, complétés par le déclaré.
- **Cohérence** : 1033 non générique et différente du déclaré → `antenna_mismatch` (document 10),
  sans rien remplacer.

## Ce qui n'est pas proposé

Aucune coordonnée ; aucun identifiant NTRIP ; aucune donnée personnelle du propriétaire (le contact
reste dans le compte du hub) ; aucun réglage poussé du hub vers la station.

## Ce que cela demande à RTKBase

Rien avant revue. Une fois adopté : envoyer les métadonnées au démarrage et à chaque modification
des réglages d'antenne ou de récepteur. Plus simple encore, et sans API : renseigner le type IGS
réel dans le message 1033 que RTKBase émet déjà.

## Côté hub

Implémenté le 1/11 : `GET` et `PUT /api/v1/station/metadata` (If-Match sur la
`source_generation`, `generation` du corps identique, idempotence durable, révision +1 par
opération, événement `metadata_declared`). Format vérifié (type IGS 20 caractères, radôme 4,
hauteur ±100 m). Vérification du type dans l'ANTEX **implémentée le 2/11** : si un fichier ANTEX est
déposé (`HUB_ANTEX`, sinon `PPP_ANTEX`, par exemple `data/antex/igs20.atx`), le couple type + radôme
doit y figurer, sinon `422 antenna_unknown` avec jusqu'à 8 types proches (même début de nom) ; sans
fichier, la vérification est sautée. **Usage du déclaré à défaut de 1033, ajouté le 2/11** : la
fonction SQL `base_antenna` retient la 1033 si elle nomme une antenne réelle, sinon (absente, vide,
`ADVNULLANTENNA`, `NONE`) le type IGS et le radôme déclarés, au format ANTEX. Elle alimente les
modèles d'antenne du PPP et des lignes de base RTK, et l'en-tête des fichiers RINEX. Une 1033 réelle
qui diffère du déclaré reste prioritaire (constat `antenna_mismatch` du document 10).

## Essai local (après accord)

Sur le serveur d'essai : base simulée émettant `ADVNULLANTENNA` et un décalage vertical de centre de phase
connu → écart vertical visible sur la liaison RTK ; déclaration du type exact → écart corrigé ;
type inexistant → `422 antenna_unknown` ; `If-Match` périmé → `412`.

## 12.x Mode base SSR et calcul régional (11/11/2026)

Décision du propriétaire : « c'est d'office Ginan s'il y a SSR ; s'il y a un problème, c'est en
orange et on dit pourquoi ».

- `GET /api/v1/meta` annonce `station_features: ["ssr_mode"]`. Une Station n'envoie `ssr_mode`
  qu'à un hub qui l'annonce (un hub d'avant refuserait tout le document).
- `PUT /api/v1/station/metadata` accepte `ssr_mode` (booléen). Vrai (récepteur B du mode base
  SSR : groupe d'antenne partagé, RINEX quotidien, antenne réelle) : la base est donnée à Ginan
  d'office (`bases.ginan_enabled`), journal de modération `ginan_auto_enabled` ; aucune case à
  cocher pour l'administrateur. Faux ou absent : rien ne change.
- `GET /api/v1/station/generations` rend `ginan: { base_enabled, running, skipped_reason }` :
  base donnée à Ginan, calcul régional en marche sur le hub, raison si la base est écartée
  (`ginan_state.skipped`). La Station l'affiche en vert, ou en orange avec la raison (« le hub
  n'a pas encore le calcul SSR régional en marche », « le hub écarte cette base : … »).
