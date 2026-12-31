<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Logiciels d'autres projets

Tous les programmes extérieurs que la Station emploie ont leur place ici : **un sous-dossier par
logiciel, jamais leurs sources** (décision du propriétaire). Le dépôt garde seulement nos fichiers : la
version, les empreintes, la recette, la licence. Le hub suit la même règle.

## Où est quoi

| Logiciel | Sert à | Sa place | Sans lui |
|---|---|---|---|
| rclone | envoyer les sauvegardes et les fichiers RINEX au loin, facultatif | [fiche](fiches/rclone.md) ; aura son dossier `tiers/rclone/` | rien ne part au loin, le reste marche |
| smartctl | santé d'un disque, facultatif | [fiche](fiches/smartctl.md) | la page dit que l'état n'est pas disponible |
| systemd, apt, bash, openssl, curl, python3… | commandes du système | [fiche](fiches/systeme.md) | la Station ne s'installe pas |
| Debian, noyau et démarrage des cartes | images prêtes à copier, conteneur | [fiche](fiches/images-systeme.md) | installation sur un système déjà en place |
| Compilateurs, outils de la CI | construire et contrôler | [fiche](fiches/outils-essai.md) | rien ne change pour l'utilisateur |

**Aucun moteur de calcul GNSS n'est appelé** aujourd'hui, et il n'y a donc encore aucun sous-dossier.
La conversion des mesures, le RINEX et la compression Hatanaka sont faits par notre code.

Ne sont pas ici, mais dans [`THIRD_PARTY.md`](../THIRD_PARTY.md) :

- les bibliothèques liées dans le programme (musl, libevent, OpenSSL, zlib, Jansson) : elles en font partie ;
- le code repris d'un autre projet et réécrit chez nous, et les polices.

## Un dossier : toujours les mêmes fichiers

| Fichier | Rôle |
|---|---|
| `ORIGINE` | nom, genre, dépôt officiel, étiquette, commit complet, licence, place et mémoire demandées, machines. **Le seul endroit où la version s'écrit** |
| `MANIFESTE.sha256` | empreinte SHA-256 de chaque fichier gardé de la source, ou du paquet officiel, licence comprise |
| `recette.sh` (ou `Dockerfile`) | télécharge, vérifie, construit ; refuse au moindre écart |
| `lanceur.sh` | notre seul point d'appel : limites, lancement, contrôle du résultat |
| `LISEZMOI.md` | à quoi il sert, comment l'installer, l'allumer, l'enlever |
| `LICENCE.md` | nom de la licence, adresse et empreinte du texte officiel, avis à garder |

Ce qui ne se range pas ainsi a une fiche dans `fiches/`.

## Règles

1. Jamais les sources ni les programmes d'un autre projet dans le dépôt, jamais de correctif caché.
2. Un moteur facultatif est éteint au départ. Son absence ou sa panne n'arrête jamais la diffusion, la
   Station ni sa mise à jour.
3. Une licence ne s'écrit qu'après lecture de son texte officiel. Sinon, la fiche dit « non vérifié ».
4. Ajouter un logiciel, c'est créer son dossier ou sa fiche et l'inscrire au tableau ci-dessus.
