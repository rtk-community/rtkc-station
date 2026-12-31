<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Trouver ma Station : notes techniques

Programme pour ordinateur (Windows, macOS, Linux ; x86-64 et arm64) qui cherche les Stations du réseau
local et pose un raccourci sur le bureau. Guide pour l'utilisateur :
[français](../../docs/guides/trouver-ma-station.md), [anglais](../../docs/guides/trouver-ma-station.en.md).

## Ce qu'il fait

- **Recherche** : `GET` sur le port 8080, et sur un autre port si la personne l'écrit, aux adresses privées
  des cartes de l'ordinateur. Au plus 8 cartes, 1 022 adresses par carte (au-delà, les 256 voisines), 100
  essais par seconde. VPN, conteneurs et machines virtuelles sont reconnus au nom de la carte.
  Un VPN n'est jamais essayé ; une carte virtuelle l'est si elle porte la passerelle par défaut (Windows,
  Linux) ; les ponts et Hyper-V le sont aussi quand il ne reste aucune autre carte.
- **Reconnaissance** : `/` doit répondre 302 vers `/vigie/accueil.html`, et cette page porter le titre
  « RTKC Station — ». Le nom vient de `/api/status` si la lecture est libre. **Changer l'un des deux côté
  Station rend les Stations introuvables** : `essai.py --station` échoue alors.
- **Page** : servie sur 127.0.0.1 seulement, à un port tiré par le système, sous un jeton de 128 bits ;
  l'en-tête `Host` est vérifié. Arrêt 5 s après la fermeture de la page, ou après 3 min sans nouvelles.
- **Raccourci** : `.url`, `.webloc` ou `.desktop`. Le nom du fichier est fixe et l'adresse est celle
  réellement contactée : rien ne vient de la réponse. Seul un raccourci écrit par ce programme peut être
  remplacé, après un clic.

Options : `--port N`, `--sans-navigateur`, `--essai-local` (ne cherche que de 127.0.0.1 à 127.0.0.6).

## Écart aux règles du port C

Ce programme n'emploie ni libevent ni OpenSSL (`c_port/REGLES.md`, § 3 et 6) : ces bibliothèques
n'existent pas d'origine sous Windows et macOS. Il utilise les sockets du système, une boucle et un fil,
sans aucune bibliothèque à installer, et ne parle qu'en HTTP simple, sans secret.

## Construire et essayer

```sh
make normes asan                        # gcc-14 et clang-18
sudo make essais STATION=<rtkc-station> # réseaux isolés (ip netns), fausses et vraie Stations
sudo make valgrind
make fuzz FUZZ_SECONDS=30
python3 -m pip install --require-hashes --only-binary=:all: --target /tmp/zig -r livraison/zig.txt
make livraison ZIG=/tmp/zig/ziglang/zig # les fichiers à donner, et SHA256SUMS
```

`essais/essai.py --navigateur` joue la page dans Chromium. `essais/essai_local.py` est l'essai court pour un
vrai Windows ou un vrai Mac. `make livraison` donne les mêmes octets d'une machine à l'autre, à la même
`VERSION`. Le paquet macOS sort « non-signe » : `livraison/macos.sh` le signe localement sur un Mac.
