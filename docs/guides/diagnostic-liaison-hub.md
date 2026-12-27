# Suivi de la télémétrie vers le Hub

L’opérateur peut distinguer un refus de télémétrie d’une interruption NTRIP. Les cinq mesures supplémentaires sont désactivées par défaut. La Station doit déjà envoyer de la télémétrie sur la liaison souhaitée. Dans l’environnement du service Station, définir `STATION_DIAGNOSTIC_HUB` à la valeur exacte du champ `url` de ce Hub, sans ajouter ni retirer de barre finale. Ne jamais y placer de jeton. L’accord porte sur les liaisons de cette URL dont la télémétrie est active.

Le relevé habituel contient alors sous `services` les champs suivants.

| Champ | Mesure |
|---|---|
| `telemetry_4xx` | Réponses HTTP 400 à 499 reçues pour la télémétrie, y compris les limitations de débit |
| `telemetry_errors` | Échecs de télémétrie toutes causes confondues, réponses 4xx incluses |
| `resumed_calls` | Premiers appels de la boucle du Hub relancés après un délai de reprise |
| `reports_dropped` | Rapports abandonnés |
| `disk_used_pct` | Pourcentage de blocs indisponibles pour le processus sur le volume du dossier Station, ou null si inconnu |

Les compteurs repartent de zéro avec la liaison. Seul un envoi accepté ultérieurement permet au Hub de voir les refus. Une interruption qui dure reste donc un défaut de visibilité. Aucun nouvel appel réseau, changement de portée, identifiant matériel ou texte d’erreur supplémentaire. Retirer la variable pour retrouver le contenu initial. Les clés et l’appairage sont inchangés.

## Vérification locale

Depuis `c_port`, construire `make -j4 build/rtkc-station`. Dans un espace réseau Linux limité à la boucle locale, lancer

```sh
unshare -rn sh -ec 'ip link set lo up && python3 -I -B station-reseau/banc/diagnostic_hub.py build/rtkc-station'
```

Le banc utilise trois Stations C temporaires et des serveurs HTTP fictifs sur 127.0.0.1. Il attend deux périodes de télémétrie pour contrôler la reprise après une réponse 429. Les deux autres cas vérifient l’absence des champs supplémentaires sans accord ou avec une URL différente.
