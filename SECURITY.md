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
  - les mises à jour venues du hub sont éteintes à l'appairage tant que vous ne les autorisez pas ;
  - les fonctions nouvelles arrivent éteintes par défaut.
- **Changez le code et les mots de passe initiaux.** L'assistant s'ouvre avec un code donné dans
  le journal. Réglez ensuite une connexion à l'interface (Réglages) avec un mot de passe à vous.
  Ne laissez pas l'interface joignable depuis Internet.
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
  - updates from the hub are off at pairing until you allow them;
  - new features arrive disabled by default.
- **Change the initial code and passwords.** The wizard opens with a code given in the log. Then
  set up a login for the interface (Settings) with a password of your own. Do not leave the
  interface reachable from the Internet.
- **Personal data.** The Station is designed to comply with the GDPR by default: nothing personal
  is kept longer than strictly needed. Any longer retention is a setting, disabled by default.
- Never put a password, a key or a token in a public message.
