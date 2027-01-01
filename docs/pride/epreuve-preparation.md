# Épreuve du seuil PRIDE : ce qui est fixé d'avance

Écrit et commité le 01/01/2027 UTC, **avant tout téléchargement d'un fichier de l'épreuve**. Autorisée
par la session principale, **une seule fois**. Les critères du protocole et le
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

## Incident avant tout calcul (01/01/2027, 06:00 UTC)

Les deux premiers lancements se sont arrêtés à la préparation des fichiers, **avant qu'un seul cas soit
calculé** : des fichiers du jour 330 sont en format compact 3.1 (RINEX 4.02), que le décompresseur employé
(RNXCMP 4.1, par `hatanaka` 2.8.1) ne lit pas. Écarter ces stations aurait contredit le protocole, qui
prévoit d'employer les fichiers RINEX 4, et épuisait la réserve. L'outil emploie maintenant `crx2rnx` de
**RNXCMP 4.2.0** (GSI, `RNXCMP_4.2.0_src.tar.gz`, SHA-256
`9a452d2908a27c5b3152cc424e048847221c065e97f6b1f1a585c7b0c34fbace`). Vérifié avant : sur trois fichiers en
3.0, dont un du réglage, les deux décompresseurs rendent les mêmes octets. Aucun autre changement.
Nouvelle empreinte de `seuil-mesures.py` :
`762086a716771aa377dcd723caf531764036ce61ec21edb180ab04c6b81d0871`.
