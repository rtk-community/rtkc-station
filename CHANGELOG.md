<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Journal des modifications

## À venir

- L’Accueil attend la clôture du fichier de 24 h et tient compte des sorties configurées. La confirmation OSNMA reste visible et un nouveau changement efface le succès précédent.

- Une restauration, une remise à zéro ou une relance après appairage attend la fin du réglage. La Station reconnaît les deux écritures du mode temporaire Unicore et signale les modes inconnus sans envoyer de profil.

- Les essais d’installation vérifient également les contrôles du premier démarrage de l’image.

- Sans session en local, effacer l’identifiant Telegram ou le compte SMTP retire uniquement le réglage choisi.

- Une connexion depuis le sous-réseau d’un tunnel nécessite une identification même si elle vise l’adresse locale de la Station.

- Les bancs comparent l’aide, l’ouverture de maintenance, les relais HTTPS et les champs de la Vigie. Le simulateur libère le port avant la détection.

- L’accès local reconnaît aussi le chemin relatif station.toml. Les contrôles de détection et de la page Données suivent les informations disponibles sur chaque écran.

- Une entrée NTRIP de secours laisse la place au quatrième récepteur dans les réglages et à l’ajout.

- Après restauration, l’Accueil propose aussi un récepteur de remplacement qui n’envoie que des phrases NMEA et cesse de viser l’ancien port absent.

- Écoute automatique au débit du port. La Station balaie les vitesses seulement si le port est muet et libre. L’installation neuve repère aussi RTKBase activé au démarrage.

- Récepteur : avant un enregistrement différé, la Station vérifie le modèle, l’identité et les réglages u-blox. Un réglage permanent confirmé dans Entretien retire la proposition de l’Accueil.

- L’Accueil suit la journée RINEX en cours et distingue une position manquante ou approximative, un envoi coupé et un récepteur à régler. Le service reprend la lecture après le réglage, même si la page est fermée, et garde la trace des réglages qui restent à enregistrer.

- La mise à jour ouvre par défaut les modifications sur le réseau local. Docker ou un relais silencieux peut faire passer des visiteurs distants pour des utilisateurs locaux. Fermez cet accès avant la mise à jour. Avant de le rouvrir, activez « Demander un mot de passe aussi sur le réseau local », même si vous avez déjà choisi un mot de passe. Activez aussi la protection de la lecture pour réserver les pages aux personnes connectées.

- Sur l’Accueil, régler après un clic un récepteur sans mesures, vérifier ses observations avant l’enregistrement et nommer le récepteur arrêté quand les autres diffusent.

- Dans Réglages, coller un rapport de calcul, confirmer l’identifiant de station, essayer un caster sur demande et saisir la clé publique des mises à jour. L’ancien assistant est retiré et son adresse mène à l’Accueil.

- Sur une Station sans chaîne et en détection automatique, écoute en lecture seule du premier récepteur, choix si plusieurs conviennent et enregistrement local en RINEX 3.04. L’Accueil propose les jours UTC terminés qui ont au moins 95 % des époques attendues.

- La Station ouvre l’Accueil complet dès le premier démarrage, même sans récepteur. L’accès direct sur le réseau local est libre par défaut et la protection par mot de passe se règle dans Système. La lecture protégée et l’accès à distance restent contrôlés.

- Vigie ouvre les détails visés par les raccourcis et affiche tous les sous-onglets sur téléphone.

- Vigie. Le même affichage s’étend aux pages de détail, à la connexion et à la mise en route. La page Machine rassemble les réglages et le diagnostic matériel.

- Vigie garde les volets ouverts après une coupure et distingue les messages des alertes. Les confirmations de position indiquent les directions en toutes lettres.

- Vigie. Les pages Accueil, Récepteur, Appairage et Mises à jour regroupent les détails dans des volets. La version installée et les composants sont accessibles avec les mises à jour.

- La lecture des rapports refuse les angles ambigus et demande les hauteurs incertaines. Une copie de mise à jour interrompue peut aussi reprendre depuis le hub.

- Rapports de position, avertissements et mises à jour. La Station reconnaît les directions écrites en toutes lettres, évite les alertes en double, reprend une installation interrompue et prévient dès le démarrage si deux récepteurs utilisent le même port.

