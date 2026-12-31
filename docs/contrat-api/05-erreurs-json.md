# 5. Format d'erreur JSON — proposition

**Objet.** Qu'un client traite toutes les erreurs de la même façon, sans jamais recevoir de page HTML
(proposition P-5), et sache s'il peut réessayer et quand.

## Enveloppe

Toute réponse d'erreur sous `/api/` est du JSON, y compris 401, 404, 405, 413, 415, 429 et 5xx :

```json
{ "error": "trop de requêtes pour ce jeton", "code": "rate_limited",
  "retryable": true, "retry_after_s": 15, "request_id": "01JBX9R4M7Q2V8H3K5T0N6P1ZC" }
```

- **En-têtes** : `Content-Type: application/json`, `Cache-Control: no-store`, `X-Request-Id`
  (identique à `request_id`), et `Retry-After` quand `retry_after_s` est renseigné.
- **Champs** : `error` est un message lisible (français, susceptible d'évoluer) ; `code` est
  stable et sert à la logique du client ; `retry_after_s` vaut `null` si aucun délai n'est imposé.

Paramètre de requête mal formé sur une route de station (`limit=abc`, `source_generation=x`…) :
`400 invalid_query`, en JSON comme toute erreur (corrigé le 1/11 : l'extracteur du serveur rendait
auparavant du texte brut).

## Codes

| HTTP | `code` | `retryable` | Cas |
| --- | --- | --- | --- |
| 400 | `invalid_request` | non | corps ou paramètre invalide (détail dans `error`) |
| 401 | `unauthenticated` | non | jeton absent, mal formé ou inconnu |
| 401 | `token_revoked` | non | jeton révoqué ou expiré |
| 403 | `forbidden` | non | portée insuffisante ou autre point de montage |
| 404 | `not_found` | non | ressource ou point de montage inconnu |
| 409 | `conflict` | non | ressource déjà existante (inscription d'un point de montage pris) |
| 412 | `precondition_failed` | non | `If-Match` ne correspond plus (la source a changé de génération, document 6) |
| 413 | `payload_too_large` | non | télémétrie de plus de 16 Ko |
| 415 | `unsupported_media_type` | non | corps non JSON |
| 422 | `idempotency_key_reused` | non | même clé, corps différent (document 6) |
| 429 | `rate_limited` | oui | quota dépassé, `Retry-After` fourni |
| 500 | `internal` | oui | erreur inattendue (journalisée avec `request_id`) |
| 502 | `caster_unreachable` | oui | API du caster muette |
| 503 | `unavailable` | oui | démarrage, maintenance, base de données indisponible |

Un code inconnu du client se traite d'après le statut HTTP et `retryable` (document 1). Le port NTRIP
du caster n'est pas concerné : il répond selon le protocole NTRIP (document 7).

## Ce que cela demande à RTKBase

Rien avant revue. Une fois adopté : brancher la conduite sur `code` et `retryable`, afficher `error`
et `request_id` dans l'interface pour faciliter le diagnostic.

## Côté hub

Implémenté sur les routes de station, de rover et de rapports (1/11–2/11) : `code`, `retryable`,
`retry_after_s`, `request_id`, `Cache-Control: no-store`, paramètres invalides en JSON
(`400 invalid_query`). Étendu le 2/11 aux routes du back-office (comptes humains) : `error` inchangé
(l'interface s'en sert) plus `code` (`unauthorized`, `forbidden`, `not_found`, `bad_request`,
`conflict`, `caster_unavailable`, `internal`), `retryable`, `retry_after_s`, `request_id`,
`Cache-Control: no-store` ; route inconnue ou méthode non permise sous `/api/v1` : `404 not_found`
et `405 method_not_allowed` en JSON.

## Essai local (après accord)

Sur le serveur d'essai : chaque ligne du tableau provoquée par le simulateur ou `curl` et vérifiée (statut, `code`,
`retryable`, en-têtes), y compris une route inexistante et une méthode non permise.
