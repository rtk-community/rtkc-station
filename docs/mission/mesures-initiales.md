<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Mesures initiales de la Station (lot ST1)

Ce document a deux parties. La **partie 1 (protocole)** est écrite et enregistrée dans Git
**avant** la première mesure retenue ; elle ne change plus pour cette campagne. La **partie 2
(résultats)** est ajoutée ensuite, sans toucher à la partie 1. Toute modification du protocole
ouvre une nouvelle campagne, décrite à part.

Les lancements faits pendant la mise au point de l'outil de mesure (avant l'enregistrement de ce
protocole) ne sont pas des mesures : leurs chiffres ne sont pas repris.

## Partie 1 — Protocole (gelé avant la première mesure)

### 1.1 Ce que l'on mesure, et ce que l'on ne mesure pas

Ce sont des **mesures de banc, sur PC, avec des flux simulés**. Elles fixent un point de départ
reproductible avant toute optimisation. Elles ne qualifient **aucun matériel** : ni Raspberry Pi,
ni récepteur réel, ni caster réel. Elles ne disent rien de la précision GNSS (les observations sont
simulées ; un CRC juste ne prouve pas une position juste).

### 1.2 Machine et logiciel

- Machine de banc : conteneur Linux x86_64, 4 processeurs virtuels, 16 Gio de mémoire,
  Ubuntu 24.04 ; noyau, compilateurs et bibliothèques relevés dans la partie 2.
- Station : `rtkc-station` construit par `make -C c_port all` (gcc-14, `-O2`), depuis la révision
  de `main` notée dans la partie 2, **sans aucune modification du code de la Station**.
