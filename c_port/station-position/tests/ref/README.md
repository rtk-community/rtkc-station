# Réponse attendue du calcul de position

`journee.json` : le `resultat.json` d'une journée simulée, écrit par la Station elle-même. L'essai
`test_station_position_calcul` refait le calcul et compare : mêmes nombres d'époques et mêmes raisons,
position à 0,01 mm.

| | |
| --- | --- |
| Mesures | simulées par `tests/journee.h` (moteur `ge_sim` du socle), graine 11 ; aucun vrai récepteur, aucun vrai centre |
| Journée | mercredi 23 décembre 2026, une époque par minute, GPS L1/L2/L5 et Galileo E1/E5a/E5b, antenne à 1,5 m |
| Calcul | sources communes au hub et à la Station (`c_port/leve`) et socle du commit 98c083b41201fcf1f5a8ca409d807c5772f2c926 du hub |
| Machine | x86_64, gcc-14, glibc 2.39, `-O2 -ffp-contract=off` |

Cette réponse dit que le calcul n'a pas changé, pas qu'il est juste sur une vraie base. L'essai vérifie
aussi qu'elle est à moins de 2 cm de la position simulée.

Pour la refaire, après un changement voulu du calcul au hub :
`ST_ESSAI_REFERENCE=/chemin/journee.json` devant l'essai, puis relire les écarts avant de la remplacer.
