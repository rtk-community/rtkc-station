# Fonction : la Station en mode simple et en mode pro

Il n'y a plus deux logiciels (« Station » et « Station Master ») mais **un seul programme**,
`rtkc-station`, affiché partout sous le nom « Station de RTK Community ». Il a deux modes.

## 1. Les deux modes

| | Mode simple (par défaut) | Mode pro |
| --- | --- | --- |
| Récepteurs | un, plus un récepteur de secours pris sur une autre chaîne | jusqu'à 4 |
| Casters par récepteur | 3 au plus | sans cette limite |
| Entrée de secours directe | non | oui |
| Réglages experts, ajout de récepteurs | cachés | visibles |

La page de la Station résume ainsi le mode pro : « jusqu'à 4 récepteurs, enregistrement horaire,
entrée de secours, contrôle croisé » (voir le [guide du contrôle croisé](fonction-controle-croise.md)).

Dans les deux modes : enregistrements RINEX et RTCM, caster NTRIP local, serveur TCP, sortie
série, liaison au hub, même précision. Le mode pro ne rend pas la base plus précise. Le dépôt ne
précise pas en quoi l'« enregistrement horaire » du mode pro diffère des enregistrements RTCM déjà
permis en mode simple.

Source : `docs/exploitation/station-unique.md` § 1 et § 2, `crates/station-core/src/config.rs`
(limites par mode), `c_port/station-reseau/ui_unique.py` (texte de la page),
`docs/manuel/fr/manuel.md` § 14.

## 2. Comment le mode pro s'allume

1. **Tout seul**, dès qu'un **deuxième récepteur** est déclaré (une entrée de secours prise sur
   une autre chaîne ne compte pas). C'est le réglage **automatique**, celui par défaut. Ce mode
   automatique n'est **jamais écrit** dans `station.toml`.
2. **À la main**, dans la page : **Réglages**, rubrique **Station**, carte **Mode de la
   Station**, bouton **Changer le mode** :
   - **automatique** : pro dès le deuxième récepteur ;
   - **simple** : garde la Station en mode simple ;
   - **pro** : mode pro tout de suite.

   « Simple » ou « pro » écrit la ligne `mode = "simple"` ou `mode = "pro"` dans `station.toml`
   (une copie de l'ancien fichier est gardée, puis la Station redémarre en quelques secondes).
   « Automatique » retire cette ligne.
3. **Dans le fichier**, en tête de `station.toml` : `mode = "simple"` ou `mode = "pro"`.

« Simple » est **refusé**, avec la raison, si la configuration ne tient pas en mode simple (par
exemple deux récepteurs directs sur une même chaîne). Une configuration ancienne qui dépasse les
limites continue de tourner, en mode pro.

Note : la note de conception prévoyait une **proposition à confirmer** au deuxième récepteur ; le
programme livré passe en mode pro tout seul, comme décrit ci-dessus.

Source : `docs/exploitation/station-unique.md` § 1 et § 2, `crates/station-core/src/mode.rs`,
`docs/station/station-unique.md` (décisions 1 et 2), `CHANGELOG.md` (« une seule Station »,
2/5 et 6/6).

## 3. Une ancienne Station Master

Elle passe **toute seule en mode pro**, sans perdre aucun réglage ni aucune fonction. Le programme
la reconnaît au démarrage (fichier `mode-transition/legacy-edition`, ancien nom du programme, ou
service en place). Les commandes déjà notées avec l'ancien nom (`rtkc-station-master …`)
marchent encore.

Source : `docs/exploitation/station-unique.md` § 2 et § 3.

## 4. Passer une Station au programme unique

Le programme unique arrive par le **paquet de la nouvelle Station**
(`rtkc-station-c-<version>-<cible>.tar.gz`), en SSH :

```bash
tar xzf rtkc-station-c-<version>-<cible>.tar.gz
cd rtkc-station-c-<version>-<cible>
bash mettre-a-jour.sh
```

Le script contrôle d'abord la configuration avec le nouveau programme ; s'il refuse, **rien n'est
changé**. Il garde une copie de tout dans `~/station-avant-maj-<date>-…/`, avec un script de
retour :

```bash
sudo bash ~/station-avant-maj-<date>-…/retour-arriere.sh
```

Coupure : quelques secondes. La configuration, les secrets et les données ne sont jamais réécrits.

Le script d'installation `deploy/station/install.sh` pose encore, lui, la question de l'édition
(« 1 » Station, « 2 » Master) : voir [Installer une Station](installer-station.md).

Source : `docs/exploitation/station-unique.md` § 4 et § 5, `deploy/station/install.sh`.

## 5. Ce qui est gardé

- Le mode choisi à la main, dans `station.toml` (rien en mode automatique).
- Une copie de `station.toml` à chaque changement de mode.
- La provenance d'une ancienne Master (`mode-transition/legacy-edition`).

Source : `docs/exploitation/station-unique.md`.

## 6. Ce qui est éteint par défaut

- **Le mode pro** : une installation neuve démarre en mode simple. Il ne s'allume qu'au deuxième
  récepteur, ou par le réglage.
- Avec lui, ce qu'il apporte : plus de deux récepteurs, entrées de secours directes, plus de trois
  casters par récepteur, réglages experts.

Source : `docs/station/station-unique.md`, `docs/exploitation/station-unique.md` § 1.

## 7. Ce que le dépôt ne précise pas, ou n'a pas essayé

- Rien n'a été essayé sur un vrai Raspberry Pi, avec de vrais récepteurs et un vrai hub : les
  essais sont faits sur un PC, avec de faux récepteurs.
- Le vrai `install.sh` et le vrai systemd n'ont pas été essayés avec le paquet (un faux script
  les remplace dans l'essai).
- La construction du paquet n'est pas prouvée dans l'essai de bout en bout.

Source : `docs/exploitation/station-unique.md` § 6.
