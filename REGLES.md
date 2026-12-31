# Règles du dépôt (Station C)

Ce fichier s'applique à **toute personne** qui travaille sur ce dépôt. Ce sont les règles du dépôt
du hub, réduites à la Station (décision du propriétaire du 08/12/2026). Le propriétaire n'est pas
développeur : comptes rendus courts, en français simple.

## 1. Ce que contient ce dépôt

| Partie | Rôle | Se modifie ici ? |
| --- | --- | --- |
| **Station C** (`c_port/station*`, `c_port/include/station`) | logiciel de la base GNSS, sur Raspberry Pi, en C23 | oui |
| **Socle GNSS** (`c_port/src`, `c_port/engine/src`, `c_port/include/*`, `c_port/tests/harness.c`) | codecs et moteur communs avec le hub | **non** : copie du dépôt du hub ; on le corrige là-bas, puis on le recopie (`tools/socle_hub.py copier`) |
| **Contrat Station ↔ hub** (`docs/contrat-api`) | ce que la Station et le hub échangent | **non** : la source est au hub |
| **Outil du pare-feu** (`deploy/pare-feu`) | pare-feu de la machine, livré dans le paquet de la Station | **non** : la source est au hub ; la copie change avec `EXPORT` et `install.sh` ([marche à suivre](docs/publication.md#outil-du-pare-feu)) |
| **Station Rust de référence** (`oracle/`, référence de test, jamais livrée), **oracles** (`c_port/oracle-station*`) | référence des preuves de parité | **figée** : aucune fonction nouvelle en Rust |
| **Installation** (`deploy/station`) | installation, mise à jour, retour arrière | oui |

Le fichier `EXPORT` donne le commit du hub d'origine et l'empreinte de chaque fichier ; la tâche
`socle` de la CI refuse toute modification du socle, du contrat ou de l'outil du pare-feu.

**Une seule Station** pour tout le monde : toutes les fonctions sont disponibles d'origine, sans
édition ni mode, avec un récepteur au départ. On s'inspire de l'ergonomie de RTKBase, **jamais de son
code**.

## 2. Règles Git (obligatoires)

1. **`main` est la seule référence.** Pars toujours de `main` à jour.
2. **Une branche par chantier**, nommée d'après ce chantier.
3. **Une PR = une fonctionnalité**, avec ses essais et sa ligne dans `CHANGELOG.md` (rubrique
   « À venir »). Interdit : fusionner (sauf le mainteneur, aux conditions du § 3), pousser sur
   `main`, `--force`, réécrire l'historique d'une branche qui n'est pas la tienne, supprimer la
   branche d'un autre.
4. **Ne garde jamais de travail uniquement en local** : pousse au moins à la fin de chaque séance
   (PR en brouillon).
5. **Les PR restent en brouillon** (un brouillon ne lance aucune CI). Chantier fini : « Terminé »
   en première ligne de la description, avec l'ordre de fusion (« après #N »).
6. **Branches empilées** : un chantier qui dépend d'une de tes PR part de sa branche ; écris
   « contient #N, à fusionner après #N ». Correction sur #N : sur la branche de #N, puis `git merge`
   dans les branches empilées (jamais `rebase` ni `--force`).

## 3. Entrée dans `main`

Le mainteneur passe une PR en « prête », la fusionne et supprime sa branche **seulement si** :
1. tous les contrôles de la CI sont verts ;
2. une relecture sans point bloquant a eu lieu sur le dernier commit ;
3. le mainteneur a lui-même reconstruit et revérifié le contenu (preuves du § 4) ;
4. la PR ne porte qu'un sujet et décrit honnêtement ce qui n'est pas vérifié.

Fusion par **commit de fusion**, jamais « squash » ni « rebase ». Le propriétaire est informé
après chaque fusion. **Pas de runner auto-hébergé.**

## 4. Qualité et preuves

- `-std=c23 -Wall -Wextra -Wpedantic -Werror` avec **gcc-14 et clang-18** (`make -C c_port
  normes`) ; aucune fonction du C23 que l'un des deux refuse.
- Preuves de chaque PR : parité au bit près avec la Station Rust de référence (`make -C c_port
  test`), ASan/UBSan (`asan`), valgrind (`valgrind`), fuzz des entrées extérieures (`fuzz`).
- **Version de Rust fixée** par `rust-toolchain.toml` : la changer demande une PR à part, avec
  toutes les preuves refaites.
- Jamais un essai affaibli, assoupli ni sauté. Essai rouge avant, vert après.
- Fins de ligne Unix (LF) imposées par `.gitattributes`.

## 5. Code d'autres projets

On écrit notre propre code. Faute de mieux, et provisoirement, du code sous licence compatible
avec l'AGPL-3.0 (BSD, MIT, Apache-2.0…), mention de copyright gardée, inscrit à
`THIRD_PARTY.md` (« à remplacer »). Jamais de code sous licence incompatible ou inconnue.

## 6. Sécurité et actions réelles

- Essais sur **127.0.0.1** seulement (faux hub, faux récepteurs, faux casters).
- **Jamais sans accord explicite du propriétaire** : toucher aux machines en service, aux
  flux réels, au firmware des récepteurs.
- **Aucun secret dans le dépôt** : mots de passe, clés, jetons et `.env` restent en dehors.
- **Données personnelles** : RGPD par défaut ; toute conservation plus longue est un réglage de
  l'administrateur, désactivé par défaut.
- Ce dépôt est **public**. Toute publication nécessite l’accord du propriétaire.

## 7. Compte rendu

Chaque PR et chaque fin de chantier se terminent par un résumé **en français simple** :
- **Fait et testé**, avec le nom des essais ;
- **Fait mais non essayé sur du vrai matériel** ;
- **Pas fait / reste à faire** ;
- ce qui demande une décision ou une action du propriétaire.

N'annonce jamais comme terminé quelque chose qui ne l'est pas.
