<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Image système : une carte prête à l'emploi

Une **image** contient Debian 13 (64 bits) et la Station déjà installée. On la copie sur une carte
microSD, on branche le câble réseau, et la page de la Station répond.

**État : à l'essai.** Aucune image n'est publiée et aucune n'a encore démarré sur une vraie carte.
La construction contrôle chaque image et la démarre dans un émulateur ; cela ne prouve ni
l'amorçage, ni le réseau, ni l'USB des vraies cartes.

| Image | Cartes |
| --- | --- |
| `raspberry-pi` | Raspberry Pi 3B, 3B+, 4, 5 |
| `orange-pi-zero3` | Orange Pi Zero 3 |
| `orange-pi-5` | Orange Pi 5 (pas les 5 Plus, 5B, 5 Pro ni 5 Max) |

**Réseau par câble seulement.** Le Wi-Fi n'est pas configuré ; il est éteint sur Raspberry Pi.

## Mise en route

1. Copier l'image `.img.xz` sur une microSD de 8 Go ou plus, avec
   [balenaEtcher](https://etcher.balena.io) ou Raspberry Pi Imager (« image personnalisée », sans
   ses réglages : ils sont ignorés). Tout le contenu de la carte est effacé.
2. Mettre la carte, brancher le **câble réseau**, le récepteur, puis l'alimentation. Le premier
   démarrage prend quelques minutes.
3. Depuis un ordinateur du même réseau, ouvrir **<http://rtkc-station.local:8080>**. Si le nom ne
   répond pas, prendre l'adresse affichée sur l'écran ou par la box.
4. L'assistant demande un **code**. Le lire au choix :
   - sur un **écran** branché en HDMI : il s'affiche seul, sans clavier ni compte ;
   - par **SSH**, si une clé a été préparée (ci-dessous) :
     `sudo journalctl -u rtkc-station | grep code`.
5. À la fin de l'assistant, **créer tout de suite le mot de passe** de la Station.

**Faire cette première visite sans attendre, sur un réseau de confiance.** L'image n'a aucun mot de
passe d'origine : tant que le vôtre n'est pas créé, la Station n'est protégée que par ce code, puis
par le fait que seul le réseau local peut créer le mot de passe.

## Compte Linux et SSH (facultatif)

La Station n'en a pas besoin. Au départ il n'y a aucun compte et SSH est éteint. Pour en créer un :

- **sans écran** : avant le premier démarrage, ouvrir la partition `RTKC-BOOT` de la carte, copier
  `rtkc-station.txt.exemple` sous le nom `rtkc-station.txt` et y mettre sa **clé SSH publique**. Le
  fichier est lu une fois, puis effacé. On peut aussi y changer le nom de la machine. Un mot de
  passe y est refusé. Ce compte peut tout faire avec `sudo`, sans mot de passe : garder la clé
  privée en sûreté.
- **avec écran et clavier** (français) : touche Entrée, puis nom et mot de passe (10 caractères au
  moins). SSH s'allume, mais il n'accepte que des clés.

## Ce qui est réglé d'avance

- Pare-feu fermé, sauf l'interface, les sorties locales et SSH depuis le réseau local.
- Heure par NTP. Journal gardé sur la carte, 100 Mo au plus.
- La carte s'agrandit seule au premier démarrage ; chaque carte tire ses propres clés.
- **Les mises à jour ne sont pas automatiques** : Debian se met à jour par `sudo apt update` puis
  `sudo apt full-upgrade`, ou par la page de la Station. Sur Orange Pi, U-Boot ne se met pas à jour
  seul.
- Versions exactes : `/etc/rtkc-image`. Licences : `/usr/share/doc/rtkc-station-image/` et
  [`THIRD_PARTY.md`](../THIRD_PARTY.md), § 5.

## Construire une image

Sur GitHub : **Actions › images › Run workflow** (version de la Station à indiquer, ou rien pour la
plus récente, candidate comprise). Les images et leurs empreintes SHA-256 restent sept jours dans
les fichiers de l'exécution. **Une tâche rouge veut dire : ne pas utiliser cette image** ; sa
console est dans `demarrage-<carte>`. Rien n'est publié.

Sur une machine Debian 13 (arm64 de préférence), avec les paquets listés dans
[`images.yml`](../.github/workflows/images.yml) :

```sh
sudo deploy/station/image/construire.sh orange-pi-zero3 sortie --paquet rtkc-station-c-X.Y.Z-aarch64-unknown-linux-musl.tar.gz
sudo deploy/station/image/essai-demarrage.sh sortie/<image>.img virt journaux     # raspi3b pour Raspberry Pi
sudo deploy/station/image/essai-local.sh <paquet de cette machine> <rtkc-pare-feu>  # sans Debian ni carte
```

`construire.sh` arrête tout si un pilote, le device tree ou le noyau attendu manque : l'image d'une
carte mal gérée par Debian n'existe pas.

Le paquet doit être à côté de ses fichiers `SHA256SUMS` et `SHA256SUMS.sig` : la signature est
vérifiée avec la clé du dépôt avant tout usage.

## À vérifier sur une vraie carte

Pour **chaque** modèle, avant toute publication :

- [ ] la carte démarre depuis la microSD, à froid, dix fois de suite ;
- [ ] Ethernet : adresse reçue, débit normal, câble débranché puis rebranché ;
- [ ] `rtkc-station.local` répond depuis Windows, macOS, Linux et un téléphone ;
- [ ] l'écran HDMI montre l'adresse et le code ; le clavier USB crée un compte ;
- [ ] un vrai récepteur est vu sur **chaque** prise USB, puis débranché et rebranché ;
- [ ] assistant complet, mot de passe, une heure de corrections vers un caster d'essai ;
- [ ] `rtkc-station.txt` avec clé : SSH marche, fichier effacé ;
- [ ] redémarrage et arrêt depuis la page ; coupure de courant en marche ;
- [ ] `apt full-upgrade` avec un nouveau noyau, puis redémarrage ;
- [ ] heure juste après un démarrage sans réseau, puis réseau rebranché ;
- [ ] température et mémoire après une journée.
