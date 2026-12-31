# Règles du port C de la Station (`c_port/`)

Règles communes à tout le code C de ce dépôt. Ce sont celles du port C du dépôt du hub, réduites à
la Station : les exceptions propres au hub et au rover n'ont pas cours ici.

## 1. Norme C

- C23, compilé sans aucun avertissement par gcc-14 et clang-18 :
  `-std=c23 -Wall -Wextra -Wpedantic -Werror` (`make normes`). POSIX.1-2008.
- Interdits : `constexpr`, `#embed`, `memset_explicit`, littéraux `0b…`.
- À utiliser : `[[nodiscard]]`, `ckd_*` (`<stdckdint.h>`) ; les secrets sont effacés par
  `OPENSSL_cleanse`.
- `-ffp-contract=off` : aucune fusion multiplication-addition, les flottants doivent être
  identiques au bit près à ceux du Rust.

## 2. Bibliothèques

- Calcul GNSS : libc et libm seulement.
- Bibliothèques permises, en tout : OpenSSL 3, zlib, jansson, libevent 2.1 (§ 3). Toute autre
  demande l'accord du propriétaire et une ligne dans `THIRD_PARTY.md`.

## 3. Réseau et entrées-sorties

- Réseau sur libevent 2.1 (une boucle, un fil) ; TLS par OpenSSL.
- Port série : termios POSIX ; au banc, une paire pseudo-terminal (`openpty`/`posix_openpt`).
- Aucune connexion extérieure : 127.0.0.1 et faux serveurs seulement.

## 4. Preuves

- Parité au bit près avec un oracle Rust séparé (`oracle*/`, espace de travail cargo vide,
  dépendances par chemin, `cargo build --offline --locked`) ; seule tolérance : un NaN calculé
  vaut un NaN. Nombre de cas donné par fonction.
- Bancs Rust/C sur 127.0.0.1 pour le réseau (octets émis, réponses, fichiers écrits).
- `make asan` propre (fuites comprises), valgrind échantillonné propre, libFuzzer (clang-18) sur
  chaque nouvelle entrée lue, sans plantage.
- Aucun fichier Rust modifié ; aucun secret, binaire, corpus ni `crash-*` dans Git.

## 5. Code écrit pour ce projet

Tout le code de la Station est écrit pour ce projet. On ne lit ni ne copie le code d'un autre
logiciel de base GNSS ou d'un caster dont la licence n'est pas compatible ; on s'inspire seulement
de leur comportement documenté. Les règles de reprise de code (licence compatible, mention
d'origine, ligne dans `THIRD_PARTY.md`) sont celles du `REGLES.md` de la racine, § 5.

## 6. Dérogations

Un lot qui s'écarte de ces règles l'écrit dans son README, avec la raison, et l'écart est
ajouté ici.

- `trouver-station/` (programme pour Windows, macOS et Linux) : sockets du système au lieu de libevent,
  pas d'OpenSSL ; pas d'oracle Rust, la fonction est nouvelle. Raison dans son `LISEZMOI.md`.

Le codec IGS SSR (RTCM 4076) suit les champs IDF001, IDF003, IDF006 et IDF024 du
[format IGS SSR v1.00](https://files.igs.org/pub/data/format/igs_ssr_v1.pdf).
Pour ces champs, les vecteurs indépendants de `make check-igs-ssr` font foi.
L'oracle Rust historique accepte la version réservée 7 et des secondes hors
semaine, place le repère régional avant l'IOD SSR et utilise d'anciennes tables
de signaux.
