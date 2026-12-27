<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Contribuer / Contributing

**[Français](#français)** · **[English](#english)**

## Français

[English version](#english)

### Comment contribuer

Les contributions extérieures sont ouvertes. Proposez vos demandes de fusion (PR) en brouillon.
Règles :

- une demande de fusion = un seul sujet ;
- la description a trois parties : **Ce qui change**, **Vérifications**, **Pas encore vérifié** ;
- chaque correction ou fonction a son essai ; un essai existant n'est jamais retiré, sauté ni
  affaibli ; tout passe avant la demande (gcc-14 et clang-18 sans avertissement, essais, ASan et
  UBSan, valgrind, libFuzzer sur chaque nouvelle entrée lue) ;
- le socle GNSS et le contrat avec le hub sont des copies : une correction se fait dans le dépôt
  d'origine, puis revient par un nouvel export ;
- aucun secret dans Git ; valeurs d'essai visiblement fausses ;
- essais sur 127.0.0.1 ou sur des adresses de documentation seulement ; jamais de connexion à un
  caster qui n'est pas à vous ;
- votre contribution est publiée sous la même licence que le projet :
  AGPL-3.0-or-later ;
- n'envoyez que du code écrit par vous ou de licence compatible, que vous avez le droit de publier ;
  citez tout autre projet lu pour le sujet ;
- une remarque de sécurité se signale en privé, selon [SECURITY.md](SECURITY.md), jamais dans une
  issue ou une PR.

## English

[Version française](#français)

### How to contribute

Outside contributions are open. Please submit your pull requests (PRs) as drafts. Rules:

- one pull request = one topic;
- the description has three parts: **What changes**, **Checks**, **Not checked yet**;
- each fix or feature has its test; an existing test is never removed, skipped or weakened;
  everything passes before the request (gcc-14 and clang-18 with no warning, tests, ASan and UBSan,
  valgrind, libFuzzer on each new input read);
- the GNSS core and the contract with the hub are copies: a fix is made in the original repository,
  then comes back through a new export;
- no secret in Git; obviously fake test values;
- tests on 127.0.0.1 or documentation addresses only; never connect to a caster that is not yours;
- your contribution is published under the same license as the project:
  AGPL-3.0-or-later;
- only send code you wrote yourself or code under a compatible license, which you are allowed to
  publish; name any other project you read for the topic;
- report a security concern privately, as described in [SECURITY.md](SECURITY.md), never in an issue
  or a PR.
