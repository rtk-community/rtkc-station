# 7. Règles de reconnexion — proposition amendée (revue du 1/11/2026)

**Objet.** Qu'une station qui perd le caster ou le hub revienne sans insister en boucle, et sache
quoi faire de chaque réponse. Le port NTRIP du caster (2101) n'est pas modifié : ces règles décrivent
ses réponses telles qu'elles sont.

**Recul standard** : délai = max(minimum, min(plafond, base × 2^tentatives) × gigue), gigue
uniforme entre 0,5 et 1,0. **Les délais minimaux priment sur la gigue** (amendement) : la
gigue ne raccourcit jamais un minimum, ni un `Retry-After`. Le compteur revient à zéro après 60 s
de connexion stable.

## Source NTRIP (station → caster, port 2101)

Une source qui revient avec les mêmes identifiants reprend son point de montage en quatre secondes
environ si son ancienne liaison ne répond plus (`session_takeover` de caster.yaml, allumé d'origine) : la
réponse attend ce contrôle. Par l'accès TLS (port 443), c'est le frontal qui ferme l'ancienne liaison, en
30 secondes en général et jusqu'à une minute sur un réseau mobile lent : d'ici là, 409. Si l'ancienne répond encore, elle garde la place et la nouvelle reçoit 409 ; un
caster sans ce réglage ne libère la place qu'après 60 s sans données (`source_read_timeout`).

| Réponse ou événement | Conduite |
| --- | --- |
| Coupure TCP, fin de flux, délai dépassé | première reprise après 5 s au moins, puis recul standard (base 5 s, plafond 120 s) |
| `409 Conflict` (point de montage déjà alimenté) | ne pas réessayer avant 15 s, puis recul standard (base 15 s, plafond 120 s). Un 409 encore présent après 75 s cumulés est un **indice**, pas une preuve, qu'une autre machine alimente ce point de montage (amendement) : le signaler localement et continuer au rythme du plafond |
| `401` ou `ERROR - Bad Password` | arrêter la boucle ; nouvel essai toutes les 10 min au plus, en signalant l'erreur sur l'interface de la station |
| `404` ou sourcetable renvoyée (point de montage inconnu, quarantaine, archivage) | nouvel essai toutes les 5 min au plus |
| Connexion réussie | rien à notifier au hub : il détecte la nouvelle génération lui-même (document 4) |

Le hub ne voit pas les 409 refusés, qui ne créent pas de session. Pour une session fantôme, un
opérateur peut couper l'ancienne session (`DELETE /api/v1/sessions/{caster_id}`) ; une coupure
demandée par la station elle-même n'est pas proposée en v1.

## Client de l'API (station → hub)

| Réponse | Conduite |
| --- | --- |
| `retryable: true` avec `Retry-After` | attendre au moins `retry_after_s`, puis recul standard (plafond 300 s) |
| `retryable: true` sans délai (502, 503, 500, réseau) | recul standard (base 2 s, plafond 300 s) |
| `retryable: false` | ne pas réessayer la même requête ; corriger ou signaler |
| Télémétrie en attente | au plus 1 h de mémoire tampon ; au-delà, les plus anciens échantillons sont abandonnés |
| Cadences (accord du 1/11) | au moins 2 s entre deux requêtes quelconques ; `status` 10 s ; `generations` 60 s ; `position-check` 300 s ; `position-check/history` 900 s ; `stream-advice` et `metadata` 600 s ; télémétrie 60 s ; `events` en lecture longue continue (relance immédiate après une réponse, recul seulement sur erreur) |
| Quota | 30 requêtes par minute et par jeton ; au-delà 429 avec `Retry-After` |
| Durées de validité rendues par le hub (`stale_after_s`) | `status` 30 s, `generations` 300 s, `position-check` 600 s, `history` 1800 s, `stream-advice` et `metadata` 1200 s, `events` 120 s : chacune supérieure à la cadence de lecture, pour qu'une réponse lue à l'heure ne soit jamais déjà périmée |

**Tunnel WireGuard** : `PersistentKeepalive = 25` côté station ; aucune reprise applicative n'est
nécessaire après une reprise du tunnel, la source NTRIP suit les règles ci-dessus.

## Ce que cela demande à RTKBase

Le client d'API d’un agent applique déjà ces cadences (copie PC du 1/11). Le reconnecteur NTRIP
existant de RTKBase n'est pas modifié par ce lot ; ses délais restent à aligner séparément.

## Côté hub

Déjà en place : clients internes du hub en recul exponentiel (2 à 60 s, sans gigue) ; durées de
validité ci-dessus sur les routes de station (1/11). **Implémenté le 2/11** : quota de 30 requêtes par minute
et par jeton vérifié sur les routes de station (`429 quota_exceeded` avec `Retry-After`, réglable par
`HUB_STATION_QUOTA_PER_MIN`) ; gigue des clients internes du hub (contrôle qualité, PPP, SSR,
transformation) : recul × [0,5 ; 1,0], jamais moins de 2 s.

## Essai local (après accord)

Sur le serveur d'essai avec le simulateur : source coupée puis relancée (reprise à 5 s), deux sources sur le même
point de montage (409 pendant 60 s, puis reprise), mauvais mot de passe (arrêt, nouvel essai à
10 min), point de montage en quarantaine (404, 5 min) ; client d'API soumis à 429 avec `Retry-After`
respecté.