- Mises à jour. La Station peut chercher chaque jour les versions publiées et vérifier leur manifeste signé. L’installation depuis GitHub demande une confirmation.
- Accueil. La Station signale les quarantaines, les écarts de position et les messages du hub. Elle vérifie les mesures et empêche de répéter une correction déjà envoyée.
- Sauvegardes. Système › Sauvegardes a deux nouveaux boutons. « Télécharger mes réglages » donne un seul fichier avec toute la base, mots de passe compris (en clair, la page le dit) ou sans ; le fichier sans mots de passe contient encore la position et l'adresse de courriel des alertes, et la page le dit aussi. « Choisir mon fichier » restaure ce fichier ou un `settings.conf` de RTKBase : la Station le reconnaît, montre ce qu'elle reprend, ce qu'il reste à compléter et ce qu'elle ne reprend pas, et n'écrit rien avant « Restaurer et envoyer » ou « Restaurer sans envoyer ». Une Station neuve le propose dès le premier écran (« J'ai déjà un fichier de réglages »). Un mot de passe du boîtier n'est repris que pour le même destinataire ; un champ laissé vide arrête cet envoi seulement ; une coupure de courant laisse les anciens réglages ou les nouveaux, jamais un mélange. Le mot de passe de la page et la clé des mises à jour du boîtier restent. « Réglages en fichier » quitte Réglages › Avancé, et les routes `/api/vigie/settings/export` et `/import` sont retirées ; les fichiers qu'elles ont faits sont toujours acceptés. Essayé sur PC avec de faux casters et un faux récepteur, pas sur un vrai boîtier.
- Mots de passe. Une Station neuve a le mot de passe `admin` : plus de code à chercher dans le journal pour ouvrir l'assistant de mise en route, qui commence par « Commencer à neuf ». `admin` n'est accepté que depuis le réseau local (une demande venue d'ailleurs, ou d'un relais qui s'annonce, est refusée), et l'assistant contrôle maintenant l'adresse, le nom et la page d'origine de chaque demande comme la Station en service ; il s'ouvre donc par l'adresse IP ou un nom en `.local`, et non par un nom comme `station.lan`. Tant que `admin` est en service, l'Accueil et Système › Machine le rappellent, sans rien bloquer. Le mot de passe se change dans la nouvelle carte « Mots de passe » de Système › Machine (avant : Réglages › Station ; l'ancien lien y mène). Une Station déjà installée garde son mot de passe. `--reset-password` marche aussi avant la fin de l'assistant. Un `station.toml` présent mais illisible arrête la Station avec un message, au lieu d'ouvrir l'assistant. Changez le mot de passe avant de rendre la page accessible par Internet : la Station ne voit pas un relais qui ne s'annonce pas
- Image système. Une recette construit une image Debian 13 à copier sur une carte microSD, avec la Station déjà installée, pour Raspberry Pi 3B à 5 et Orange Pi Zero 3 : réseau par câble, compte Linux d'origine `basegnss` (mot de passe `basegnss!`, public, à changer avec `passwd`), SSH depuis le réseau local seulement, page ouverte avec le mot de passe `admin`, correctifs de Debian automatiques sans redémarrage ([guide](docs/images.md)). Rien n'est publié. Démarrage essayé dans un émulateur seulement, sur aucune vraie carte
- Fichiers RINEX. La position de l'en-tête désigne maintenant le repère au sol : elle est plus basse qu'avant de la hauteur d'antenne réglée, et une série de fichiers montrera ce changement à la date de la mise à jour. Sans hauteur d'antenne, rien ne change. Le nom d'un fichier donne aussi son pas dans la bonne unité
- Liaison au hub. Une déclaration de position refusée affiche le motif du hub et peut être refaite ; « Relancer » marche après un refus, les délais ne dépendent plus d'un changement d'heure, et remplacer une liaison demande une confirmation. Après un retour à une ancienne version, une déclaration refusée peut bloquer la correction de position suivante
- Diffusion. Le choix entre récepteur principal et récepteur de secours ne change plus quand l'heure du boîtier recule. L'alerte d'une sortie coupée reste ouverte pendant la nouvelle tentative et se ferme au vrai retour. Le caster local réessaie toutes les cinq secondes si son port est occupé, et un refus de mot de passe est reconnu sans confondre un nom de base avec un code d'erreur
- Réglages. Un port série déjà pris par un récepteur actif est refusé au moment où on le choisit, le dernier récepteur actif ne peut plus être retiré, et un nombre coupé par une espace est refusé. Changer d'antenne efface les anciens décalages. Une liste ouverte n'est plus refermée par la mise à jour de la page
- Entretien et diagnostic. Le suivi d'une mesure de position reprend après une erreur ; l'envoi d'un fichier au récepteur dit ce qui a été transmis avant une coupure ; l'essai d'une alerte attend son vrai résultat ; le diagnostic n'annonce plus un accès Internet quand toutes les sorties sont coupées
- Pare-feu. Une mise à jour de la Station au terminal garde le pare-feu déjà en service : l'outil et les règles sont renouvelés sans question. Avant, répondre « Entrée » ou ne pas répondre en deux minutes retirait un pare-feu pourtant déjà gardé. La question reste à la première pose

## 1.0.0-rc.2 — 25 décembre 2026

Deuxième version candidate, pour essais. L'essentiel, les limites et la mise à jour depuis la
1.0.0-rc.1 sont dans les [notes de version](docs/notes-de-version/1.0.0-rc.2.md).

