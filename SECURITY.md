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
  d’origine. Par défaut, tout appareil relié directement au réseau local peut modifier les réglages
  et télécharger la sauvegarde avec les mots de passe des casters. Réservez ce réseau aux personnes
  de confiance. La protection de lecture déjà réglée par `[api] user` reste active.
- **Avant d’ouvrir un accès extérieur**, choisissez un mot de passe dans **Système › Machine ›
  Mots de passe** et cochez **Demander un mot de passe aussi sur le réseau local**. Choisir le mot
  de passe seul protège l’accès à distance et laisse l’accès local libre.
- **Relais, Docker et mises à jour.** Un relais silencieux, un tunnel ou Docker peut présenter
  l’adresse locale d’un intermédiaire à la place de celle du visiteur. La Station peut alors
  accorder à ce visiteur tous les droits locaux, même après une mise à jour depuis une version
  qui exigeait une connexion. Coupez cet accès avant la mise à jour et rétablissez-le après avoir
  activé et vérifié la protection locale. Sur les anciennes versions livrées avec `admin`,
  remplacez ce mot de passe connu de tous avant tout accès extérieur.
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
- **Local access in the development version.** A new Station has no default password. By default,
  any device connected directly to the local network can change settings and download backups
  containing caster passwords. Use a trusted network. Existing read protection set by `[api] user`
  stays in effect.
- **Before allowing remote access**, set a password under **System › Machine › Passwords** and
  select **Require a password on the local network too**. Setting a password alone protects remote
  access and leaves local access open.
- **Proxies, Docker and upgrades.** A silent proxy, a tunnel or Docker can replace the visitor’s
  address with a local one. The Station may grant that visitor full local rights, even after an
  upgrade from a version that required sign-in. Close that access before upgrading. Enable and
  verify local protection before reopening it. On older versions that shipped with `admin`,
  change this publicly known password before allowing any remote access.
- **The page uses HTTP.** Do not leave the interface directly reachable from the Internet.
- **Personal data.** The Station is designed to comply with the GDPR by default: nothing personal
  is kept longer than strictly needed. Any longer retention is a setting, disabled by default.
- Never put a password, a key or a token in a public message.
