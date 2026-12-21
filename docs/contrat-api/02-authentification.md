# 2. Authentification des stations — proposition amendée (revue du 1/11/2026)

**Objet.** Qu'une station ne puisse lire que l'état de sa propre source, qu'aucun secret ne soit
conservé en clair par le hub, et que la perte d'un jeton ne donne accès ni aux autres stations ni à
l'administration.

## Règles

| Élément | Règle |
| --- | --- |
| Forme | `Authorization: Bearer st1.<token_id>.<secret>` — `token_id` public (12 caractères), `secret` de 32 caractères aléatoires |
| Portées | `status:read` (défaut, lecture de sa source seulement, aucun POST) ; `telemetry:write` (facultative, activée seulement si un agent la souhaite) ; `reference:declare` et `metadata:write` (facultatives, documents 9 et 12) ; `operations:read` (consultation sans effet d'une écriture, document 6) |
| Émission | par un opérateur (`POST /api/v1/bases/{mp}/station-tokens`, corps `{"scopes": [...], "expires_days": n}`) ; secret rendu **une seule fois** ; liste sans secret (`GET` même chemin) ; révocation `DELETE /api/v1/station-tokens/{token_id}` (implémentés le 1/11) |
| Stockage serveur | empreinte argon2 + `token_id`, portées, dates ; **jamais le secret** |
| Stockage station | fichier Linux ordinaire de l'utilisateur du service, mode 0600, sans lien symbolique (client) ; permissions Windows non qualifiées ; jamais dans une URL, un journal ou un dépôt |
| Rotation | un nouveau jeton coexiste 24 h avec l'ancien, puis l'ancien est révoqué ; révocation immédiate possible par l'opérateur |
| Transport | **HTTPS vérifié partout, y compris dans le tunnel WireGuard** (amendement : un booléen « via_vpn » ne prouve pas la route) ; HTTP seulement sur la boucle locale pour les essais. Détail : document 13 |
| Comptes humains | hors contrat : JWT 12 h, rôles `viewer`, `owner`, `operator`, `admin` |

Le mot de passe NTRIP de la source reste distinct du jeton d'API : le caster amont l'exige en clair
dans `source.auth`, donc le hub le conserve tel quel (le hachage de ce fichier est proposé à l'amont).
Le jeton n'est jamais accepté en paramètre d'URL sur les routes de station.

## Ce que cela demande à RTKBase

Fait dans la copie PC d’un agent (1/11) : jeton dans un fichier 0600, en-tête `Authorization`, arrêt
de tous les appels à 401 ou 403.

## Côté hub

Implémenté le 1/11 : format `st1.<token_id>.<secret>`, empreinte argon2, portées, émission et
révocation par un opérateur, refus d'un jeton présent dans l'URL (`401 token_in_url`), codes
`token_missing`, `token_format`, `token_unknown`, `token_revoked`, `token_expired`. Refus des
routes de station hors HTTPS (document 13) : implémenté le 1/11. **Rotation implémentée le 2/11** :
`POST /api/v1/station-tokens/{token_id}/rotate` (opérateur) rend une seule fois un nouveau jeton,
mêmes base et portées, valable au moins 30 jours (ou la durée restante de l'ancien si elle est plus
longue) ; l'ancien reste valable **24 h au plus** puis expire ; la station reçoit l'événement
`token_rotation_due` (document 11) ; un jeton déjà remplacé ne peut pas l'être une seconde fois.

## Essai local (après accord)

Sur le serveur d’essai : émission d'un jeton pour une base simulée, lecture de son état (200), lecture de l'état
d'une autre base (403 `forbidden`), jeton révoqué (401 `token_revoked`), jeton dans l'URL (401),
HTTP clair hors tunnel (refusé). Aucun secret dans les journaux du hub (vérifié par grep).

### Coordination et révocation individuelles (0116)

FR : le renouvellement verrouille le jeton d’origine jusqu’au commit. Deux appels
concurrents ne créent qu’un successeur. La révocation requiert les droits opérateur
et la vérification MFA prévue par la politique du Hub. Révocation et journal
d’audit sont atomiques ; répéter la révocation est sans effet supplémentaire.
Une défaillance d’audit annule l’opération. Ces opérations concernent le jeton
sélectionné, pas toutes les stations ni tous les jetons d’un même point de montage.

EN: renewal locks the original token through commit, so concurrent requests create
only one successor. Revocation follows operator/MFA policy and commits with its
audit entry; retries do not add another entry. Audit failure rolls back the action.
Operations target one token, not every station or every token for a mountpoint.