- Aucun autre travail lourd (compilation, suite d'essais) pendant une mesure : on vérifie la
  charge (`/proc/loadavg`) juste avant chaque lancement et on la note.

### 1.3 Montage (tout sur 127.0.0.1)

Outil : `c_port/station-paquet/banc/parcours_minimal.py`, cible `make -C c_port
essai-parcours-minimal` (voir `reproduire.md`).

- **Récepteur simulé** : `faux_recepteur rtcm 41` (flux simulé du dépôt : MSM7 GPS et Galileo,
  1077 et 1097, une époque par seconde ; éphémérides 1019 et 1046 à la connexion puis toutes les
  30 s). Graine 41 fixe.
- **Relais instrumenté** : la Station le lit comme un récepteur TCP ; il date chaque trame au
  moment où il l'écrit vers la Station (horloge monotone).
- **Station** : profil S1 de la lettre de mission — un récepteur, **trois destinations NTRIP**
  (NTRIP 2 ; NTRIP 1 ; NTRIP 2 avec une liste `keep_types` sans 1005), un **serveur TCP local**,
  position déclarée (`llh`), antenne déclarée.
- **Faux caster NTRIP** : date chaque trame reçue par point de montage, vérifie le CRC, relaie à
  ses clients.
- **Clients** : un rover qui lit `ESSAI1` sur le faux caster ; un client du serveur TCP local.

Les dates du relais, du caster et des clients viennent de la même horloge (un seul processus).

### 1.4 Déroulé

- Profil S1 : **3 lancements** de **600 s** chacun, chauffe de **30 s**, ports différents.
- Scénario « lent » (isolement et fraîcheur, scénarios R04 et R05 de la lettre) : **1 lancement de
  1 200 s**, chauffe 30 s. Une destination NTRIP vise un caster qui lit **64 octets par seconde**
  (fenêtre de réception réduite à 4 096 octets) ; un client du serveur TCP local lit aussi
  64 octets par seconde ; une destination vise un port fermé (caster absent) ; une destination et
  le rover restent normaux.
- Fenêtre d'analyse : trames d'observation (MSM) écrites par le relais après la chauffe et au
  moins 4 s avant la fin.

### 1.5 Indicateurs (définitions fixées)

| Indicateur | Définition |
| --- | --- |
| Retard ajouté par la Station | instant d'arrivée d'une trame MSM au faux caster − instant où le relais l'a écrite vers la Station ; par destination ; p50, p95, p99, max, nombre |
| Retard de bout en bout | même calcul à l'arrivée chez le rover (Station + faux caster) |
| Pertes, ordre, octets | trames MSM de la fenêtre absentes à l'arrivée ; arrivées hors d'ordre ; trames dont les octets diffèrent de ceux envoyés ; CRC faux |
| Première observation | délai entre le lancement du processus et la première trame MSM au faux caster (`ESSAI1`) |
| CPU | (utime + stime) du processus, échantillonné chaque seconde (résolution : 1 tic = 10 ms, soit 1 % par seconde) |
| Mémoire | VmRSS au début, à la fin et maximum ; descripteurs ouverts au début et à la fin |
| Appels courts de l'interface | durée de `GET /api/status`, une fois par seconde |
| Âge chez un lecteur lent (scénario lent) | arrivée − écriture par le relais, maximum par minute |

Le p99 est la valeur sous laquelle passent 99 % des mesures (rang arrondi au-dessus).

### 1.6 Critères

- **Validité du parcours** (toute mesure S1 qui échoue ici est rejetée et signalée, pas
  corrigée) : 0 trame MSM manquante, 0 hors d'ordre, 0 octet différent, 0 CRC faux, sur chaque
  destination, chez le rover et chez le client TCP ; 1005 reçue par `ESSAI1` et `ESSAI2`.
- **Cibles de recette proposées** par la lettre de mission (comparées, **pas gelées comme
  critères de qualification** : la machine n'est pas le matériel de référence) : retard ajouté
  p99 ≤ 20 ms en S1 ; appels courts p95 ≤ 500 ms et p99 ≤ 1 s ; première observation ≤ 10 s.
- **Scénario lent** : on constate et on chiffre ; deux questions : (a) les sorties normales
  gardent-elles leur fraîcheur (retard p99 ≤ 20 ms, aucune perte) pendant qu'une destination est
  lente ou absente ? (b) l'âge des données livrées au lecteur lent reste-t-il borné en temps ?

### 1.7 Limites connues du montage

- Le relais, le caster et les clients sont en Python : leurs propres délais d'ordonnancement sont
  inclus dans le « retard ajouté par la Station » (majorant, pas valeur exacte).
- Boucle locale (loopback) : ni réseau réel, ni TLS, ni perte de paquets.
- Le flux simulé (≈ 0,5 ko/s) est plus léger qu'un récepteur multi-constellation réel.
- La résolution du CPU (1 % par seconde) ne permet pas de distinguer de très faibles charges.

## Partie 2 — Résultats (campagne du 21/12/2026)

Révision mesurée : `main` `6d357ee` (code de la Station inchangé) ; outil et protocole aux
commits `0574331` et `010ddaa` de la branche `claude/st0-st1`, poussés avant la première mesure.
Programme : `c_port/build/rtkc-station`, SHA-256 `7c8573ff…d282`, annonce `0.1.0`. Les fichiers
JSON complets (échantillons seconde par seconde) ne sont pas versionnés ; ils se régénèrent par
`reproduire.md` § 4.

**Tout ce qui suit est simulé** (faux récepteur, faux caster, PC) : aucun matériel réel.

### 2.1 Conditions

| Lancement | Début (UTC) | Charge de la machine au début (1 / 5 / 15 min) | Remarque |
| --- | --- | --- | --- |
| S1-1 | 18:42:19 | 0,28 / 1,53 / 1,70 | conforme |
| S1-2 | 18:52:21 | 0,10 / 0,30 / 0,95 | conforme |
| S1-3 | 19:02:23 | 1,47 / 1,01 / 0,94 | **non conforme** : un travail lourd extérieur à cette mesure (machine partagée) a démarré pendant le lancement ; la charge atteignait ≈ 9 à la fin. Résultat gardé et signalé, pas retenu pour les cibles |
| Lent | 19:12:25 | 9,61 / 8,04 / 4,45 | même charge extérieure ; sans effet sur la conclusion (âges en minutes) |

### 2.2 Profil S1 — validité du parcours

Dans les trois lancements : 1 134 trames MSM dans la fenêtre d'analyse ; **0 manquante, 0 hors
d'ordre, 0 octet différent, 0 CRC faux** sur `ESSAI1` (NTRIP 2), `ESSAI2` (NTRIP 1), `ESSAI3`
(NTRIP 2, `keep_types`), chez le rover et chez le client TCP local. 1005 et 1033 injectées reçues
par `ESSAI1` et `ESSAI2` ; **aucune 1005 sur `ESSAI3`** (liste `keep_types` sans 1005), sans
que `/api/status` le signale (constat A7). Toutes les sorties `connected` (1 session chacune),
`lagged_frames` 0. Verdict de l'outil : « tout est bon » (3/3).

### 2.3 Profil S1 — retard ajouté par la Station (ms)

| Destination | S1-1 p50 / p95 / p99 / max | S1-2 p50 / p95 / p99 / max | S1-3 (charge extérieure) p99 / max |
| --- | --- | --- | --- |
| `ESSAI1` NTRIP 2 | 1,66 / 3,40 / 9,88 / 14,06 | 1,62 / 4,31 / 9,29 / 16,62 | 15,72 / 41,53 |
| `ESSAI2` NTRIP 1 | 1,60 / 3,39 / 5,63 / 11,66 | 1,72 / 4,41 / 11,73 / 13,80 | 14,63 / 32,57 |
| `ESSAI3` NTRIP 2 filtré | 1,62 / 3,54 / 6,84 / 11,26 | 1,64 / 4,72 / 8,38 / 14,26 | 18,05 / 28,88 |
| Serveur TCP local | 0,67 / 3,01 / 6,35 / 15,36 | 0,72 / 3,52 / 10,39 / 14,92 | 19,55 / 36,22 |
| Rover (bout en bout, via le faux caster) | 2,76 / 4,70 / 16,69 / 21,35 | 2,86 / 6,35 / 18,42 / 22,54 | 33,72 / 58,03 |

n = 1 134 par case. Ces valeurs incluent les délais de l'outil Python (majorant).
**Cible proposée p99 ≤ 20 ms en S1 : atteinte** dans les deux lancements conformes (pire p99 :
11,73 ms) ; dépassée par le maximum du lancement chargé seulement.

### 2.4 Profil S1 — ressources et interface

| Indicateur | S1-1 | S1-2 | S1-3 |
| --- | --- | --- | --- |
| Processus prêt (`/api/status` répond) | 9 ms | 18 ms | 16 ms |
| Première observation au caster après le lancement | 15,5 ms | 24,9 ms | 21,9 ms |
| CPU (par seconde) moyenne / p99 / max | 0,26 % / 2 % / 2 % | 0,27 % / 1 % / 2 % | 0,29 % / 1 % / 2 % |
| Mémoire VmRSS début → fin (max) | 10,0 → 12,2 Mio (12,2) | 9,8 → 12,0 Mio (12,0) | 10,0 → 12,2 Mio (12,2) |
| Descripteurs ouverts début → fin | 17 → 18 | 17 → 17 | 17 → 17 |
| Fils d'exécution | 1 | 1 | 1 |
| `GET /api/status` p50 / p95 / p99 / max | 2,4 / 3,8 / 5,1 / 14,9 ms | 2,6 / 5,1 / 7,1 / 23,4 ms | 3,2 / 8,0 / 10,7 / 19,4 ms |
| Débit MSM reçu par `ESSAI1` | 552 o/s | 579 o/s | 586 o/s |

Cibles proposées : appels courts p95 ≤ 500 ms et p99 ≤ 1 s **atteintes** (sur PC) ; première
observation ≤ 10 s **atteinte** (le faux récepteur émet dès la connexion ; aucune attente d'heure
ni d'acquisition GNSS ici).

Mémoire : la RSS monte d'environ 2,2 Mio en 10 minutes, de façon semblable dans les trois
lancements ; sur 20 minutes (scénario lent) elle monte à 13,0 Mio puis redescend à 11,6 Mio. Pas
de fuite démontrée ; **à suivre sur l'endurance de 72 h** (historiques remplis sur 24 h,
par exemple).

### 2.5 Scénario « lent » (1 200 s) — isolement et fraîcheur

| Sortie | Résultat |
| --- | --- |
| `ESSAI1` (normal) | 2 334 MSM, 0 manquante ; retard p50 0,89 ms, p99 8,01 ms, max 15,83 ms |
| Rover sur `ESSAI1` | 0 manquante ; p99 17,19 ms |
| Client TCP local normal | 0 manquante ; p99 8,41 ms |
| `ABSENT` (port fermé) | état `retry`, message « connexion impossible … Connection refused », aucune session ; **sans effet mesuré** sur les autres sorties |
| `LENT` (caster qui lit 64 o/s) | âge des trames livrées, maximum par minute : 51 s (min 0), 108 s (1), 215 s (3), 542 s (9), 874 s (15), **1 096 s (19)** — croissance continue d'environ 54 s par minute ; état `connected`, `lagged_frames` 0, `frames_sent` 4 554 (identique à `ESSAI1`) |
| Client TCP local lent (64 o/s) | même comportement : 1 090 s d'âge à la 19e minute ; aucune trame comptée comme écartée |

Réponses aux deux questions du protocole :

- (a) **Oui** : les sorties normales gardent leur fraîcheur (p99 ≤ 20 ms, aucune perte) pendant
  qu'une destination est lente ou absente. Isolement des sorties : **conforme** sur ce banc.
- (b) **Non** : l'âge des données livrées à un lecteur lent n'est pas borné en temps ; il atteint
  18 minutes en 20 minutes d'essai et l'état affiché ne le montre pas. C'est le constat N1 de
  `constats.md` et le premier correctif proposé.

### 2.6 Échecs et réserves

- Aucun échec du parcours. Le lancement S1-3 et le scénario lent ont subi une charge extérieure
  (machine partagée) : signalée ci-dessus, non corrigée après coup.
- CPU proche de la résolution de mesure (1 % par seconde) : le profil S1 simulé ne charge pas la
  Station ; ces chiffres ne disent rien d'un Raspberry Pi ni d'un flux multi-constellation réel.
- L'ouverture de session (création du mot de passe, contrôle de `/api/position`) a lieu après la
  fenêtre d'analyse : son effet sur le relais n'est donc pas compté dans les retards S1. Il est
  traité à part (constat N7).

### 2.7 Contrôle complémentaire hors campagne : parcours S1 sous valgrind

Pas une mesure de performance (valgrind ralentit fortement le programme) ; contrôle mémoire du
parcours réel. 90 s, chauffe 20 s, machine chargée par un travail extérieur : **0 erreur
valgrind, aucun bloc perdu** (« All heap blocks were freed »). 142 trames MSM sur 144 reçues
partout, dans l'ordre, octet pour octet ; les 2 dernières n'étaient pas encore parties quand
l'outil s'est arrêté : la création du mot de passe en fin d'essai a bloqué le programme
≈ 3,9 s (p99 du retard 3 901 ms), ce qui a révélé le constat N7.