- Réglages. « Enregistrer la position » n'envoie plus rien au premier clic : la page relit la position en service, n'envoie rien si rien n'a changé, et sinon demande une confirmation avec l'ancienne position, la nouvelle et l'écart en mètres, à l'horizontale et en hauteur, pour chacun des quatre récepteurs ; une première position est annoncée comme telle. Le nom, le titre et les alertes de la Station ne partent plus quand on quitte un champ : il faut toucher « Enregistrer », et le redémarrage est annoncé avant. Les deux cartes d'alertes (« Alertes envoyées » et « Autres canaux d'alerte ») s'enregistrent ensemble, et la page le dit. Un nom ou un titre changé depuis un autre écran n'est plus écrasé. La réponse s'affiche dans la carte du bouton, à l'écran, sur téléphone aussi. Après un refus, la saisie reste et peut être renvoyée telle quelle. Vider le titre rend le texte par défaut ; avant, l'ancien titre restait
- Page web. La Station lit au plus 257 Kio par demande et 32 Kio d'en-têtes. Seuls l'envoi d'une mise à jour, une fois connecté, et l'envoi d'un firmware, avec la maintenance ouverte, acceptent un gros fichier. Sans ce droit, l'envoi est refusé (réponse 413) sans être gardé en mémoire, et la page dit pourquoi. Un client qui demande l'accord avant d'envoyer (« Expect: 100-continue ») reçoit ce refus tout de suite. Ce qui arrive en plus, pendant une réponse ou dans un envoi mal formé, est gardé jusqu'à 128 Kio ; au-delà, la connexion est fermée
- Page web. Au plus 128 connexions à la fois, dont 32 par adresse (en IPv6, aussi 96 par réseau /64). Une connexion qui n'envoie plus rien est fermée après 75 secondes. Quand le système n'a plus de descripteur libre, la Station attend une demi-seconde avant de réessayer, sans charger le processeur ni remplir le journal
- Enregistrements. Un téléchargement interrompu rend sa place tout de suite : quatre interruptions ne bloquent plus les téléchargements suivants. Le contrôle d'un fichier RINEX ne retarde plus la page ni les corrections : un seul contrôle à la fois, cinq en attente au plus
- Système. Une seule recherche des mises à jour du système tourne à la fois ; les demandes qui arrivent pendant ce temps reçoivent son résultat
- Secours entre récepteurs. Pendant un secours, la Station ne mélange plus les mesures de deux antennes. Le complément de constellations s'arrête tant que la chaîne diffuse une base voisine, un récepteur d'une autre antenne ou une seconde entrée directe (son antenne n'est pas déclarée), et reprend au retour du récepteur principal ; avant, les constellations qui manquaient au secours partaient avec sa position, alors qu'elles venaient de l'antenne d'origine. La première trame d'un secours part aussi avec l'identifiant et la position du secours, même au démarrage ou après un silence. Dans les réglages, un récepteur branché sur la Station passe toujours avant une base voisine ou un autre flux NTRIP, sauf s'il est déclaré sur la même antenne ; une base voisine que l'on enregistre reste une base voisine ; une configuration existante dans l'autre sens est corrigée en cliquant « Enregistrer » dans « Secours et complément » du récepteur. « Contrôle croisé » ne déclare plus tous les récepteurs sur la même antenne en un clic : on coche ceux qui la partagent, et la page demande un accord avant de remplacer un groupe existant ([guide](docs/guides/fonction-controle-croise.md)). Suspendre un récepteur dont dépend une autre chaîne (secours, complément, montage expérimental, contrôle de position) le dit et demande confirmation. Essayé sur PC avec des récepteurs simulés, pas sur du vrai matériel.
- Liaisons. Une sortie série (radio) bloquée ou trop lente ne livre plus de vieilles corrections. Une trame qui a attendu dans la Station plus que l'âge maximal, celui des sorties réseau (10 s d'origine), est écartée et comptée ; une trame commencée est toujours finie, jamais coupée en deux, et le port reste ouvert. Le retard et le nombre de trames écartées sont affichés dans État › Liaisons et dans `/api/status` (`freshness`), et le diagnostic assisté signale une sortie série en retard. Avant, elles partaient toutes à la reprise, parfois vieilles de plusieurs minutes, sans que rien ne le dise. Un épisode de retard fait une seule ligne au journal ; il finit quand le port accepte des données et que rien n'a été perdu depuis 10 s. Les trames perdues parce que la file était pleine ou parce que le port a été débranché sont comptées aussitôt (`lagged_frames`). Ce que le port, l'adaptateur ou la radio a déjà pris ne peut pas être retiré et s'ajoute à l'âge maximal : sur un port durablement trop lent, les corrections reçues peuvent donc dépasser un peu cette limite, d'autant plus que la vitesse est basse. Si le retard dure, il faut augmenter la vitesse du port ou envoyer moins de messages. Essayé sur PC avec des pseudo-terminaux (`make essai-serie-age`, joué par la CI), pas encore avec un vrai port série ni une vraie radio.
- Enregistrements RINEX. Dans un fichier journalier, l’époque GLONASS de minuit UTC est rangée au bon jour, et non 24 heures trop tôt ; la navigation GLONASS reçue autour de minuit aussi, même vieille de plusieurs heures. Un flux GLONASS seul garde le bon jour. Une perte de verrouillage est marquée sur la phase (indicateur LLI) ; après une absence du signal plus longue que la durée annoncée par le récepteur, elle est marquée comme possible. La phase GLONASS des messages MSM4 est écrite dès le début du fichier quand la Station connaît déjà le canal du satellite, ou l’apprend plus loin dans la même période. Le contrôle d’un fichier signale une valeur incomplète, un fichier coupé et une période annoncée par le nom mais pas couverte. Les fichiers déjà enregistrés ne sont pas corrigés. Avec un flux GLONASS seul, un changement de numéro de station au passage de minuit ne range plus d'époques au mauvais jour, et le contrôle d'un fichier « -2 » ne le dit plus incomplet.
- Récepteur. Une seule garde protège l'écriture du firmware d'un récepteur depuis la page. Pendant l'écriture, la page refuse les réglages, l'import, la remise à zéro, les conseils et les corrections, sans rien changer, et demande d'attendre. La rotation de la clé du hub, la mise à jour de la Station et les ordres du hub attendent la fin de l'écriture. Une relance déjà demandée et l'arrêt du service l'attendent aussi. Le firmware ordonné par le hub, écrit au démarrage, finit lui aussi avant l'arrêt. À l'inverse, l'écriture est refusée, sans rien envoyer au récepteur, quand un changement enregistré attend le redémarrage de la Station ou quand elle s'arrête. En conteneur, les fichiers fournis laissent 30 min à l'arrêt (Docker coupe au bout de 10 s sinon) : recréer un conteneur existant pour en profiter. Essayé avec un récepteur simulé seulement
- Enregistrements. L'arrêt et la relance de la Station n'attendent plus la fin des envois RINEX par rclone. L'envoi en cours est coupé, aucun autre ne part, et les heures concernées sont renvoyées au démarrage suivant
- Arrêt. La page se ferme avant le reste du programme : une demande reçue pendant l'arrêt ne lit plus des données déjà libérées
- Liaisons. Chaque sortie NTRIP dit si la position de la base (message 1005 ou 1006) est envoyée. Quand elle ne l'est pas, la page donne la raison (position non réglée, message retiré par le choix des messages de la sortie ou par le filtre du récepteur, récepteur muet ou sans observations, caster non joint…) et ce qu'il faut faire, avec un lien vers le réglage quand il existe dans la page. L'heure et l'âge de la dernière position écrite sont affichés. Une position envoyée rarement n'est dite manquante que si son rythme, réglé (`inject_every_s`) ou observé, est nettement dépassé (trois fois, et jamais avant deux minutes ; quinze minutes tant qu'une seule position est venue). Sans ce message, un rover ne peut pas fixer. Le même verdict est dans `/api/vigie/rtcm` (`base_position`) ; `/api/status` le porte sur une sortie seulement quand un réglage retire le message. Aucun flux envoyé n'est modifié. Essayé sur PC avec des récepteurs simulés et de faux casters (`make essai-position-base`, joué par la CI), pas encore sur un vrai récepteur.
- Paquets. Chaque paquet contient, dans son dossier `licences/`, le texte de licence des bibliothèques liées dans le programme : musl (avec la mention à part de sa copie de mémoire sur ARM 32 bits), libevent, OpenSSL, zlib et la bibliothèque d'exécution de GCC. Il contient aussi celui de Decipede, d'après lequel la mise à jour du firmware Unicore est réécrite ; sa mention est ajoutée en tête du fichier C. Avant, il ne contenait que la licence de la Station ; c'est le cas des paquets 1.0.0-rc.1. La construction s'arrête si une version liée n'est plus celle du texte gardé dans le dépôt, et le flux de publication refuse un paquet où un texte manque ou diffère ([composants](THIRD_PARTY.md), [marche à suivre](docs/publication.md#4-publier-pas-à-pas)). Essayé sur PC avec de faux outils de construction, pas encore sur un paquet construit par le flux.
- Enregistrements. Un disque plein n'arrête plus l'enregistrement pour de bon. La place est faite avant d'ouvrir le fichier du nouveau jour (RINEX et RTCM), et non après, même pendant un envoi vers un dépôt qui ne répond pas : seuls les jours en cours de publication ou d'envoi attendent la fin. Si le fichier RINEX n'a pas pu être ouvert, la Station réessaie toutes les minutes et reprend dans l'heure en cours ; un essai raté ne laisse plus de morceau d'époque dans le fichier. Essayé sur PC avec des dossiers jetables et un faux dépôt, pas sur un Raspberry Pi.
- Enregistrements. Avec un dépôt réglé, un jour plus vieux que la durée de garde dont un fichier n'a jamais été envoyé est gardé tant que la place le permet, et la Station le dit au journal. Quand le disque est rempli à 97 %, les plus anciens de ces jours sont effacés un par un, juste ce qu'il faut, et le journal nomme le jour et les fichiers perdus ; un jour impossible à effacer n'y est dit qu'une fois. Avant, ils étaient effacés à la date limite sans rien dire. Un fichier jamais publié, publié sous un ancien nom de station ou avec un autre découpage compte aussi comme jamais envoyé. « Faire de la place » suit la même règle : un tampon jamais publié garde son jour et est nommé, mais un fichier `heure-inconnue-….rtcm3`, qui ne part jamais au dépôt, ne le retient plus. La confirmation d'une durée raccourcie le dit quand un dépôt est réglé.
- Enregistrements. Le journal des envois (`push.jsonl`) arrivé à 8 Mio est mis de côté sous le nom `push.jsonl.1` et un nouveau commence. Avant, un journal plein faisait passer pour échoué un envoi réussi, renvoyé ensuite sans fin. La page et « Faire de la place » lisent les deux journaux.
- Enregistrements. Quand le dépôt ne répond pas, un fichier déjà écrit est renvoyé tel quel, sans être recalculé ni réécrit à chaque essai, et les essais des fichiers horaires s'espacent d'une minute jusqu'à trente. Un envoi réussi ou « Réessayer » remet l'essai chaque minute.
- Enregistrements. Le jour en cours (UTC) et le fichier RTCM de l'heure en cours ne peuvent plus être supprimés : la Station refuse (`409`, `recording_in_progress`) et la page désactive le bouton et le choix de ce jour. Avant, l'enregistrement continuait dans un fichier effacé, et l'heure était perdue.
- Remplacement de RTKBase. Relancer `install.sh --replace-rtkbase` quand RTKBase est déjà remplacé est maintenant refusé, sans rien changer. Avant, comme le guide disait de mettre à jour « avec les mêmes options », la relance écrivait une configuration sans caster, vidait la liste des services RTKBase (plus de retour possible) et annonçait un succès. La mise à jour se fait avec `sudo bash install.sh`, sans cette option ; le guide est corrigé, ainsi que l'emplacement de cette liste (`/var/lib/rtkc-station-rtkbase/services.before`). Même refus si aucun service RTKBase n'est en service, ou si aucun caster de RTKBase n'est activé alors que la Station en a. La liste est écrite en entier avant le premier arrêt : après une coupure en route, `--rollback` relance tout. Si le script échoue ou est interrompu avant la fin du contrôle, il revient seul à RTKBase, et ce retour va à son terme même si l'on refait Ctrl-C ou si la session se coupe. Si un service de RTKBase ne se relance pas, le script le nomme et dit quoi faire. Après un retour, une nouvelle reprise reste possible. `--listen`, ignoré jusqu'ici avec `--replace-rtkbase`, est écrit dans la configuration reprise, et le contrôle interroge cette adresse ; une adresse ou un port impossible (`0.0.0.0:99999`) est refusé avant tout changement. Essayé sur PC avec `install.sh` en entier sous une fausse racine et un faux systemd, pas sur un Raspberry Pi ni avec un vrai RTKBase ([détails](docs/station/INSTALLATION.md#2-remplacer-rtkbase)).
- Mot de passe oublié. `sudo rtkc-station --reset-password`, la commande donnée par le guide et par la page, était toujours refusée sur une Station installée (« dossier de secret d'un autre propriétaire »). Elle remplace maintenant le mot de passe sous le compte du service, propriétaire du dossier des secrets : le fichier reste à ce compte, en lecture et écriture pour lui seul, et aucun lien n'est suivi. Ce compte est celui du dossier `secrets/`, ou celui du dossier de la configuration si `secrets/` n'existe pas. Un `password_file` rangé dans un dossier d'un autre compte, root compris, est refusé. Un dossier `secrets/` qui n'est pas au même compte que le dossier de la configuration est refusé aussi, sauf si ce dernier est à root : avant, avec `secrets/` à root, la commande annonçait un succès et le service ne pouvait pas lire le nouveau mot de passe. Deux échecs secondaires donnent maintenant un avertissement : le journal des états qui ne peut pas être écrit (avant, rien n'était dit) et `sessions.json` qui ne peut pas être effacé (avant, la commande s'arrêtait après avoir changé le mot de passe, sans afficher celui qu'elle avait tiré).
- Sauvegarde chiffrée. La purge n'efface plus que les archives de cette Station : leur nom porte un identifiant propre à l'installation et une date exacte, et une archive plus ancienne, sans identifiant, n'est effacée que si le journal de cette Station la nomme. Avant, deux Stations aux noms proches qui partageaient un dossier ou un dépôt effaçaient les archives l'une de l'autre. L'archive contient maintenant tous les fichiers nommés dans `station.toml`, même hors de `secrets/`, et reste entière quand `dir` est le dossier de la configuration ou de l'état. Un fichier illisible n'arrête plus la sauvegarde : il est écarté, et le résultat dit « archive incomplète » et ce qui manque, y compris un dossier impossible à lire, un dossier caché ou trop profond dans `secrets/` ; une purge impossible est dite aussi. Dépôt en panne : la même archive est renvoyée à chaque essai, et les copies locales des jours précédents restent. Un échec ne laisse plus de fichier inachevé, et ce qu'un arrêt brutal a laissé est effacé à la sauvegarde suivante ([guide](docs/guides/sauvegarde-station.md)).
- Réseau. Un serveur de noms qui ne répond pas ne fige plus la Station. Avant, la recherche de l'adresse d'un caster, du hub, d'un canal d'alerte ou d'un récepteur désigné par son nom arrêtait tout pendant 10 à 20 secondes à chaque essai : clients locaux sans données, autres casters et page web bloqués. La recherche se fait maintenant à part, avec un délai (10 secondes, 20 pour le courriel). Ni le démarrage ni l'arrêt de la Station ne l'attendent plus, même quand l'arrêt tombe pendant l'essai des casters par le diagnostic (jusqu'à 13,8 secondes avant, avec trois casters) ou quand l'adresse d'écoute d'une sortie est donnée par un nom. Exception : une mise à jour de récepteur en attente, faite au démarrage, attend le nom du récepteur 10 secondes au plus. L'erreur d'un caster ou d'une entrée dit maintenant toujours que c'est le serveur de noms qui ne répond pas. Autre correction : quand un nom a plusieurs adresses et que la première ne répond pas (IPv6 en panne, par exemple), les suivantes sont essayées pour un caster, une entrée réseau, le hub (appairage compris), les alertes HTTP et l'assistant de réglage du récepteur ; le délai de 10 secondes (8 pour l'assistant) est partagé entre elles, avec 2 secondes au moins pour chacune, ou moins quand le délai total de la demande est plus court. Essayé sur PC avec un faux serveur de noms, un récepteur et des casters simulés, pas sur un Raspberry Pi.
- Alertes envoyées. Une alerte n'est plus perdue. Une deuxième panne qui survient pendant le silence entre deux envois (`quiet_s`) est envoyée à la fin de ce silence si elle dure encore ; une aggravation part tout de suite. Une alerte qu'un canal n'a pas pu prendre est renvoyée sur ce canal seul, avec une attente qui croît de 10 s à 5 min ; au retour du réseau, un seul message par alerte, le plus récent. Si le destinataire a été joint mais répond une erreur, ou ne répond pas à temps, il a peut-être reçu le message : la même alerte ne lui est renvoyée qu'après 1 min, 10 min, 1 h, 6 h, puis une fois par jour. Ce qui attend est gardé à travers un redémarrage (`secrets/alertes.etat`), et une panne annoncée qui a disparu pendant l'arrêt est dite résolue environ trois minutes après la reprise (30 min à 7 h pour les diagnostics des agents, plus longs à refaire), à qui l'avait apprise. Un redémarrage pendant un envoi ne renvoie rien aux canaux déjà servis. Un état gardé vieux de plus de trois jours, par exemple une ancienne sauvegarde remise en place, n'est pas repris. Avec « pannes seulement », la fin d'une panne annoncée arrive aussi. La réinitialisation du mot de passe est signalée même juste après une rafale d'échecs de connexion. Essayé en local, avec des destinataires simulés.
- Enregistrements. La page Disques et données montre une durée de conservation par récepteur et n'envoie que les champs changés : régler les journaux ou un récepteur ne modifie plus la durée d'un autre. Raccourcir une durée, ici ou dans les réglages du récepteur, annonce ce qui sera supprimé (à la reprise, pour un enregistrement suspendu) et attend la confirmation. Les réglages sont relus juste avant l'envoi : une page restée ouverte ne remet plus une ancienne durée. Si un envoi échoue en route, la page Disques et données dit ce qui est déjà enregistré. Changer la durée ou le format d'un enregistrement suspendu ne le remet plus en marche. Deux enregistrements de suite passent, même quand la relecture des fichiers est lente : avant, le second était refusé à tort (« Les réglages ont changé entre-temps »).
- Enregistrements. Un fichier déjà publié n'est plus jamais remplacé, et rien n'est publié tant que l'heure n'est pas sûre. Avant, un Raspberry Pi démarré avec une horloge en retard de plusieurs jours pouvait dater ses mesures d'une semaine trop tôt et écraser le bon fichier RINEX, aussi dans le dépôt distant. L'heure est sûre quand le système la dit synchronisée, ou quand les éphémérides du récepteur la confirment (Station sans Internet) ; d'ici là les mesures attendent sur le disque (512 Mio au plus par sortie, tous démarrages compris), puis sont rangées à leur vraie date. Au-delà de 5 minutes, la sortie passe en erreur et le dit. À savoir : une Station isolée, sans serveur de temps ni éphémérides du récepteur, ne publie plus de RINEX, même si son horloge est juste ([que faire](docs/station/INSTALLATION.md#fichiers-enregistrés)). Si une heure est déjà publiée, la suite va à côté, sous `…_01H-2_…`, et le journal le dit. Le RTCM brut suit la même règle : tant que l'heure n'est pas synchronisée, il ne s'ajoute pas à un fichier existant et va dans `HH-2.rtcm3`.
- Enregistrements. Quand le numéro de station change (réglage, passage à l'entrée de secours et retour), ou quand l'antenne déclarée change (type, numéro de série, hauteur), la période est coupée et chaque partie est publiée, avec l'antenne sous laquelle elle a été enregistrée, même si le changement arrive pendant l'attente de l'heure. Une antenne déclarée pour la première fois ne coupe rien : la partie en cours la prend en entier. Avant, un changement de numéro empêchait la publication de toute l'heure, et un changement d'antenne donnait la nouvelle antenne aux mesures de l'ancienne. Corriger la seule position ne coupe rien. Pendant un secours par une base voisine, le fichier porte l'antenne et la position de cette base, même si les deux ont le même numéro ; ce qu'elle ne déclare pas reste vide. Avant, il gardait celles de la chaîne principale. Une seconde entrée directe, dont l'antenne n'est pas déclarée, garde celles de la chaîne, comme dans les corrections diffusées.
- Enregistrements. Si le disque est plein quand les mesures en attente de l'heure doivent être rangées, elles restent en attente, même si le programme est relancé, et sont enregistrées dès que la place revient, sans époque coupée ni enregistrée deux fois. Après un redémarrage de la machine, elles sont gardées sous `heure-inconnue-….rtcm3`, sans fichier RINEX. Supprimer un jour pendant sa reprise ou son envoi ne donne plus d'erreur et ne le fait plus réapparaître.
- Installation. Sur une machine neuve, `install.sh` va jusqu'au bout et donne l'adresse à ouvrir et le code de l'assistant. Avant, il s'arrêtait souvent juste avant, avec un code d'erreur et sans explication, parce que l'assistant n'avait pas encore écrit son code ; la Station était pourtant installée et en marche. Le code annoncé est celui du démarrage en cours
- Installation en ligne. `install.sh --version <numéro>` télécharge la version demandée. Avant, le numéro était remplacé par celui du système (« 13 (trixie) » sur Debian), et toute installation en ligne échouait au téléchargement, sans rien changer sur la machine
- Mise à jour. Une Station installée neuve avec la 1.0.0-rc.1 se met à jour avec `bash mettre-a-jour.sh`, sans autre option. Avant, le script la prenait pour un ancien paquet et refusait (code 2), sans rien changer, en demandant `--vers-programme-unique`
- Mise à jour. L'autre script de mise à jour, `deploy/station/mettre-a-jour.sh` (absent des paquets publiés, qui portent celui de `c_port/station-paquet`), accepte lui aussi `--sans-reprise` et la transmet à `install.sh`. Sur une Station installée à côté d'une ancienne installation, sans l'option, il s'arrête avant sa première étape, sans rien créer, avec le même message que l'autre script. Avant, deux défauts : avec l'ancien service encore présent, il renvoyait vers `install.sh`, qui refuse dans ce cas, et aucune mise à jour n'était possible ; avec les anciens dossiers seuls, l'échec arrivait à l'étape 5, après la copie de sauvegarde. Le renvoi vers `install.sh` reste quand l'ancienne Station n'a jamais été reprise ([marche à suivre](docs/publication.md#5-vérifier-un-paquet-téléchargé)). Avec l'option, si l'ancienne Station est encore active ou activée, ou si un service de cette Station est un lien vers l'ancienne, ce script s'arrête aussi avant sa première étape, sans copie de sauvegarde ni retour arrière proposé ; le script des paquets, lui, laisse encore ce refus à `install.sh`, après la copie de sauvegarde. Essayé sur PC avec un faux `install.sh` et un faux systemd, pas sur un Raspberry Pi ni avec le vrai `install.sh` lancé en entier.
- Mise à jour. Le `mettre-a-jour.sh` du paquet accepte `--sans-reprise` et la transmet à `install.sh`. C'est pour une Station installée à côté d'une ancienne installation : anciens dossiers `/etc/millipede-station` ou `/var/lib/millipede-station`, ou ancien service `millipede-station.service`, encore présents, ancienne Station arrêtée et désactivée. Sans l'option, le script s'arrête avant sa première étape, sans rien créer, et nomme l'option. Avant, l'échec arrivait à l'étape 6, après la copie de sauvegarde, avec un message qui proposait un retour arrière inutile. L'option n'est jamais ajoutée d'office, et `install.sh` garde ses refus (ancienne Station encore active ou activée, service en lien vers l'ancienne). Elle ne change rien au pare-feu : `--sans-pare-feu` reste à donner comme d'habitude. Les paquets 1.0.0-rc.1 n'ont pas cette correction ([marche à suivre](docs/publication.md#5-vérifier-un-paquet-téléchargé), [limite de ces paquets](docs/publication.md#7-limites-connues)). Essayé sur PC avec un faux `install.sh` et un faux systemd, pas sur un Raspberry Pi ni avec le vrai `install.sh` lancé en entier.
- Position. La courbe de l'écart en millimètres ne montre plus que les mesures du contrôle de position. Le calcul autonome, précis à un mètre environ, est donné en mètres, sans courbe : il ne passe plus pour un mouvement de l'antenne. Au-delà de 5 m à l'horizontale ou de 10 m en hauteur, la page demande de vérifier la position déclarée, son repère et le récepteur.
- Ciel et signal, Accueil. Une direction n'est plus signalée parce qu'elle est basse sur l'horizon : son signal est comparé à celui des autres directions à la même hauteur, et la page dit quand il n'y a pas assez de mesures. La page Ciel et signal voit aussi un signal faible sur plus de la moitié de l'horizon, et rappelle qu'une direction sans aucun signal n'est pas comptée. Essayé avec un ciel simulé, pas sur une vraie antenne.
- Accueil, Ciel et signal, Flux. Un satellite dont la Station mesure le signal est dit « signal reçu », et non plus « utilisé » : elle ne sait pas s'il sert à un calcul.
- Documentation. Le README, les pages d'installation, les guides et ce journal ne présentent plus deux éditions, ni un mode simple et un mode pro : il n'y a qu'une Station, avec toutes ses fonctions d'origine. Les commandes d'installation donnent le numéro de cette version candidate.

## 1.0.0-rc.1 — 23 décembre 2026

Première version candidate, pour essais ([notes de version](docs/notes-de-version/1.0.0-rc.1.md)).

- Signature des paquets. Le fichier `SHA256SUMS` de chaque version est signé (Ed25519) par la clé de publication, et la signature `SHA256SUMS.sig` est jointe à la version. `install.sh` et `mettre-a-jour.sh` la vérifient avec la clé écrite dans le script, avant de lire `SHA256SUMS` : signature absente ou fausse, rien n'est installé. `bash install.sh --verifier <archive>` fait ce contrôle seul. Dérogations, pour un programme ou un paquet construit sur place : `--binary` (inchangé) et `mettre-a-jour.sh --paquet-non-publie` (nouveau, à ajouter aux scripts qui lançaient `mettre-a-jour.sh` sur un paquet maison). Il faut OpenSSL 3 sur la machine. Le flux de publication ne crée aucune version tant que la clé publique n'est pas dans le dépôt ; elle y est depuis le 23 décembre 2026, et la version candidate 1.0.0-rc.1 est la première publiée avec cette signature ([création de la clé](docs/publication.md#2-réglages-à-faire-une-fois-dans-github), [vérifier un paquet](docs/publication.md#5-vérifier-un-paquet-téléchargé)). `mettre-a-jour.sh` installe les fichiers de l'archive vérifiée, pas ceux du dossier décompressé à côté, et refuse un paquet publié plus ancien que la version en service (sauf `--version-anterieure`). Les trois scripts portent une version minimale (`VERSION_MINIMALE`, vide aujourd'hui) : remplie, elle fait refuser un paquet plus ancien même bien signé. Essayé avec des clés jetables et OpenSSL 3.0.13, pas encore sur un Raspberry Pi.
- Installation en ligne. `install.sh` télécharge les versions sous le nom d'étiquette du flux de publication, `vX.Y.Z` (il cherchait `station-vX.Y.Z`, que rien ne crée). Sans `--version`, il prend la dernière version définitive ; une version candidate se demande par `--version X.Y.Z-rc.N`. Sans `--version`, il ne remplace pas un programme installé par une version plus ancienne. Essayé sur PC avec un téléchargement simulé (fichiers lus dans un dossier local, aucune requête HTTP), pas encore contre une version publiée.
- Publication. Une étiquette `vX.Y.Z` ou `vX.Y.Z-rc.N` fabrique les paquets `aarch64`, `armv7` et `x86_64` avec leur `SHA256SUMS` et prépare une version GitHub en brouillon, publiée ensuite à la main ([marche à suivre](docs/publication.md)). Le programme d'une version candidate annonce `X.Y.Z-rc.N` (`--version`, page, rapports, annonces au hub) : une mise à jour signée le fait passer à la candidate suivante puis à la version définitive, dans cet ordre seulement (`rc.9` avant `rc.10`). Première version candidate : 1.0.0-rc.1, publiée le 23 décembre 2026 ([notes](docs/notes-de-version/1.0.0-rc.1.md)). Le flux avait d'abord été essayé à blanc dans GitHub (paquets construits et contrôlés, rien de créé) ; la signature y a été faite et vérifiée pour la première fois à l'étiquette `v1.0.0-rc.1`. La section 1.0 ci-dessous décrit la première mise en ligne des sources, pas une version téléchargeable ; ses « deux éditions » n'existent plus : il n'y a qu'une Station.
- Vigie. Le diagnostic assisté suit le signal de chaque récepteur et propose des vérifications pour l’antenne, la réception, les sorties et le réseau.
- Diagnostics. Chaque caster conserve son état et son débit quand une sortie précédente est désactivée.
- Surveillance. La mesure d’un saut d’horloge ne comprend plus le temps du contrôle du pilier.
- Documentation. Les 305 parcours restants précisent les gestes, les confirmations et les fonctions conditionnelles.
- Vigie. Le menu Fonctions est plus compact sur téléphone et donne accès au bon récepteur, au dépôt RINEX et aux explications du retour de version.
- Système. Le nombre de récepteurs en réception est distingué des appareils configurés. La page Mise à jour précise la version en service et les conditions du retour automatique.
- Enregistrements. La destination RINEX peut être ajoutée, vérifiée et retirée sans modifier l’activation de la sortie.
- Vigie. Le débit en direct et sur 24 heures écarte les pointes dues au remplacement d’une sortie ou à la remise à zéro de ses compteurs.
- Vigie. Recherche par récepteur et type RTCM, accès direct au ciel et à l’enregistrement, distinction des flux dérivés. Les valeurs proposées pour un premier enregistrement se préparent sans écriture. Une réponse tardive conserve les nouvelles saisies dans Données. Le graphique de débit distingue une mesure à zéro d’une absence de mesure.
- Vigie. Les confirmations précisent les fichiers, les récepteurs et les liens concernés. Une base voisine ne peut plus être son propre secours. Le choix du canal de mise à jour reste stable au second clic et la comparaison des flux préserve les préférences anciennes de format inconnu.

## 1.0 — première publication

C'est la première mise en ligne des sources de la Station de RTK Community, le logiciel des bases
GNSS RTK. Aucun paquet n'a été publié sous ce numéro.

> **Rubrique historique.** Elle décrit la Station à ce moment-là. Depuis, les deux éditions et les
> modes « simple » et « pro » n'existent plus, et une partie des travaux et des limites cités
> plus bas est dépassée. L'état actuel est dans les sections du dessus et dans le
> [README](README.md).

### Ce que contient la version 1.0

#### Deux éditions (à l'époque ; il n'y en a plus qu'une)

- **Station** (mode simple, recommandée) : un récepteur par chaîne, plus un second en secours
  venant d'une autre chaîne, jusqu'à trois casters par récepteur, page simple.
- **Master** (mode pro) : en plus, entrées de secours directes, jusqu'à quatre récepteurs par
  chaîne, plus de trois casters par récepteur, console technique.
- Même cœur et même précision dans les deux ; changement d'édition en une commande,
  configuration gardée.

#### La base

- Écrite en C23, pour Raspberry Pi ou toute machine Linux 64 bits avec systemd.
- Lecture du récepteur en RTCM 3, et conversion par la Station elle-même des formats bruts UBX
  (u-blox) et SBF (Septentrio).
- Envoi des corrections vers un ou plusieurs casters NTRIP, en NTRIP 1 ou 2, avec TLS possible.
- Sorties locales pour les rovers du site : caster NTRIP local, serveur TCP, port série.
- Enregistrement des données en RINEX et en RTCM.
- Comparaison continue de plusieurs récepteurs branchés sur la même antenne.
- Réglage d'un récepteur neuf depuis la page : chaque commande est montrée avant l'envoi, puis
  envoyée seulement après votre accord.

#### La page web

- Assistant de mise en route : récepteur, position, caster.
- État, qualité des flux, réglages, système, journal.
- En français ou en anglais, en thème clair ou sombre.

#### Installation et reprise de RTKBase

- Installation en une commande, avec un service systemd durci, un compte sans privilège et un
  pare-feu posé par défaut.
- Reprise d'une base RTKBase (`--replace-rtkbase`) : réglages repris et vérifiés avant tout
  arrêt, services de RTKBase arrêtés mais pas désinstallés, retour automatique à RTKBase si le
  récepteur n'est pas reçu en 60 secondes, et retour à la main par `--rollback`.

#### Sauvegarde

- Sauvegarde chiffrée (clé `age`) de la configuration et des mots de passe, à intervalle
  réglable, dans un dossier local et/ou vers un stockage distant.
- Restauration vérifiée dans un dossier neuf, sans rien écraser.

#### Liaison avec un hub et mises à jour

- Appairage avec un hub par un code, ou par un fichier d'invitation.
- Mises à jour proposées par le hub : signature vérifiée, installation à côté de l'ancienne
  version, retour automatique à l'ancienne si la nouvelle ne démarre pas bien. Elles sont
  éteintes tant que vous ne les autorisez pas.
- Mise à jour par un fichier déposé dans la page, avec signature exigée.

### Ce qui était alors à venir

Rien n'est daté. Ces travaux arriveront dans une version suivante, quand ils seront prouvés.

- La carte du signal de la page Qualité affiche de nouveau les mesures de la Station. Les courbes
  par constellation laissent un blanc quand une mesure manque, et un tableau donne la dernière
  valeur, le minimum et le maximum. Les animations d'ouverture sont plus courtes.
- Les boutons répétés disent, pour les lecteurs d'écran, le récepteur et la date concernés.
- Le choix « Afficher les récepteurs débranchés » est de nouveau gardé par le navigateur. Il se
  perdait à chaque relecture depuis le changement de nom du logiciel.
- Les six rubriques de la Station sont accessibles dès l’ouverture. La page Qualité du signal
  partage la lecture des récepteurs avec l’en-tête et charge le rapport et les compteurs en parallèle.
- Après identification, l’assistant de mise en route permet de passer directement au
  récepteur, à la position, au caster ou au récapitulatif. Les étapes guidées restent
  disponibles et la validation exige les mêmes renseignements dans les deux parcours.
- Sur téléphone, les onglets et les récepteurs passent à la ligne. Le chemin des corrections
  se lit de haut en bas et les tableaux de Liaisons deviennent des fiches avec leurs intitulés.
- Le bouton Fonctions réunit les rubriques et les raccourcis par récepteur dans un index
  consultable au clavier. Les outils d’entretien restent accessibles sans ouvrir de session
  de maintenance. Les liens vers les journées donnent accès aux contrôles RINEX.

- Les messages RTCM se choisissent par famille pour chaque sortie NTRIP. Liaisons indique
  le filtre, les trames en attente et les écritures complètes de la Station par type et par sortie.

- Interface de la Station — accès direct à l’ajout d’un récepteur, retour à la position après
  connexion, état des modifications et de l’appairage, aide au dépôt RINEX et bouton Affichage
  accessible sur téléphone. Les interrupteurs actifs passent au vert ou au bleu selon la palette.

- Destination trop lente (caster, client TCP, client du caster local) : les données de plus de 10 s
  (réglable de 2 à 600 s) sont écartées, la session est coupée puis reprise si le retard persiste,
  et la page dit « En retard » avec l'âge des données en attente ; les autres sorties ne sont pas
  touchées.
- Le programme construit par `make` annonce le numéro de `c_port/station/VERSION` (1.0.0), et non
  plus celui de la Station Rust de référence (0.1.0), gardé pour les seules preuves de parité.
- Les essais de la lecture OSNMA (unitaires, banc, normes, ASan, valgrind, fuzz) sont lancés par
  `make test` et par la CI, comme ceux des autres modules.
- Page d'accueil, visiteur sans session : la position déclarée n'est plus dite « inconnue » mais
  « masquée (connectez-vous) » (« hidden (sign in) » en anglais).
- Script d'installation : l'outil du pare-feu, lancé en root, est pris à une révision figée et son
  empreinte SHA-256 est vérifiée avant de le lancer ; sinon l'installation s'arrête avant de toucher
  au système.
- Script d'installation : une installation neuve ne demande plus « Station ou Master », puisqu'il
  n'y a qu'une Station. `--edition` devient inutile, mais reste accepté pour les scripts existants.
- `INSTALL.md` : adresse de téléchargement à jour (page des publications de ce dépôt).
- Sauvegarde et restauration depuis la page, sans ligne de commande.
- Un réglage, dans la page, pour changer la clé publique qui vérifie les mises à jour.
- Vérification d'une signature de l'éditeur par le script d'installation (il ne vérifie
  aujourd'hui qu'une empreinte).
- Les profils de réseau : un petit fichier, à importer, qui décrit comment se relier à un réseau
  de casters. Ils seront éteints par défaut.

### Limites connues à ce moment-là

- **Essais sur le vrai matériel limités.** La plupart des essais utilisent des récepteurs et des
  casters simulés sur la machine elle-même. Certaines commandes de réglage des récepteurs u-blox,
  Unicore et Septentrio n'ont pas encore été envoyées à un vrai récepteur.
- **Reprise de RTKBase** : si le récepteur envoie un format brut autre que UBX ou SBF (par exemple
  Unicore), la reprise s'arrête et RTKBase reste en service. Il faut d'abord régler le récepteur
  en RTCM 3.
- **Édition Master de l'époque : entrées de secours** à écrire à la main dans le fichier de configuration ; la page
  ne les propose pas.
- **Paquets** : le programme est fourni pour les machines 64 bits (`aarch64` et `x86_64`).
- **Le script d'installation ne vérifie qu'une empreinte** (SHA-256), prise au même endroit que le
  programme, et pas encore une signature de l'éditeur.
- **Pas de support garanti.** Voir la rubrique « Aide » du README.
