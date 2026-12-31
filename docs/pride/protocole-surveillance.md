# Protocole : surveillance d'une base (mouvement lent, contrôle par les voisines)

À part du [protocole du seuil d'accord](protocole-seuil.md), commité **seul**, avant toute mesure
(31/12/2026). Il ne se modifie plus après la première mesure ; tout écart s'écrit dans le rapport. Tant que
l'épreuve n'est pas passée, la surveillance **signale sans rien changer** et aucun texte ne promet de
détecter un mouvement.

La surveillance ne déplace jamais la position d'une base : elle signale, une personne décide.

## Mêmes règles que le seuil d'accord

Données publiques de l'IGS seulement (mêmes sources). Deux jeux sans station ni jour communs, et sans
station ni jour du protocole du seuil. Les fichiers de l'épreuve ne sont téléchargés qu'après le choix des
valeurs, écrit et commité. Une seule épreuve. Chaque fausse alerte et chaque mouvement manqué est nommé.

| Jeu | Paires ou stations (réserve à la suite) | Jours de 2026 |
| --- | --- | --- |
| Réglage | stations : ZIM2, BOR1, MAR6, MDVJ, NOT1, CAGL | 101 à 160 |
| Épreuve | stations : GLSV, SOFI, MEDI, NICO, YEL2, ALIC | 161 à 175 et 241 à 285 |

## Mouvement lent (une base seule)

Chaque jour : la position du bas de l'antenne, en ITRF2020 à la date, par notre calcul ; le mouvement
prévu des plaques est retiré avec la vitesse publiée par l'IGS. Référence : médiane des 14 premiers jours
valides. Alerte : la médiane des **D** derniers jours valides s'écarte de la référence de plus de **P** à
plat ou **H** en hauteur.

- D essayé : 3, 5, 7, 10 jours.
- (P, H) essayés, en mm : (5, 10), (8, 16), (10, 20), (15, 30).

Mouvements injectés dans les positions journalières : saut de 20 mm à plat, saut de 40 mm en hauteur,
dérive de 1 mm par jour. On retient, sur le réglage, le couple et le D qui n'ont **aucune fausse alerte**,
puis détectent les sauts au plus vite, puis la dérive au plus tôt ; à égalité, les seuils les plus larges.

Épreuve réussie si : aucune fausse alerte ; chaque saut signalé en **D + 3 jours** au plus ; la dérive
signalée avant 30 mm de déplacement.

## Contrôle du hub par les voisines

Le hub ne reçoit des Stations que des coordonnées : ce contrôle porte sur ce qu'il mesure déjà entre
bases. Chaque jour, pour une base et chaque voisine : écart entre le vecteur mesuré et le vecteur des deux
positions déclarées.

| Jeu | Groupes (une base et ses voisines à moins de 100 km) | Jours de 2026 |
| --- | --- | --- |
| Réglage | groupe autour de BRUX (BRUX, REDU, DOUR, WARE) ; autour de WTZR (WTZR, WTZS, WTZZ) | 101 à 160 |
| Épreuve | autour de ZIMM (ZIMM, ZIM2, ZIM3) ; autour de ONSA (ONSA, ONS1, SPT0) | 161 à 175 et 241 à 285 |

Deux classes de distance : jusqu'à 30 km, et de 30 à 100 km. Seuils essayés (plat, hauteur) en mm :
(10, 20), (15, 30), (20, 40), (30, 60) ; jours de suite au-delà : 1, 2, 3. Une base n'est désignée que si
**au moins deux voisines** la voient déplacée et s'accordent entre elles ; avec une seule voisine, le hub
dit « écart entre deux bases » sans désigner laquelle.

Mouvement injecté : la position déclarée d'une base est fausse de 20 mm, puis de 50 mm, à plat puis en
hauteur. Choix sur le réglage : aucune fausse désignation d'abord, puis la détection la plus rapide.
Épreuve réussie si : aucune base désignée à tort, chaque écart de 50 mm désigné en 3 jours au plus.

Si la méthode de mesure entre bases du hub diffère de ce qui précède au moment de l'épreuve, elle est
écrite ici **avant** toute mesure, dans un commit à part ; après, seulement dans le rapport.

## Rapport

Valeurs retenues, puis un tableau par station ou groupe : chaque alerte avec sa date et ses écarts, chaque
mouvement injecté avec le délai de détection ou « manqué ». Adresses et empreintes SHA-256 des fichiers.
