# Indicateur d'inclinaison

La surveillance est inactive par défaut. Utiliser un pilote local capable d'écrire les accélérations dans un tube nommé privé créé avant le démarrage du service. Définir RTKC_IMU_PIPELINE avec l'identifiant de la chaîne et RTKC_IMU_FIFO avec le chemin absolu de ce tube. La Station ouvre uniquement le côté lecture. RTKC_IMU_POSITION=antenna est réservé à un capteur solidaire de l'antenne. Par défaut, la mesure concerne le boîtier.

Chaque ligne contient les trois accélérations en milli-g, entiers décimaux de −32000 à 32000 séparés par un espace, terminés par LF. Exemple au repos, 0 0 1000. Fournir au moins une ligne par seconde, avec un débit nettement inférieur à 4096 octets par seconde. Le pilote reste responsable de la fréquence de mesure, de l'étalonnage et du relevé des pics rapides.

La réponse GET /api/vigie/rtcm expose imu. Les cinq premières mesures stables espacées établissent la verticale de référence. Une norme d'au moins 2 g compte comme choc, au plus une fois par seconde. L'inclinaison doit atteindre 5° pendant dix secondes, elle se résorbe sous 3°. Les mesures anciennes ou hors de la plage de repos ne valident pas une nouvelle inclinaison. Le compteur rejected signale les lignes refusées et les lots saturés.

L'indicateur gnss_warning reprend uniquement l'avertissement de position autonome existant si le capteur est sur l'antenne, que l'inclinaison est durable et que la dernière solution est récente. La position autonome de la station ne constitue pas un contrôle géodésique indépendant. Vérifier tout déplacement sur un point extérieur. Aucun changement de coordonnées ou de diffusion.

Jamais essayé avec un vrai capteur : seulement avec des mesures fabriquées.
