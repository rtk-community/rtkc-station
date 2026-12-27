# Point de contrôle RTK indépendant

Exécuter sur la machine du banc. Le rover doit recevoir les corrections diffusées et occuper un point dont les coordonnées d’antenne sont connues indépendamment, dans le même référentiel et à la même époque. Aucun accès du banc au récepteur ou au caster.

Depuis c_port, construire avec « make temoin-rtk ». Fournir en première ligne de l’entrée standard la latitude et la longitude en degrés signés puis la hauteur ellipsoïdale en mètres, séparées par des virgules. Les lignes suivantes sont les GGA à somme de contrôle du rover, à 1 Hz. Exemple fictif depuis les données d’essai du dépôt.

    cat station-chaines/banc/gga/point station-chaines/banc/gga/fix | build/temoin-rtk

La sortie JSON cumulée paraît chaque heure de mesure et en fin de fichier. Elle contient les effectifs FIX (qualité 4) et FLOAT (5), la proportion de FIX parmi les relevés acceptés et sur les secondes entre le premier et le dernier relevé inclus. Les trous intérieurs comptent seulement dans le second dénominateur. Le délai jusqu’au premier FIX débute à la première GGA recevable. Pour inclure le démarrage, le rover doit donc fournir aussi ses GGA sans solution. Un arrêt avant ou après les relevés reste invisible.

Les erreurs quadratiques moyennes et les maxima sont en mètres sur les FIX. La verticale exige altitude et séparation du géoïde en mètres. L’âge maximal des corrections ne porte que sur les âges renseignés. Une grandeur indisponible vaut null. Les phrases hors GGA ou trop longues sont ignorées. Les doubles, retours en arrière et phrases GGA mal formées sont écartés. Comme GGA ne porte aucune date, utiliser un enregistrement distinct après une longue interruption, en particulier dès 12 heures.

Après cinq rejets consécutifs, le banc affiche une erreur et sort avec le code 1, sans bilan final. Vérifier les heures et le format des GGA avant de recommencer. Une heure en avance peut provoquer le rejet de tous les relevés suivants et fausser un bilan horaire déjà affiché. Les GGA sans heure ni solution, fréquentes au démarrage du rover, sont écartées sans compter dans ces cinq rejets. Tout relevé accepté remet le compteur de rejets consécutifs à zéro.

Les essais « make essai-temoin-rtk » et « make fuzz-temoin-rtk » s’exécutent sur le banc. Aucun enregistrement de terrain dans le dépôt.
