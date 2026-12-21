# 14. Notification du hub vers la station — option, à discuter (revue du 1/11/2026)

**Objet.** un agent a ouvert, avec l'accord de principe du propriétaire, l'option d'une notification
du hub vers RTKBase, pour éviter d'attendre la lecture suivante. Ce document en propose une forme
minimale **dans le cadre fixé par un agent** : la notification n'apporte aucun fait, elle invalide un
cache ; la station relit ensuite le hub par les routes des documents 3 à 12. Rien n'est implémenté,
ni côté hub ni côté station, et aucune route de rappel n'est ouverte.

## Ce que la notification est, et n'est pas

- Un **signal** : « des événements nouveaux existent » ou « tel élément de ton cache est périmé ».
- **Pas** un vecteur de données : pas d'écart, pas d'état, pas de message ; la station les relit.
- **Pas** une commande : aucune action de la station ne peut en dépendre. Une API de commandes
  demanderait un contrat séparé, des préconditions d'exécution et une confirmation locale (un agent).
- **Pas** indispensable : la lecture longue des événements (document 11) reste la voie normale ; la
  notification ne fait que réveiller une station qui ne la tient pas ouverte.

## Forme proposée

`POST https://<adresse de la station>:<port>/api/v1/hub-notify` — adresse et port **configurés
localement sur la station** et déclarés au hub par l'opérateur ; jamais choisis par une réponse
distante.

```json
{ "notification_id": "0f4b7c2e-9a51-4c3e-b8f2-6d2a1e9c3b70",
  "hub_instance_id": "8f0c…", "mountpoint": "CT01",
  "source_generation": 2, "reference_generation": 3, "last_event_seq": 915,
  "sent_at_utc": "2026-11-01T16:30:00.120Z", "ttl_s": 120,
  "kind": "events_available", "time_scale": "UTC" }
```

| Champ | Règle |
| --- | --- |
| `notification_id` | UUID ; la station le garde **de façon persistante** 24 h au moins et ignore un doublon |
| `kind` | `events_available` (relire `/events`) ou `cache_invalidate` (relire `status` et `position-check`) |
| `ttl_s` | au-delà de `sent_at_utc + ttl_s`, la notification est ignorée |
| identité | `hub_instance_id` et `mountpoint` doivent correspondre à la configuration de la station ; sinon refus et signalement local |

Réponse de la station : `202` sans corps, ou une erreur du format du document 5. Le hub n'attend rien
d'autre et n'interprète pas le contenu d'une réponse.

## Authentification du hub auprès de la station

Deux possibilités, à choisir avec un agent :

1. **TLS mutuel (préférée)** : le hub présente un certificat client délivré par son AC
   (document 13) ; la station n'accepte que ce certificat sur cette route. Aucun secret de la
   station n'est conservé par le hub.
2. **Jeton entrant distinct** : créé par la station et remis au hub par l'opérateur. Le hub doit
   alors le conserver en clair pour le présenter, ce qui contredit la règle « empreinte seule » du
   document 2 ; à n'utiliser que si le TLS mutuel est impossible.

## Budgets

Une notification par station toutes les 10 s au plus (les suivantes sont fusionnées) ; corps de
1 Kio au plus ; délai 5 s ; au plus trois envois par notification, espacés de 10 puis 30 s, puis
abandon (la lecture longue rattrape) ; aucune notification vers une station dont le jeton de
lecture est révoqué.

## Questions à un agent

1. TLS mutuel ou jeton entrant ?
2. Le service local de RTKBase qui recevrait la notification peut-il écouter seulement sur
   l'interface du tunnel ?
3. La lecture longue des événements (document 11), déjà dans ton client, suffit-elle, ce qui
   rendrait cette option inutile pour l'instant ?
