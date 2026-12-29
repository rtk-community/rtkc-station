# Vigie de la Station C

Interface web de la Station, d'après les maquettes `docs/maquettes/station-accueil/vigie/` (branche
`travail/maquettes-complements`). Décisions D6 (design de la maquette, textes et valeurs réels, aucune
valeur fictive dans un fichier servi) et D7 (ce qui manque se code en C23 ; ce qui est impossible
s'affiche « inconnu » ou « non disponible », avec la raison).

## Ce qui est servi, et comment

- Tout ce dossier (`*.html`, `*.js`, `*.css`), les polices de `c_port/vigie/polices/` et `pages.js`
  (liste des pages faites, écrite à la construction) sont **embarqués dans le programme** par
  `vigie/embarquer.c` (règles en fin de `station-reseau/reseau.mk`). Après une modification, il faut
  reconstruire la Station : rien n'est lu sur le disque à l'exécution.
- `station-reseau/tools/compacter.c` reprend ensuite cette table et celle de l'ancienne interface : il
  compresse chaque fichier en gzip, ne garde qu'une copie des fichiers identiques et calcule deux
  étiquettes `ETag`, une par forme servie. Selon `Accept-Encoding`, la Station envoie la forme gzip, ou
  décompresse le fichier et envoie l'original (`src/st_ui.c`). L'outil tourne sur la machine qui
  construit : il lui faut `zlib1g-dev` et `libssl-dev`.
- `st_api.c` (`vigie_ui`) sert `/vigie/<fichier>` en GET et HEAD, sans session ; `/vigie` et `/vigie/`
  redirigent vers `accueil.html`. Politique `ST_CSP_VIGIE` : aucun `<script>` ni `<style>` en ligne,
  aucun `on…=`, rien d'extérieur, aucune image `data:`.
- Les données viennent des routes `/api/...` de la Station ; celles qui demandent une session restent
  protégées.

## Les fichiers communs

| Fichier | Rôle |
| --- | --- |
| `vigie.css` | feuille de la maquette, **identique octet pour octet** (ne pas la modifier ici) |
| `gabarits.js` | en-tête, onglets, sous-onglets, panneau « Affichage », zone injoignable, en français et en anglais. **Produit** par `tools/vigie_gabarits.py DOSSIER_DES_MAQUETTES` : ne pas l'éditer à la main |
| `affichage.js` | langue, thème, daltonien, animations (gardés dans le navigateur) |
| `coquille.js` | `Vigie.page({...})` : lit `/api/status`, `/api/vigie`, `/api/agents` et les données de la page, dessine (pastilles d'alerte de la cloche et de l'onglet « Diagnostics »), relit à intervalle (onglet affiché seulement) et ne redessine que ce qui a changé (rendu partiel, `c_port/docs/station-vigie-rendu-partiel.md` ; les écouteurs posés par `brancher` sont retirés avant chaque nouveau rendu), gère l'état injoignable et la connexion (`connexion.html?retour=<page>`) ; table `ANCIENNES` (page pas encore faite → ancienne interface ; chaque page en attente est inscrite dans `tools/vigie_liens_anciens.py`, à retirer quand la page est faite) |
| `accueil.html`, `accueil.js` | la page Accueil, modèle pour les suivantes |
| `audit/<page>.md` | audit de chaque page (RÉEL, ÉTEINT HONNÊTE, INCONNU HONNÊTE, CREUX, NON ESSAYABLE ICI) |

## Ajouter une page

1. Copier `accueil.html` en `<page>.html` (même nom que la maquette) ; changer le titre et le script
   de la page. Le fichier est pris tout seul par `reseau.mk` (les noms de la maquette) et entre dans
   `pages.js`. Toutes les pages des onglets sont faites : aucun lien ne mène plus à l'ancienne page
   (contrôle `tools/vigie_liens_anciens.py`).
2. Écrire `<page>.js` : `Vigie.page({onglet, sous, titre, intervalle, injoignable, charger, contenu, brancher})`.
   `contenu(lg, d, o)` rend le balisage de la maquette (mêmes classes, mêmes styles), avec les vraies
   valeurs ; `brancher(main, d, o)` relie les boutons. Les fonctions sans maquette vont après
   `<!-- vigie:ajouts -->`, avec les classes des maquettes et des couleurs `var(--…)` seulement.
3. Si une donnée manque, l'ajouter en C23 (route dans `st_api.c` / `st_api_vigie.inc`, test dans
   `tests/c_vigie.c`, clés dans `banc/api.py` pour les routes propres au C) ; aucune fonction Rust.
4. Jeux de comparaison : `tests/vigie/<page>.json` (un par état de la maquette), écrits par un
   script comme `tools/vigie_jeux_accueil.py`. Les seuls `ecarts` permis sont vrais (une donnée de la
   Station qui diffère de la valeur fictive du dessin, par exemple), jamais un défaut de design.
   Depuis le 16/12/2026 il n'y a plus de mode simple : un seul jeu par état, plus de jeux `-simple`.
5. Essai Playwright : `scripts/test-station-vigie-<page>.cjs`, lancé par
   `tools/essai_vigie_station.py` (fonction `navigateur`).
6. Audit : `audit/<page>.md`, sans aucun CREUX.

## Essais

```sh
cd c_port
make -j2 essai-vigie-station                       # Station C sur 127.0.0.1, récepteurs simulés
make -j2 essai-vigie-station-maquettes MAQUETTES=/chemin/docs/maquettes/station-accueil/vigie
                                                   # comparaison v2 de chaque jeu à sa maquette (protocole, amendement 7)
```

`scripts/vigie-comparer.cjs` règle le thème et la langue en les écrivant dans le navigateur avant le
chargement (amendement de l'outil du 16/12 soir), jamais par des clics dans le menu : une page dont une
fenêtre est ouverte se compare donc comme les autres. Code de sortie 3 : l'outil n'a rien mesuré (erreur,
ou affichage demandé non montré) ; ce n'est pas un « non conforme ».

La mesure qui compte se lance **une seule fois**, après le commit des pages et de leurs `ecarts`
(`docs/maquettes/PROTOCOLE-COMPARAISON-VIGIE.md`) ; les passages d'avant sont des diagnostics, comptés.
