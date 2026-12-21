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
