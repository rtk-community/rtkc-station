# Superviseur indépendant

Les fichiers veille.c et veille.h sont le module C23 à compiler dans le micrologiciel de la carte. Aucune dépendance à Linux ou à la Station. Les pilotes de la carte fournissent l'horloge monotone, le niveau de tension étalonné et les octets d'une copie passive d'une sortie RTCM brute déjà disponible. Un seul contexte d'exécution par instance. Utiliser une file de réception du pilote si les octets arrivent en interruption.

1. Initialiser un rtkc_guard avec rtkc_guard_init. Fournir en millivolts les seuils bas et de retour déduits des caractéristiques du circuit mesuré. Le délai de surveillance en millisecondes doit couvrir la plus longue cadence prévue avec sa marge. Zéro désactive l'alarme de silence. L'initialisation renvoie false en cas de paramètres invalides.
2. Appeler rtkc_guard_rx pour chaque octet reçu, dans l'ordre. Seules les trames de type MSM à CRC valide et bit de suite nul témoignent de la présence du flux. Le décodeur conserve sept octets utiles. Une pause interoctet d'une seconde abandonne la trame partielle.
3. Appeler rtkc_guard_adc au moins dix fois par seconde avec la tension du circuit surveillé. Une baisse doit durer 500 ms et le rétablissement cinq secondes. Un trou de plus de 250 ms invalide la confirmation en cours.
4. Appeler rtkc_guard_tick au moins dix fois par seconde. Relier les bits RTKC_WAITING, RTKC_GAP, RTKC_POWER et RTKC_SENSOR à des indicateurs de la carte. Les compteurs epochs et bad_crc saturent. L'horloge 32 bits peut reboucler.

Le superviseur doit rester alimenté pour signaler la disparition de l'alimentation surveillée. L'absence de mesure, l'absence de flux et la sous-tension sont des états distincts. Aucune décision sur la fraîcheur GNSS, la qualité de position ou la réception du flux chez un rover distant. Aucun envoi vers le récepteur, aucun relais de coupure et aucun redémarrage automatique.

Depuis c_port, lancer make essai-superviseur et make CC=clang-18 fuzz-superviseur. Pour contrôler le module sans pilote de carte, compiler veille.c avec clang-18 --target=arm-none-eabi -mcpu=cortex-m0 -mthumb -ffreestanding -Os -std=c23 -c. L’objet obtenu ne constitue pas une image de démarrage.

Jamais essayé sur une vraie carte : le module n’a été joué que sur un ordinateur.
