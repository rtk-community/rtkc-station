# Écritures des archives RTCM

Dans la réponse de GET /api/vigie/rtcm, le tableau archives apparaît lorsqu'au moins une sortie fichier est active. Chaque entrée précise pipeline et index de sortie, à partir de zéro.

- written_bytes compte les octets acceptés par write, y compris les écritures partielles. Les trames complètes restent comptées séparément dans l'état des sorties.
- write_calls inclut les nouvelles tentatives. missing_frames et pending_frames distinguent les lacunes de ce qui attend encore.
- bytes_per_second donne la moyenne entière depuis la première tentative de cette session.
- available_bytes vient du descripteur du fichier réellement ouvert. Le travailleur interroge le volume au plus une fois par minute. La valeur devient inconnue après deux minutes sans mesure ou en cas d'erreur.
- estimated_seconds divise la place disponible par le débit moyen de cette sortie après au moins une minute de mesure. Cette estimation suppose un débit stable et ignore les purges et les autres producteurs. keep_days reste la consigne de conservation.

Des trames déjà en file pour la même seconde peuvent être écrites ensemble par blocs de 8 Kio. Aucun délai ajouté. Le nombre d'appels système et le volume physique écrit par une carte flash sont deux mesures distinctes.

Si une écriture groupée échoue, les trames dont aucun octet n’a été écrit repassent en tête de file. Le premier nouvel essai porte sur une seule trame. Une trame partiellement écrite est comptée comme manquante.
