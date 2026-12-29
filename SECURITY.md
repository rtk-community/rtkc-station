<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Sécurité / Security

**[Français](#français)** · **[English](#english)**

## Français

[English version](#english)

### Sécurité

- **Signaler une faille.** N'ouvrez jamais d'issue publique pour une faille. Utilisez le
  signalement privé de GitHub (« Report a vulnerability », onglet Security du dépôt).
- **Réglages sûrs par défaut** (décrits dans `deploy/station/install.sh` et le manuel) :
  - le service tourne sous un compte système sans privilège, avec un système de fichiers en lecture
    seule hors de ses deux dossiers ;
  - les mots de passe sont rangés à part, en mode 0600 (`secrets/`) ;
  - un pare-feu est posé par défaut : tout ce qui entre est refusé, sauf SSH, l'interface et les
    sorties locales depuis le réseau local ; retour automatique au bout de 2 minutes sans
    confirmation ;
  - la Station n'envoie aucune commande au récepteur sans que vous l'ayez demandé et confirmé ;
  - les mises à jour venues du hub sont éteintes à l'appairage tant que vous ne les autorisez pas.
- **Accès local dans la version de développement.** Une Station neuve n’a pas de mot de passe
  d’origine. Tant qu’aucun n’est choisi, un appareil relié directement au réseau local lit les pages
  et fait les réglages courants ; les pages le rappellent. Réservez ce réseau aux personnes de
  confiance et choisissez un mot de passe. La protection de lecture déjà réglée par `[api] user`
  reste active.
- **Regarder, sans changer.** Dès qu’un mot de passe existe, tout changement demande une connexion,
  même en local : réglages, sorties, enregistrements, effacement, relance, extinction, mises à jour,
  liaison à un hub, protection locale. Il en va de même pour la liste des appareils connectés et leur
  déconnexion.
- **Gestes protégés.** S’il n’existe pas encore de mot de passe, la page propose de le choisir au
  moment des gestes importants : clé et envoi des mises à jour, entretien, réglage et firmware d’un
  récepteur, téléchargement des réglages avec les mots de passe, restauration, remise à zéro, liaison
  à un hub, courriel des alertes.
- **Premier mot de passe.** Si la Station contient déjà des mots de passe enregistrés (caster, hub,
  alertes…), la page demande d’en retaper un, au choix, et dit lesquels conviennent. Les essais sont
  limités. On peut toujours passer par la machine : `sudo rtkc-station --reset-password`, ou avec
  Docker `docker exec -it <conteneur> rtkc-station --reset-password`, puis
  `docker restart <conteneur>`. En attendant, un visiteur ne peut ni ajouter, ni remplacer, ni
  déplacer un de ces mots de passe.
- **Lecture.** Dès qu’un mot de passe existe, un visiteur qui n’est ni connecté ni en accès local
  libre voit seulement la page de connexion, `/health` et un état minimal (santé de la Station et de
  ses récepteurs). Réglages, journaux, diagnostic et enregistrements demandent une connexion. Sans
  connexion, les adresses de webhook et de ntfy, les courriels, les identifiants et les noms des
  dépôts d’envoi sont toujours masqués ; ils le sont aussi dans le rapport de diagnostic, fait pour
  être transmis.
- **Avant d’ouvrir un accès extérieur**, choisissez un mot de passe dans **Système › Machine ›
  Mots de passe** et cochez **Demander un mot de passe aussi sur le réseau local**. Choisir le mot
  de passe seul protège l’accès à distance et tous les changements ; la lecture reste libre sur le
  réseau local.
  Une Station mise à jour depuis la 1.0.0-rc.1 ou la 1.0.0-rc.2 garde la case cochée si elle avait
  un mot de passe. Sans mot de passe choisi, elle devient libre en local, comme une Station neuve.
- **Relais, Docker et VPN.** Seul un appareil du même réseau que la Station, vu directement, a
  l’accès local libre. Une fois le mot de passe choisi, la machine elle-même et le routeur doivent
  se connecter, car un relais peut prendre leur adresse. En IPv6, le routeur n’est reconnu qu’à
  l’adresse que donnent les routes de la machine, le plus souvent `fe80::…`. En conteneur ou depuis un autre réseau, la
  connexion est toujours nécessaire pour changer un réglage ; le premier mot de passe se choisit
  alors sur la machine : `rtkc-station --reset-password`. Un autre réseau de la maison se déclare
  avec la variable `STATION_LOCAL_NETWORKS` (par exemple `192.168.2.0/24`). La Station ne peut pas
  reconnaître un relais muet placé sur un autre appareil du même réseau : dans ce cas, cochez la
  protection locale. Sur les anciennes versions livrées avec `admin`, remplacez ce mot de passe
  connu de tous avant tout accès extérieur.
- **La page est en HTTP.** Ne laissez pas l'interface joignable directement depuis Internet.
- **Données personnelles.** La Station est prévue pour respecter le RGPD par défaut : rien de
  personnel n'est gardé au-delà du strict nécessaire. Toute conservation plus longue est un réglage,
  désactivé par défaut.
- Ne mettez jamais de mot de passe, de clé ou de jeton dans un message public.

## English

[Version française](#français)

### Security

- **Reporting a vulnerability.** Never open a public issue for a vulnerability. Use GitHub private
  reporting ("Report a vulnerability", Security tab of the repository).
- **Safe settings by default** (described in `deploy/station/install.sh` and the manual):
  - the service runs under an unprivileged system account, with a read-only file system outside its
    two folders;
  - passwords are stored separately, in mode 0600 (`secrets/`);
  - a firewall is set up by default: all incoming traffic is refused, except SSH, the interface and
    local outputs from the local network; automatic rollback after 2 minutes without confirmation;
  - the Station sends no command to the receiver unless you asked for it and confirmed it;
  - updates from the hub are off at pairing until you allow them.
- **Local access in the development version.** A new Station has no default password. Until one is
  chosen, a device connected directly to the local network can read the pages and change everyday
  settings; the pages say so. Use a trusted network and choose a password. Existing read protection
  set by `[api] user` stays in effect.
- **Viewing without changing.** Once a password exists, any change requires signing in, even locally:
  settings, outputs, recordings, deletion, restart, shutdown, updates, linking to a hub, local
  protection. The same applies to the list of signed-in devices and to signing them out.
- **Protected actions.** If there is no password yet, the page offers to choose one at the time of
  an important action: update key and update uploads, receiver maintenance, setup and firmware,
  downloading settings with passwords, restore, factory reset, linking to a hub, alert emails.
- **First password.** If the Station already holds saved passwords (caster, hub, alerts…), the page
  asks you to retype any one of them and says which ones are accepted. Attempts are limited. You can
  always use the machine instead: `sudo rtkc-station --reset-password`, or with Docker
  `docker exec -it <container> rtkc-station --reset-password`, then `docker restart <container>`.
  Until then, a visitor cannot add, replace or move any of these passwords.
- **Reading.** Once a password exists, a visitor who is neither signed in nor on open local access
  only sees the sign-in page, `/health` and a minimal status (health of the Station and its
  receivers). Settings, logs, diagnostics and recordings require signing in. Without signing in,
  webhook and ntfy addresses, email addresses, account names and upload destination names are always
  masked; they are also masked in the diagnostic report, which is meant to be shared.
- **Before allowing remote access**, set a password under **System › Machine › Passwords** and
  select **Require a password on the local network too**. Setting a password alone protects remote
  access and every change; reading stays open on the local network. A Station updated from 1.0.0-rc.1 or
  1.0.0-rc.2 keeps this option selected if it had a password. If no password had been set, its local
  access becomes open, as on a new Station.
- **Proxies, Docker and VPNs.** Only a device on the same network as the Station, seen directly, has
  open local access. Once a password is set, the machine itself and the router must sign in, because
  a proxy can use their address. Over IPv6, the router is only recognized by the address given in
  the machine’s routes, usually `fe80::…`. In a container or from another network, signing in is always
  required to change a setting; the first password is then chosen on the machine:
  `rtkc-station --reset-password`. Declare another network of yours with the
  `STATION_LOCAL_NETWORKS` variable (for example `192.168.2.0/24`). The Station cannot recognize a
  silent proxy running on another device of the same network: in that case, select local protection.
  On older versions that shipped with `admin`, change this publicly known password before allowing
  any remote access.
- **The page uses HTTP.** Do not leave the interface directly reachable from the Internet.
- **Personal data.** The Station is designed to comply with the GDPR by default: nothing personal
  is kept longer than strictly needed. Any longer retention is a setting, disabled by default.
- Never put a password, a key or a token in a public message.
