# Extraits RTCM sur interruption

Option désactivée par défaut. Pour une seule chaîne, définir par exemple `RTKC_CAPTURE=base=/mnt/archives/incidents` dans l’environnement du service. Le texte avant le signe égal doit être l’identifiant exact, suivi du chemin absolu d’un répertoire privé existant, directement sous la racine d'un volume monté distinct de celui du système. Un exemple de chemin est /mnt/archives/incidents avec le volume monté sur /mnt/archives. Le système de fichiers doit accepter les liens physiques. Préparer les droits de ce dossier pour le service. Un extrait RTCM peut contenir la position de la base.

Une valeur vide désactive la capture. L’ancienne paire `RTKC_CAPTURE_PIPELINE` et `RTKC_CAPTURE_DIR` est lue uniquement si `RTKC_CAPTURE` est absente. La périodicité et les plafonds restent inchangés.

Le dossier reste ouvert. Chaque publication vérifie aussi son identité. En cas de démontage, la capture est suspendue et une alerte est journalisée. Après remplacement du volume, redémarrer le service pour désigner le nouveau support. Cette protection concerne exclusivement les extraits. Les autres sorties conservent leurs chemins configurés.

Le tampon en mémoire retient 128 trames complètes après le routage commun. Une bascule de récepteur ou la reprise après une pause déclenche un extrait. Pour le second cas, la pause doit atteindre cinq fois le plus grand des huit derniers intervalles significatifs (au moins 100 ms), avec un minimum de dix secondes. Le critère déclenche uniquement un enregistrement. Il ne signale aucune panne du récepteur. Les dix secondes suivantes, au plus 64 trames, complètent l'extrait. Un seul extrait à la fois, sans écriture au fil de l'eau. Compter environ 132 Kio au repos et 326 Kio de données au maximum pendant un incident.

Les huit noms incident-01.rtcm3 à incident-08.rtcm3 sont réservés. Aucun fichier existant n'est remplacé. Archiver ailleurs les extraits à conserver pour libérer des emplacements. Une coupure avant la publication peut laisser un fichier temporaire incomplet. Une interruption définitive sans reprise ni bascule ne produit aucun extrait.

Jamais essayé sur du vrai matériel : seulement avec des dossiers en mémoire et des trames fabriquées.
