# 15. Rapports d'erreur remontés au hub — proposition (2 novembre 2026)

**Objet.** Demande du propriétaire (2/11, 06:44) : « ajoute dans l'API, et pour toi, un enregistrement
des journaux d'erreur à remonter à Hub de RTK Community pour correction éventuelle ». Qu'une station, un
rover ou une application signale au hub une erreur qu'il a rencontrée ; que le hub garde aussi ses
propres erreurs ; et que l'équipe (et un agent, par un export transmis par le propriétaire) les
retrouve regroupées, sans secret ni position.

Ce document vaut pour les stations (RTKBase, Station de RTK Community), les rovers (contrat
`docs/contrat-api-rover/`) et les applications. **Facultatif** : aucun client n'est tenu de l'utiliser.

## Envoyer un rapport

`POST /api/v1/reports` — avec un jeton de station (`st1`, mêmes règles de transport que le reste de
l'API des stations : HTTPS vérifié), un jeton d'appareil (`rv1`), ou **sans jeton** (rapport
anonyme, quota réduit).

```json
{
  "report_id": "1d1b3c8e-1c1f-4f7e-9d3c-3e8b2a0f5c11",
  "software": "rtkbase", "version": "2.8.0-fork.3", "platform": "linux-arm64",
  "level": "error", "code": "str2str_exit",
  "message": "str2str_ntrip s'est arrêté (code 1) après 120 s",
  "context": { "service": "str2str_ntrip", "restarts_1h": 3 },
  "occurred_at_utc": "2026-11-02T06:40:12.000Z"
}
```

| Champ | Règle |
| --- | --- |
| `report_id` | UUID facultatif : un rapport rejoué avec le même identifiant ne compte pas deux fois |
| `software`, `message` | obligatoires ; `message` ≤ 2 000 caractères |
| `level` | `error` ou `warning` |
| `code` | code stable de l'émetteur (≤ 128 caractères) : il sert au regroupement |
| `context` | objet ≤ 8 Kio, 4 niveaux au plus ; les champs de position et de secret (`lat`, `lon`, `position`, `ecef`, `gga`, `password`, `token`, `authorization`…) sont **retirés** |
| `origin` | sans jeton seulement : `rover` ou `app` (défaut `app`) |

Réponse `202 {"accepted": true, "fingerprint": "…"}`. Erreurs au format du document 5. Quotas :
120 rapports par heure par station ou appareil, 10 par heure et par adresse sans jeton
(`429 quota_exceeded`, `Retry-After`).

## Ce que le hub garde

- **Expurgé avant tout stockage** : jetons du hub (`st1.`, `rv1.`, `ra1.`), valeurs d'en-têtes
  `Authorization` (Basic, Bearer), valeurs de champs de type mot de passe, secret, jeton ;
  identifiants dans les adresses (`user:mot@hôte`, paramètres `user=`, `password=`, `token=`…) ; phrases
  NMEA (qui portent une position) réduites à leur type ; adresses IPv4 publiques masquées (les
  adresses privées du réseau local restent, utiles au diagnostic). Un rapport anonyme est rattaché à
  une empreinte courte de l'adresse, jamais à l'adresse elle-même.
- **Regroupement** par empreinte (origine, logiciel, code, message aux nombres près) et par heure,
  avec un compteur, la première et la dernière occurrence, les versions vues.
- **Erreurs du hub lui-même** : erreurs et avertissements des services du hub (back-office,
  contrôle qualité, PPP, SSR, transformation), même expurgation, origine `hub`. Les alertes
  d'exploitation (base dégradée, flux injoignable, antenne déplacée…) n'y figurent pas : elles ont
  leur propre suivi (alertes du back-office) et ne sont pas des défauts du logiciel.
- Rétention : celle des séries du hub (30 jours par défaut).

## Consulter et suivre (opérateurs)

- `GET /api/v1/reports?since_h=168&origin=station&status=open` — groupes, avec échantillons.
- `PATCH /api/v1/reports/{fingerprint}` `{"status": "acknowledged" | "fixed" | "ignored" | "open", "note": "…"}`.
- `GET /api/v1/reports/export?since_h=168` — **lot JSON à transmettre pour correction** :
  groupes et 5 échantillons de contexte, version et instance du hub, identifiants d'appareils
  remplacés par une empreinte courte. Sur le Pi : `./scripts/rapports-export.sh` écrit
  `~/rapports-rtkc-<date>.json` et en affiche le résumé ; le propriétaire le transmet à un agent.

## Ce que cela demande à RTKBase (proposition, sans obligation)

Envoyer, avec le jeton de station déjà prévu, les erreurs qui empêchent le flux ou l'API de
fonctionner (arrêt de `str2str`, port série absent, refus du caster, échec TLS, horloge
désynchronisée), avec un `code` stable et sans position ni secret dans le message. Rien n'est envoyé
sans le choix explicite du propriétaire de la station.

## Côté hub

Implémenté le 2/11 (`crates/hub/src/reports.rs`, `crates/hub/src/api/reports.rs`, migration 0022) ;
vérifié par `scripts/rapports-check.py`, que lance `scripts/e2e.sh` (expurgation, regroupement, export
sans jeton, quota anonyme, erreurs du hub présentes).
