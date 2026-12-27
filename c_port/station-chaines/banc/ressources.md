# Comparaison avant livraison

Sur chaque carte Linux, placer les deux exécutables de production et lancer depuis c_port avec les mêmes options de compilation. Prévoir un noyau qui autorise les espaces de noms utilisateur et réseau. L'échec de l'isolation interrompt le banc.

```sh
make banc-ressources AVANT=/chemin/stable APRES=/chemin/candidat DUREE=300
make banc-ressources AVANT=/chemin/stable APRES=/chemin/candidat DUREE=300 ARCHIVE=1
```

Le banc crée deux stations temporaires, chacune avec une entrée TCP et un client NTRIP local. Une trame GPS MSM7 synthétique par seconde, même contenu et ordre de passage alterné. Chaque bloc reçu doit être identique à la trame envoyée. La durée va de 5 à 86 400 secondes. Refaire plusieurs fois en inversant les exécutables et en gardant la même affinité processeur.

Le CSV sur la sortie standard donne pour A puis B le nombre d'époques, le temps processeur cumulé des fils en microsecondes, le pic RSS en Kio, les octets de sortie comptabilisés par Linux (ru_oublock × 512) et le 99e centile du délai du banc en microsecondes. Les ressources couvrent aussi le lancement et l'arrêt. Le délai mesure le trajet entre le premier envoi de l'époque et sa réception complète. Une carte à cache ou un /tmp en mémoire peuvent masquer les écritures physiques. Vérifier le montage de /tmp et le support avant de comparer.

Fixer des limites à partir des dispersions observées sur la carte de référence. Exemple de syntaxe pour la compilation du banc avec un plafond de 1024 Kio supplémentaires et 50000 µs de délai absolu.

```sh
make banc-ressources AVANT=/chemin/stable APRES=/chemin/candidat EXTRA_CFLAGS="-DMAX_RSS_KIB=1024 -DMAX_P99_US=50000"
```

MAX_CPU_US et MAX_WRITE_BYTES limitent aussi les hausses absolues par rapport à A. Le programme retourne 1 sur essai invalide et 2 en cas de dépassement. Aucun seuil matériel imposé par défaut. Les répertoires créés par le banc sont effacés à la fin.


Avant de comparer les binaires, lancer `make essai-archive-rtcm essai-reprise-rinex`. Le second contrôle sollicite la minuterie réelle de la Station sous pression continue. Il vérifie le déclenchement de la reprise après un seul report et le rétablissement de la période. Il ne valide pas la production d’un fichier RINEX sur une carte physique.
