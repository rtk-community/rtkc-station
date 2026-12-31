<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Trouver ma Station

*[English version](trouver-ma-station.en.md)*

« Trouver ma Station » est un petit programme pour votre ordinateur. Il cherche la Station sur votre
réseau local, donne son adresse et son port, et met un raccourci sur le bureau si vous le voulez.

**Pas encore publié.** Il sera joint aux versions de la Station. En attendant, on peut le construire
([mode d'emploi technique](../../c_port/trouver-station/LISEZMOI.md)).

## 1. Prendre le bon fichier

| Votre ordinateur | Fichier |
| --- | --- |
| Windows 10 ou 11 | `trouver-ma-station-windows-x64.exe` (`-arm64` pour un PC à processeur ARM) |
| Mac, macOS 11 ou plus récent | `trouver-ma-station-macos.zip` |
| Linux | `trouver-ma-station-linux-x64.tar.gz` (`-arm64` pour un Raspberry Pi 64 bits) |

## 2. Le lancer

Le programme n'est signé ni auprès de Microsoft ni auprès d'Apple. Un avertissement est donc normal la
première fois. Ne passez outre que si le fichier vient de la page des versions de la Station.

- **Windows** : double-cliquez. Si « Windows a protégé votre ordinateur » s'affiche, cliquez sur
  **Informations complémentaires**, puis **Exécuter quand même**.
- **Mac** : ouvrez le fichier `.zip`, puis « Trouver ma Station ». Au premier refus, allez dans **Réglages
  Système › Confidentialité et sécurité**, puis **Ouvrir quand même**. Si le Mac demande l'accès au réseau
  local, acceptez : sans lui, rien ne peut être trouvé.
- **Linux** : extrayez l'archive, puis clic droit sur `trouver-ma-station` et **Exécuter comme un
  programme**. Sinon, tapez `./trouver-ma-station` dans un terminal ouvert dans ce dossier.

## 3. Choisir la Station

Une page s'ouvre dans votre navigateur. La recherche dure une dizaine de secondes.

![Une Station trouvée : son nom, son adresse, son port et deux boutons](../captures/trouver-ma-station.png)

- **Ouvrir** affiche la page de la Station.
- **Mettre un raccourci sur le bureau** crée « RTKC Station ». Rien n'est écrit sans ce clic.

Fermez la page pour arrêter le programme. Il ne demande jamais de mot de passe. Si une Station que vous ne
connaissez pas apparaît, ne lui donnez pas votre mot de passe.

## Aucune Station trouvée ?

- La Station est-elle allumée depuis deux minutes ?
- L'ordinateur est-il sur la même box, et pas sur un Wi‑Fi « invité » ?
- Un VPN est-il en marche sur l'ordinateur ? Arrêtez-le le temps de la recherche.
- Sur Mac, acceptez l'accès au réseau local, puis **Chercher à nouveau**.
- Avez-vous changé le port 8080 ? Écrivez le vôtre dans la page, puis **Chercher à nouveau**.

## Ce que le programme ne cherche pas

- Les VPN, les conteneurs et les machines virtuelles sont ignorés, sauf une carte virtuelle qui porte la
  passerelle par défaut de l'ordinateur (Windows et Linux). Les ponts et Hyper-V sont essayés s'il ne
  reste aucune autre carte.
- Seules les adresses privées sont essayées (10.x, 172.16 à 172.31, 192.168). Une adresse 169.254
  (pas d'adresse reçue de la box), 100.64 ou publique ne l'est pas : la page dit alors qu'aucun réseau
  local utilisable n'a été trouvé.
- Au plus 16 Stations sont affichées.

## Le raccourci ne marche plus ?

La box a sans doute donné une autre adresse à la Station. Relancez le programme et choisissez **Remplacer
l'ancien**. Pour l'éviter, réservez l'adresse de la Station dans les réglages de la box (« bail DHCP
statique »).

## Sur un téléphone ou une tablette

Il n'y a pas de programme. Tapez dans le navigateur l'adresse trouvée par l'ordinateur, par exemple
`http://192.168.1.42:8080`, puis choisissez « Ajouter à l'écran d'accueil » dans son menu.
