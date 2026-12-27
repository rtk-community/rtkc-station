<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Rapport technique de la Station

Dans **Système → Machine**, choisissez **Voir le rapport…**. Le rapport s’ouvre même sans
récepteur. Il est rédigé en français. **Télécharger** enregistre le texte affiché, sans nouvelle
lecture. Le fichier texte occupe au plus 64 Kio.

Le rapport reste local. Relisez-le avant de le partager. Deux rapports d’une même machine
peuvent se reconnaître. La Station omet les noms, les numéros de série, les adresses, la
position, les courriels, les mots de passe, les jetons et les clés. Elle compte les erreurs sans
en recopier les messages.

**Signaler un problème** prépare un lien. Seul le bouton **Ouvrir GitHub** ouvre le formulaire
public de la Station. Les champs préremplis se limitent à la version, une catégorie de machine
et les signes à vérifier. Sur un Raspberry Pi reconnu, la page choisit 32 ou 64 bits selon
l’architecture du programme. Elle ne transmet jamais le modèle exact. Sur une carte ARM
non reconnue, choisissez vous-même la catégorie. Sur PC, vérifiez la catégorie proposée,
notamment si la Station tourne dans un conteneur.
Le rapport n’est jamais joint. Vous décidez de publier ou non. Pour une faille de sécurité,
suivez les [consignes de signalement privé](../../SECURITY.md).

## Lire le bilan

La Station reprend les dernières mesures disponibles en mémoire et les compteurs depuis son
lancement. Un capteur absent ou un premier relevé encore attendu donne une valeur inconnue.
Les signes **NON MESURÉ** et **PAS ASSEZ DE DONNÉES** signalent les limites du bilan.
Pour le disque, **RIEN VU** indique que la dernière occupation mesurée est inférieure à 80 %.
Pour l’horloge, cette mention indique que la dernière mesure confirme la synchronisation.
La Station ne relit aucun historique pour ce rapport. Elle ne déduit donc pas de tendance
sur plusieurs jours et ne vérifie ni les sauvegardes ni l’état matériel du disque.

| Signe | À surveiller | Grave |
| --- | --- | --- |
| Machine | Température dès 70 °C ou mémoire utilisée dès 80 % | Dès 80 °C, dès 92 %, processeur bridé, sous-tension ou limite thermique atteinte |
| Disque | Espace utilisé dès 80 % | Dès 90 % |
| Horloge | Dernière mesure non synchronisée | — |
| Reconnexions | Au moins dix connexions sur une même entrée depuis le lancement, si la Station tourne depuis 24 h au plus | — |

Dans la rubrique **Machine**, le bridage, la sous-tension et la limite thermique correspondent
au dernier relevé. Un incident passé et résolu ne déclenche pas d’alerte dans ce bilan.

Au-delà de 24 h, la Station affiche toujours le compteur de connexions. Les dates ne sont pas
connues, le nombre de connexions sur les dernières 24 h reste donc indéterminé.

## Contrôles

La lecture utilise la route GET /api/system/technical-report et les droits de gestion de la
Station. La réponse ne doit pas être mise en cache. Si une génération est déjà en cours,
la suivante reçoit le code 409.

Depuis la racine du dépôt, « make -C c_port rapport-technique-check » contrôle les trois
empreintes du manifeste commun au Hub et exécute son banc. « make -C c_port
test-rapport-technique » ajoute les essais de la Station en mémoire, avec et sans récepteur,
valeurs fictives, contrôle des droits et demandes simultanées. Des relevés simulés couvrent
le disque, l’horloge, l’alimentation et la température. Le banc de la page Système vérifie la
lecture, le téléchargement, la catégorie de machine et le bouton sans ouvrir GitHub.
