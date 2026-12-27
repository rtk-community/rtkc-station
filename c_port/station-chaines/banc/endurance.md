# Qualification de la diffusion en continu

Depuis c_port, sur une machine de banc.

| Commande | Horloge | Mesure |
| --- | --- | --- |
| make essai-endurance | 2 heures simulées | Contrôle court du routeur |
| make endurance-30j | 30 jours simulés | Minuits, semaines, remise à l’heure, silence, reconnexion, base lente |
| make endurance-temps-reel | 30 jours à cadence réelle | Même scénario, réveil sur horloge monotone |

Le premier passage fixe `failover_after_s` à 90 secondes pour garder l’entrée active entre deux mesures espacées d’une minute. Les deux bancs simulés rejouent ensuite le scénario en omettant ce réglage et vérifient que le défaut vaut 10 secondes. À 10 secondes, l’entrée peut être inactive entre deux mesures mais doit être active à chaque arrivée. Les deux passages exigent toutes les trames et toutes les fins d’époque. Les mesures de ressources sont cumulées sur le processus. Le banc en temps réel garde un seul passage à 90 secondes de délai.

Le banc s’arrête à la première trame ou fin d’époque manquante. Les sept familles MSM sont présentées chaque minute de réception. Le rapport journalier cumule les trames brutes, les trames émises, les époques fermées, le maximum de mémoire résidente Linux en Kio et le temps processeur du banc. Le maximum ne redescend jamais. Une hausse ne suffit pas à démontrer une fuite. Le test utilise une cellule synthétique, sans réseau ni disque de données. Le mode à cadence réelle ne mesure pas les entrées et sorties du service. Ne pas extrapoler ses chiffres au boîtier complet.

## Essai avant publication

1. Relever la révision, le compilateur, les options, la carte, la RAM, le stockage, l’alimentation et le système. Commencer sur la plus petite carte disponible. Répéter sur Pi 5. Conserver la version précédente pour la comparaison.
2. Sur un banc dédié sans accès extérieur, lancer la Station avec de faux récepteurs et casters sur la seule boucle locale. Exécuter également les bancs de position de base, de sortie lente et de secours. Rejouer des captures autorisées des familles u-blox, Unicore et Septentrio, séparément puis avec secours. Répéter à 1 Hz et à une mesure par minute. Aucune commande vers les appareils.
3. Sur trente jours réels avec le service complet, simuler perte de réseau, refus du caster, reprise, client lent, gel du primaire, disparition du secours et redémarrage. Vérifier la première position de chaque session et le retour des corrections avec un décodeur indépendant. Ne provoquer aucune coupure sur une carte en exploitation.
4. Échantillonner depuis le banc la mémoire résidente actuelle et maximale, le temps processeur, les descripteurs ouverts, les octets écrits sur le support, le retard et les événements de sous-alimentation. Conserver les rapports hors de la carte. Noter les périodes sans mesure, les pertes et les reprises. Vérifier sur point indépendant les erreurs de position, le taux de FIX et le temps de reprise.
5. Pour chaque version, joindre la durée réellement observée, les écarts avec le témoin et les limites. Faire relire les traces anonymisées et les résultats par un second contributeur. Une perte inexpliquée, une base lente écartée, un mélange des références ou une croissance durable des ressources exigent une investigation avant publication.
