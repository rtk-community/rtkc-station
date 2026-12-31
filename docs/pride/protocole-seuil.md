# Protocole : quand dire « vérifiée par PRIDE »

Écrit et commité **seul**, avant toute comparaison entre notre calcul et PRIDE (31/12/2026). Il ne se
modifie plus après la première mesure : tout écart au protocole s'écrit dans le rapport. Tant que
l'épreuve n'est pas passée, **aucun texte ne dit « vérifiée par PRIDE »**.

Déjà fait avant ce protocole, et donc exclu : un essai de lancement de PRIDE seul sur BRUX00BEL, le
06/12/2026 (jour 340), sans comparaison avec notre calcul.

## Ce qu'on décide

Deux nombres : l'écart admis entre les deux calculs, à plat et en hauteur, au bas de l'antenne, en
ITRF2020 à la date des mesures. Au-delà : « à examiner », rien n'est appliqué ni envoyé. En deçà, avec
notre calcul accepté : « vérifiée par PRIDE ».

## Ce qu'un accord ne peut pas voir

Les deux calculs partent des mêmes mesures, de la même antenne et de la même hauteur déclarées. Une
hauteur ou une antenne fausses les déplacent ensemble : l'accord ne les détecte pas. L'épreuve le montre
par des cas à part, comptés et publiés, qui n'entrent pas dans le critère. La page devra le dire.

## Données

Publiques seulement : mesures RINEX 3 à 30 s du réseau IGS et éphémérides diffusées (miroir du BKG),
orbites, horloges, biais et rotation **finaux** de CODE (AIUB), table `igs20.atx`, coordonnées
hebdomadaires combinées de l'IGS (`IGS0OPSSNX…CRD`) comme vérité, ramenées au bas de l'antenne avec la
hauteur de l'en-tête. Les en-têtes en RINEX 4 sont réétiquetés 3.04. Une excentricité horizontale de
l'en-tête d'au plus 2 mm est mise à zéro ; au-delà, la station est remplacée. Chaque retouche est listée.

Stations, dans l'ordre ; réserve employée dans l'ordre quand un fichier manque ou ne convient pas :

| Jeu | Stations | Réserve | Jours de 2026 |
| --- | --- | --- | --- |
| Réglage | BRST, GRAS, ONSA, WTZR, MATE, GOPE | ZIM2, BOR1, MAR6 | 250, 280, 310 |
| Épreuve | POTS, HERS, VILL, JOZ2, MAS1, REUN, NKLG, KOKV | HOFN, FUNC, THTG | 200, 230, 330 |

Aucune station ni aucun jour n'est commun aux deux jeux. Les fichiers de l'épreuve ne sont téléchargés
qu'après le choix du seuil.

## Cas

Pour chaque station et chaque jour, les deux calculs sur les mêmes fichiers :

1. journée entière (24 h) ;
2. 12 premières heures (la plus courte durée que notre règle accepte) ;
3. journée avec 6 h retirées au milieu ;
4. antenne déplacée à midi : la seconde moitié est prise d'un fichier simulant 3 cm de plus en hauteur
   (mesures de phase et de code corrigées selon l'élévation) ;
5. radôme déclaré « NONE » à la place du radôme réel (quand il en a un).

Cas hors critère, à part : hauteur déclarée fausse de 10 cm ; antenne d'un autre type déclarée.

## Mauvais cas

Un cas est **mauvais** quand notre résultat accepté (verdict « ok ») s'écarte de la vérité de plus de
20 mm à plat ou 40 mm en hauteur.

## Choix du seuil (jeu de réglage)

Couples essayés, du plus strict au plus large, en mm (plat, hauteur) : (10, 20), (15, 30), (20, 40),
(30, 60). On retient le plus strict dont le **faux désaccord** (cas bons, verdict « ok », que PRIDE
déclare « à examiner ») reste au plus à 5 % des cas bons. Si aucun n'y arrive, le seuil est (30, 60) et
on le dit.

## Épreuve (une seule fois)

Le seuil choisi est écrit et commité avant de télécharger les fichiers de l'épreuve. L'épreuve est lancée
une fois. Réussie seulement si :

- **aucun** mauvais cas des cas 1 à 5 n'est déclaré en accord ;
- le faux désaccord reste au plus à 10 % des cas bons ;
- PRIDE rend un résultat dans au moins 90 % des cas.

Sinon, « vérifiée par PRIDE » n'est pas écrit, et le rapport dit pourquoi. Aucun second passage avec un
autre seuil sur les mêmes données.

## Rapport

Un tableau par cas, avec **chaque** mauvais cas et chaque désaccord nommés (station, jour, écarts), sans
moyenne qui les cache ; les durées et la mémoire de PRIDE ; les retouches des fichiers ; les écarts au
protocole. Les mesures elles-mêmes ne sont pas copiées dans le dépôt : adresses et empreintes SHA-256.

## Correction avant toute mesure (31/12/2026)

Aucune comparaison n'a encore été faite. Deux points changent, et seulement eux :

- **Vérité.** La combinaison hebdomadaire de l'IGS n'est pas lisible sans compte depuis la machine des
  mesures. La vérité est la solution quotidienne **finale** de CODE pour le jour mesuré
  (`COD0OPSFIN_…_01D_01D_SOL.SNX`, repère IGS20), ramenée au bas de l'antenne avec la hauteur de
  l'en-tête. Limite : elle partage les orbites et les horloges des deux calculs, donc une erreur de ces
  produits n'y paraîtrait pas. Une station absente de cette solution est remplacée.
- **Position autonome.** Notre calcul a besoin de la position autonome que la Station relève elle-même.
  Elle est remplacée par la position approchée de l'en-tête RINEX.
