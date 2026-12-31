# Document 19 — Agents de la station et agent réseau du hub

Statut : implémenté (6/11/2026). Demande du propriétaire : « IA interne avec plusieurs agents pour
le contrôle et le suivi sans avoir recours à une IA externe payante, en corrélation avec le hub ».

Rien ici n'appelle un modèle extérieur ni ne demande une clé : les agents sont des règles, des
statistiques apprises sur place (ciel de l'antenne par jour sidéral, régressions) et un
rapprochement entre bases. Ils **conseillent** ; aucune action n'est faite à leur place, sauf la
retenue décrite au § 4 (le hub s'abstient d'une action automatique).

## 1. Annonce des fonctions (`status.features`)

`GET /station/status` (document 3) porte désormais :

```json
"features": ["agents", "fleet_context"]
```

- `agents` : le hub accepte le champ `agents` de la télémétrie (§ 2) ;
- `fleet_context` : le hub sert `GET /station/fleet-context` (§ 3).

Une station n'envoie le champ et ne lit la ressource que si le hub les annonce : un hub plus
ancien refuse un champ de télémétrie inconnu (`payload_fields`), il ne reçoit donc rien de
nouveau. Une station plus ancienne ignore `features`.

## 2. Télémétrie : champ `agents` (document 8)

```json
"agents": {
  "v": 1,
  "steps": 1234,
  "learning_ratio": 0.42,
  "diagnoses": [
    { "class": "diag.constellation:R", "family": "signal.sys:R", "level": "warning",
      "confidence": 0.7, "agents": ["signal"], "since_utc": "2026-11-06T05:12:00Z" }
  ]
}
```

- 20 diagnostics au plus ; `class` et `family` de 64 caractères au plus ; `level` parmi `info`,
  `warning`, `critical` ; `confidence` de 0 à 1 ; `agents` : 8 noms courts au plus. Tout autre
  champ est refusé (`agents_shape`, 422), comme les clés de coordonnée, d'adresse ou de secret
  (`private_field_refused`, document 8).
- **Pas de texte libre** : ni titre, ni indice, ni nom d'hôte (un caster nommé dans un indice reste
  sur la station). Le hub nomme les familles lui-même.
- `learning_ratio` : part des créneaux de jour sidéral déjà appris par l'agent Signal (0 à 1).

### Familles

| Famille | Ce que la station a vu |
|---|---|
| `signal.cn0` | C/N0 en baisse sur toutes les bandes |
| `signal.sats` | moins de satellites que d'habitude (même ciel les jours précédents) |
| `signal.sys:<S>` | constellation `S` (G, R, E, C, J, S, I) absente du flux |
| `signal.band:<b>` | une seule bande affaiblie (`1`, `2`, `5`, `6`, `7`) |
| `flux.caster` | caster injoignable (ou nom introuvable) |
| `flux.caster_refused` | identifiants refusés, point de montage inconnu ou déjà alimenté |
| `flux.internet` | aucun caster ni le hub ne répondent |
| `flux.receiver` | récepteur injoignable, muet ou qui décroche |
| `flux.latency` | latence du flux en hausse |
| `materiel.power` | sous-tension, bridage |
| `materiel.temp` | surchauffe prévue |
| `materiel.disk` | disque bientôt plein |
| `position` | position du récepteur différente de la déclarée, antenne déplacée |

Classes du récepteur : `diag.receiver_down`, `diag.receiver_silent`, `diag.receiver_flapping`
(famille `flux.receiver`). D'autres familles (`diag.memory`, `diag.cpu`, `diag.clock`, `diag.push`, `diag.records`…) peuvent
apparaître ; le hub les compte de même.

## 3. `GET /station/fleet-context` (portée `status:read`)

```json
{
  "api_version": "1.0", "mountpoint": "MABA", "hub_instance_id": "…", "time_scale": "UTC",
  "observed_at_utc": "2026-11-06T05:20:00.000Z", "stale_after_s": 300,
  "reporting": 6, "watched": 9,
  "events": [
    { "family": "signal.sys:R", "label": "GLONASS absent", "level": "warning",
      "cause": "constellation indisponible ou en maintenance (avis NANU, NAGU, CSNO), ou mise à jour commune de firmware",
      "count": 5, "total": 6, "sources": ["stations"], "includes_you": true }
  ]
}
```

- `reporting` : stations qui ont rendu leurs agents dans les 15 dernières minutes ; `watched` :
  bases jugées par la surveillance du hub dans les 5 dernières minutes.
- Un **mode commun** est une famille vue au même moment sur **au moins deux bases et au moins
  30 %** des bases concernées (celles qui rendent leurs agents pour une famille venue des
  stations, celles que juge la surveillance pour une famille venue du hub, les deux réunies si la
  famille vient des deux).
- **Jamais le nom des autres bases** ; `includes_you` dit seulement si la station appelante en fait
  partie. Cadence côté station : 120 s. Calcul gardé 30 s par le hub.

Les familles venues du hub : `position` (verdict `moved`), `flux.latency` (`network`),
`materiel.equipment` (`equipment`), `hub.silent` (`silent`), et `signal.sats` quand le nombre de
satellites mesuré par le QC tombe sous 70 % de sa valeur des 24 h.

## 4. Effets sur le hub

À chaque passage de la surveillance automatique (toutes les minutes), l'agent réseau calcule
d'abord les modes communs :

- **aucune action automatique** (rétrogradation, quarantaine, correction de position) sur un
  verdict en mode commun : plusieurs bases qui « bougent » ensemble accusent les corrections ou la
  référence du réseau, pas les antennes ;
- les alertes par base de ce verdict passent au niveau information, annotées (« mode commun :
  N bases sur M ») ; « antenne déplacée » reste au niveau attention ;
- une alerte `fleet:<famille>` (source `agents`) est levée pour les opérateurs, résolue d'elle-même
  quand le mode commun cesse ;
- `GET /api/v1/fleet/agents` (équipe) rend les modes communs **avec** les bases touchées et les
  diagnostics de chaque station ; `GET /api/v1/agent/brief` les reprend (`internal_agents`) pour
  les comptes IA. Chaque base de ce résumé porte aussi `causes` : la cause de ses pannes selon le hub, sa
  certitude, ses preuves et ce qui manque (`docs/hub-c/ia-interne.md`) ; liste vide sans panne, `null` si la
  lecture a échoué. Le texte d'une alerte et le champ `cause` d'un mode commun donnent une cause générale,
  écrite sans ces mesures : en cas de désaccord, `causes` fait foi. `hors_table` avec la
  preuve `relayee`, `quarantaine` ou `archivee` : base d'un autre caster, ou retirée par le hub ; pas une Station à dépanner.

## 5. Effets sur la station

Le coordinateur de la station marque chaque diagnostic :

- `commun` : sa famille est en mode commun ; niveau abaissé à l'information pour les familles de
  signal et de caster injoignable (un refus du caster reste critique : la base ne diffuse plus),
  geste « cause commune à plusieurs bases : rien à faire sur cette station » en tête ;
- `local` : le hub suit au moins trois bases qui rendent leurs agents et aucune n'a la même
  chose ;
- `inconnu` : pas de contexte (sans hub, hub ancien, contexte pas encore lu).

`GET /api/agents` (station) rend les agents, les diagnostics, les constats bruts, le journal des
levées et résolutions, l'avancement de l'apprentissage et le contexte du réseau.
