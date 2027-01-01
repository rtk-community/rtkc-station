# Épreuve du seuil PRIDE : ce qui est fixé d'avance

Écrit et commité le 01/01/2027 UTC, **avant tout téléchargement d'un fichier de l'épreuve**. Autorisée
par le propriétaire du projet (session principale), **une seule fois**. Les critères du protocole et le
seuil gelé (10 mm à plat, 20 mm en hauteur) ne changent pas.

## Ce qui est mesuré

- Programme : reconstruit depuis le commit `8b8afcd1` (gcc-14 14.2.0, x86_64), SHA-256
  `b12f3131f0eed6a2beb1f9d150df2d79a50e0b2e5fa1fe20477fff115c7a7f75`. Il fait notre calcul et lance PRIDE.
- PRIDE PPP-AR : celui installé par `rtkc-pride`, commit `4eadc690`.
- Outil : `seuil-mesures.py` de ce commit, SHA-256
  `964099cbd215d9bd2919f1146b5792b2144f30090276b3923a483a73904afb83`.

## Écrit d'avance

1. S'il n'y a aucun mauvais cas, « aucun mauvais cas déclaré en accord » sera vrai **sans rien prouver**
   sur la capacité de PRIDE à en repérer un. Le rapport le dira en toutes lettres.
2. Chaque taux est donné avec son intervalle de confiance à 95 % (Clopper-Pearson, bilatéral, et la
   borne unilatérale). Réglage compris : 0 faux désaccord sur 26 = de 0 à 13 % (borne unilatérale 11 %) ;
   0 mauvais cas sur 81 = de 0 à 4,5 % (borne unilatérale 3,6 %) ; PRIDE 81 résultats sur 81 = au moins 95,5 %.
3. Aucune charge océanique n'est donnée à PRIDE (`maree` vide), alors que HERS, MAS1, REUN et KOKV sont
   côtières.
4. Après une coupure du réseau ou du conteneur, l'épreuve reprend avec les `res.json` déjà écrits : aucun
   cas rendu n'est recalculé. L'échec d'un programme compte comme un échec.
5. Le rapport est complet, que l'épreuve réussisse ou non, et nomme chaque cas. Aucun second passage.
