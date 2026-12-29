# Second calcul par PRIDE PPP-AR (Station, C23 seul)

PRIDE PPP-AR est un programme extérieur et facultatif : `deploy/station/rtkc-pride` le prend chez son éditeur et l'installe dans `/opt/pride-pppar`. **Aucun fichier de PRIDE n'est ici.** Guide : `docs/guides/second-calcul-pride.md`.

| Fichier | Rôle |
| --- | --- |
| `src/pr_entrees.c` | demande, puis chaque fichier relu et réécrit : PRIDE ne lit rien que nous n'ayons écrit |
| `src/pr_lanceur.c` | sans réseau, sans privilège, 600 Mo, 2 h, un cœur en priorité basse ; tout le groupe arrêté |
| `src/pr_calcul.c` | contrôles avant, dossier neuf, contrôles du résultat ; le code de sortie de PRIDE n'est jamais lu |
| `src/pr_pos.c` | lecteur borné du fichier `pos_` |
| `src/pr_compare.c` | écart avec notre calcul : jamais une adoption, jamais un refus ajouté |
| `src/pr_echange.c` | côté Station : dépôt d'une demande, relecture de la réponse ; commande `--second-calcul` |

Pour la page : `st_pride_installe`, `st_pride_deposer`, `st_pride_arreter`, `st_pride_relire`, `st_pride_comparer`, `st_pride_phrase` (`include/station/st_pride.h`). La Station écrit `/var/lib/rtkc-station/pride/demande`, le service `rtkc-pride` (compte à part) écrit `/var/lib/rtkc-pride/resultat`.

Essais : `make test-station-pride` (dont `banc/faux_pride.py`, un faux PRIDE et des fichiers fabriqués), `normes-`, `asan-`, `valgrind-`, `fuzz-station-pride` ; `sudo python3 -I deploy/station/test-rtkc-pride.py`. Graines du fuzz : `python3 -I station-pride/banc/faux_pride.py --graines station-pride/fuzz/graines`.

Non essayé : vrai Raspberry Pi, calcul pendant une vraie diffusion.
