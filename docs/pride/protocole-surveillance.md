# Protocole : surveillance d'une base (mouvement lent, contrôle par les voisines)

À part du [protocole du seuil d'accord](protocole-seuil.md), commité **seul**, avant toute mesure
(31/12/2026). Il ne se modifie plus après la première mesure ; tout écart s'écrit dans le rapport. Tant que
l'épreuve n'est pas passée, la surveillance **signale sans rien changer** et aucun texte ne promet de
détecter un mouvement.

La surveillance ne déplace jamais la position d'une base : elle signale, une personne décide.

## Mêmes règles que le seuil d'accord

Données publiques de l'IGS seulement (mêmes sources). Deux jeux sans station ni jour communs, et sans
station ni jour du protocole du seuil (seule exception, les groupes de voisines : voir plus bas). Les fichiers de l'épreuve ne sont téléchargés qu'après le choix des
valeurs, écrit et commité. Une seule épreuve. Chaque fausse alerte et chaque mouvement manqué est nommé.

**Stations du mouvement lent**, choisies sur leurs fiches IGS et le catalogue des séismes de l'USGS
(magnitude 5,5 et plus à moins de 500 km), sans regarder une seule mesure : pas de changement de matériel
ni de séisme dans les jours retenus.

| Jeu | Stations | Réserve, dans l'ordre | Jours de 2026 |
| --- | --- | --- | --- |
| Réglage | MDVJ, LAMA, REDU, YEBE, ZECK, IRKM | POL2, FLIN | 101 à 160 |
| Épreuve | GLSV, SOFI, MEDI, NICO, YEL2, DUBO | URUM, TID1 | 161 à 175 et 241 à 285 |

Aucune de ces stations n'est dans le protocole du seuil ni au même emplacement. Une station dont la fiche
ou le catalogue signale un événement avant la mesure est remplacée par la suivante, et c'est écrit.

## Mouvement lent (une base seule)

Chaque jour : la position du bas de l'antenne, en ITRF2020 à la date, par notre calcul ; le mouvement
prévu des plaques est retiré (voir ci-dessous). Référence : médiane des 14 premiers jours
valides. Alerte : la médiane des **D** derniers jours valides s'écarte de la référence de plus de **P** à
plat ou **H** en hauteur.

**Position diffusée** : la position du jour est aussi comparée à celle que la base diffuse, portée dans le
même repère et à la même date (hors d'Europe, en ITRF2020, le déplacement de la plaque depuis la date de
cette position est retiré : ce n'est pas un mouvement de la base ; en Europe, ETRF2000 le retire). Même
règle de D jours, avec ses propres seuils, essayés en mm (plat, hauteur) : (15, 30), (20, 40), (30, 60),
(50, 100). Sur le réglage, la position diffusée est la médiane des 14 premiers jours ; l'écart absolu entre
une position déclarée et la vérité n'est pas jugé par cette épreuve.

**Mouvement des plaques** : comme le fera une vraie Station, qui n'a pas de vitesse publiée pour son point.
La vitesse vient du modèle de plaque ITRF2020 (Altamimi et al., 2023), la plaque étant choisie à partir de la
seule position. La vitesse publiée par l'IGS n'est qu'un témoin : on écrit l'écart entre les deux, elle ne
sert ni au choix ni à l'alerte. Près d'une limite de plaques ou dans une zone qui se déforme, le modèle
peut se tromper : l'épreuve ne le couvre pas, et c'est écrit dans le rapport.

**Changement d'antenne ou de récepteur** : la référence repart de zéro (14 nouveaux jours, aucune alerte
entre-temps). Un cas d'essai le vérifie : un saut de 50 mm coïncidant avec un changement déclaré ne donne
pas d'alerte, le même saut sans déclaration en donne une.

- D essayé : 3, 5, 7, 10 jours.
- (P, H) essayés, en mm : (5, 10), (8, 16), (10, 20), (15, 30).

Mouvements injectés dans les positions journalières : saut de 20 mm à plat, saut de 40 mm en hauteur,
dérive de 1 mm par jour. On retient, sur le réglage, le couple et le D qui n'ont **aucune fausse alerte**,
puis détectent les sauts au plus vite, puis la dérive au plus tôt ; à égalité, les seuils les plus larges.

Une alerte se compte par **épisode** (jours d'alerte consécutifs = un seul). On donne toujours le nombre de
jours-stations observés et l'intervalle de confiance à 95 % du taux d'épisodes (loi de Poisson exacte) :
aucune alerte sur N jours-stations ne veut pas dire un taux nul. Ici N est petit (quelques centaines) : la
borne haute sera de l'ordre de plusieurs fausses alertes par station et par an, et le rapport le dira.

Épreuve réussie si : aucune fausse alerte ; chaque saut signalé en **D + 3 jours** au plus ; la dérive
signalée avant 30 mm de déplacement.

## Contrôle du hub par les voisines

Le hub ne reçoit des Stations que des coordonnées : ce contrôle porte sur ce qu'il mesure déjà entre
bases. Chaque jour, pour une base et chaque voisine : écart entre le vecteur mesuré et le vecteur des deux
positions déclarées.

| Jeu | Groupes (une base et ses voisines) | Jours de 2026 |
| --- | --- | --- |
| Réglage | autour de WTZR : WTZR, WTZZ, WTZA (quelques centaines de mètres) | 101 à 160 |
| Épreuve | autour d'ONSA : ONSA, ONS1 (voisines immédiates), SPT0 (environ 70 km) | 161 à 175 et 241 à 285 |

Peu de groupes publics de l'IGS conviennent. WTZR et ONSA servent aussi au protocole du seuil, à d'autres
jours. Les bases à quelques mètres les unes des autres partagent le même ciel : leur accord est plus facile
que celui de deux bases à 50 km. La classe de 30 à 100 km n'a qu'une paire (ONSA et SPT0) : elle est **non
prouvée**, et le hub n'y désigne aucune base.

Deux classes de distance : jusqu'à 30 km, et de 30 à 100 km. Seuils essayés (plat, hauteur) en mm :
(10, 20), (15, 30), (20, 40), (30, 60) ; jours de suite au-delà : 1, 2, 3. Une base n'est désignée que si
**au moins deux voisines** la voient déplacée et s'accordent entre elles ; avec une seule voisine, le hub
dit « écart entre deux bases » sans désigner laquelle.

Mouvement injecté : la position déclarée d'une base est fausse de 20 mm, puis de 50 mm, à plat puis en
hauteur. Choix sur le réglage : aucune fausse désignation d'abord, puis la détection la plus rapide.
Épreuve réussie si : aucune base désignée à tort, chaque écart de 50 mm désigné en 3 jours au plus.

Si la méthode de mesure entre bases du hub diffère de ce qui précède au moment de l'épreuve, elle est
écrite ici **avant** toute mesure, dans un commit à part ; après, seulement dans le rapport.

## Forme des valeurs

Après le réglage et avant l'épreuve, les valeurs retenues sont commitées dans
`docs/pride/seuils-surveillance.json` : `{"version":1,"eprouve":false,"mouvement_eprouve":false,"jours":D,"relatif_mm":[plat,haut],
"diffusee_mm":[plat,haut],"voisines":{"jusqu_a_km":30,"mm":[plat,haut],"jours":N,"voisines_min":2}}`.
`eprouve` couvre la comparaison aux voisines, `mouvement_eprouve` le signalement d'un mouvement ;
une clé absente vaut faux. Chacune passe à vrai seulement si son épreuve est réussie. La Station envoie sa mesure du jour ; le hub ne
montre qu'**une** alerte pour un même mouvement, qu'elle vienne de la Station ou des voisines.

## Portée

Les stations de l'IGS ont de bonnes antennes géodésiques, fixées solidement. **Le résultat ne vaut pas
preuve pour une petite antenne** ni pour un support léger : une Station réelle peut bouger de bruit plus que
ces stations. Le rapport le dit, et la page ne promettra rien pour ce matériel.

Le hub a déjà une méthode sur les vitesses à long terme (`docs/hub-c/mouvement-bases-protocole.md`, gelée,
120 jours au moins). Ce protocole-ci porte sur un signalement à court terme ; il ne la modifie pas.

## Rapport

Valeurs retenues, puis un tableau par station ou groupe : chaque alerte avec sa date et ses écarts, chaque
mouvement injecté avec le délai de détection ou « manqué ». Adresses et empreintes SHA-256 des fichiers.
