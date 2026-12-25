# Fonction : contrôle croisé des récepteurs

Quand plusieurs récepteurs sont branchés sur **une même antenne** (par un séparateur), ils
devraient voir le même ciel. Le **contrôle croisé** les compare entre eux et signale celui qui
s'écarte : câble ou port du séparateur abîmé, récepteur lu deux fois par erreur, satellites
perdus.

Il fait partie des fonctions du **mode pro** de la Station (jusqu'à 4 récepteurs ; voir
[mode simple et mode pro](fonction-station-simple-pro.md)).

**Il ne fait jamais rien de lui-même** : il signale, il ne coupe ni ne bascule aucun récepteur.

Source : `crates/station-core/src/crosscheck.rs` (en-tête), `crates/station-core/src/ui/flux.js`,
`c_port/station-reseau/ui_unique.py`.

## 1. L'allumer : déclarer la même antenne

La Station compare seulement les récepteurs qui déclarent **le même groupe d'antenne**.

1. Dans la page de la Station, ouvrez les réglages de chaque récepteur, carte **Position et
   antenne**.
2. Remplissez le champ **Groupe d'antenne** avec **le même nom** pour tous les récepteurs de cette
   antenne (par exemple `toit`). Même nom = même antenne.
3. Enregistrez.

Autre chemin : **Réglages › Avancé › Contrôle croisé des récepteurs**. L'interrupteur ouvre la liste
des récepteurs ; cochez **seulement** ceux qui partagent l'antenne, puis « Activer ». Aucun n'est coché
d'office. Une base voisine, même enregistrée ici, n'est pas proposée ; un récepteur lu par NTRIP et
seulement enregistré l'est une fois son « Groupe d'antenne » rempli. Si un récepteur coché doit changer de
groupe, la page le nomme et attend votre accord.

**Ne mettez jamais dans le même groupe des récepteurs branchés sur des antennes différentes.** La
Station s'y fie : un récepteur du même groupe peut en compléter ou en secourir un autre avec la
position déclarée de celui-ci.

Dans le fichier `station.toml`, c'est la ligne `antenna_group = "toit"` de la section
`[pipeline.station]` de chaque récepteur.

Source : `crates/station-core/src/ui/settings.js` (champ « Groupe d'antenne »),
`c_port/station-reseau/vigie/reglages-avance.js`,
`deploy/station/station.example.toml`, `docs/station/INSTALLATION.md` § 3.

## 2. Ce qu'il signale

Trois constats, sur les satellites à plus de 15° au-dessus de l'horizon :

| Constat | Ce que ça veut dire | Seuil |
| --- | --- | --- |
| **Même récepteur lu deux fois** | deux chaînes lisent en fait le même appareil | force du signal identique au dixième sur tous les signaux communs (30 au moins) |
| **Récepteur affaibli** | une bande de fréquence est plus faible que chez les autres : port du séparateur, jarretière, connecteur, préampli non alimenté | 5 dB ou plus en dessous des autres |
| **Satellites manquants** | un récepteur suit nettement moins de satellites que les autres | moins des trois quarts |

Où le voir : onglet **Flux** de la Station, partie **Détail**, carte **Contrôle croisé des
récepteurs**, avec le nombre de constats. La carte rappelle : « Constats seulement : la station
ne coupe ni ne bascule rien. »

Un récepteur configuré mais **débranché** est tenu hors de la comparaison (sauf si la case
« afficher les récepteurs débranchés » est cochée).

Source : `crates/station-core/src/crosscheck.rs`, `crates/station-core/src/ui/flux.js`,
`docs/manuel/fr/manuel.md` § 14 (Plusieurs récepteurs).

## 3. Côté hub

Sur le hub, **Bases › Banc** met côte à côte les bases d'un banc de récepteurs sur une même
antenne (flux, note, satellites, force du signal, sauts de cycle, latence, écart de position).

Source : `docs/manuel/fr/manuel.md` § 4 (Liste et fiche).

## 4. L'outil de contrôle sur enregistrements

Pour un examen plus poussé, l'outil `controle-recepteurs` compare **2 à 4 enregistrements** RTCM
faits sur une même antenne. Il ne se connecte à rien : il lit seulement les fichiers donnés.

```bash
controle-recepteurs --date 2026-12-01 --texte rapport.txt recepteur1.rtcm3 recepteur2.rtcm3
```

Il rend un verdict : **0** conforme, **1** anomalie, **3** non concluant (pas assez de données),
**2** erreur. Il ne donne **jamais de position absolue**, seulement des écarts entre récepteurs.
Les seuils sont dans un fichier gelé avant toute mesure.

Source : `c_port/controle-recepteurs/README.md`, `docs/mesures/protocole-quatre-recepteurs.md`.

## 5. Ce qui est gardé

- Dans la Station : les constats du moment, affichés dans la page. Le dépôt ne précise pas s'ils
  sont conservés dans un historique.
- Avec l'outil : seulement les rapports que vous lui demandez d'écrire (`--texte`, `--json`).

Source : `crates/station-core/src/crosscheck.rs`, `c_port/controle-recepteurs/README.md`.

## 6. Ce qui est éteint par défaut

- **Le contrôle croisé** : rien n'est comparé tant que deux récepteurs au moins ne déclarent pas
  le même groupe d'antenne.
- **Le mode pro** (plus de deux récepteurs) : la Station démarre en mode simple.
- **Toute action automatique** : il n'y en a pas ; le contrôle ne fait que signaler.

Source : `crates/station-core/src/crosscheck.rs`, `docs/exploitation/station-unique.md`.

## 7. Ce que le dépôt ne précise pas, ou n'a pas essayé

- L'outil `controle-recepteurs` n'est prouvé que sur des flux **fabriqués** : aucune mesure réelle
  n'est faite.
- Le dépôt ne dit pas si le contrôle croisé dans la page est réservé au mode pro, ou s'il
  marche aussi avec deux récepteurs en mode simple (un principal et un de secours).

Source : `CHANGELOG.md` (« Contrôle croisé de récepteurs sur une même antenne »),
`c_port/controle-recepteurs/README.md`.
