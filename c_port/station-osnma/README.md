# Lecture OSNMA (Station, C23 seul)

Lit l'état d'authentification Galileo OSNMA que le récepteur calcule lui-même (bloc SBF « OSNMAStatus »), l'expose en lecture seule et peut lever une alerte. **Aucune commande n'est envoyée au récepteur.** Désactivée par défaut (`osnma.json` : `actif`, `alerte`, `delai_s`, `bloquer`). Option de blocage (`bloquer`, éteinte par défaut) : ôte de la **copie transmise** (jamais du récepteur, jamais des enregistrements) les satellites Galileo refusés ou non authentifiés au-delà du délai (`station/src/st_osnma_bloc.c`, `st_osnma_bloc.h`). Page : `station-reseau/vigie/osnma.html`.

- Code : `station/src/st_osnma.c`, `include/station/st_osnma.h`, route `src/st_api_osnma.inc`.
- Essais : `make test-station-osnma` (unitaires dont `t_osnma_bloc.c` : réécriture MSM1 à MSM7 identique à un fabricant indépendant `tests/osnma_msm.h`), `banc/osnma.py` (bout en bout, trames inventées, blocage, page dans Chromium avec `scripts/test-station-vigie-osnma.cjs`, `CSP_CHROME=/usr/bin/google-chrome`), `make fuzz-station-osnma`, `asan-station-osnma`, `valgrind-station-osnma`, `normes-station-osnma`.
- Récepteur sans OSNMA (u-blox, RTCM seul) : état « non disponible », sans erreur.
- Format du bloc SBF : écrit de mémoire, **non vérifié** sur un vrai mosaic-X5 ; tout est isolé dans `st_osnma_parse()`.
