# Second calcul de la position (PRIDE PPP-AR, facultatif)

English version: [second-calculation-pride.md](second-calculation-pride.md).

Un autre logiciel peut vérifier la position de votre base. PRIDE PPP-AR vient de l'université de Wuhan. **Il n'est pas livré avec la Station**, qui marche de la même façon sans lui.

- Il sert de contrôle. Il n'adopte jamais une position, n'en refuse aucune et n'est jamais exigé.
- Rien n'est envoyé à ses auteurs. Le calcul se fait sans réseau.
- Un accord entre les deux calculs n'est pas une preuve : ils utilisent les mêmes mesures et la même antenne saisie.
- Aucune précision n'est promise. **Non essayé sur un vrai Raspberry Pi.**
- Dans la page, **Réglages** : la carte « Calculer la position de la base » lance notre calcul, puis PRIDE s’il est installé et allumé (il est allumé d’origine). La commande décrite plus bas reste possible.

## Installer

- **Installation neuve** de la Station (`install.sh`) : PRIDE est demandé à la fin, sans que la Station l’attende ; un échec n’arrête rien. Sans internet, nouvel essai plus tard. Une image système ne contient pas PRIDE : elle l’installe à son premier démarrage. `--sans-pride` le refuse.
- **Station déjà installée** : relancez une fois l’installateur, puis bouton **Installer PRIDE** dans la carte.
- À la main :

Il faut un système 64 bits, 500 Mo de mémoire libre et 500 Mo de place. Une carte de 512 Mo de mémoire ne convient pas. Le fichier `rtkc-pride` est dans le paquet de la Station et dans `deploy/station/`.

```
sudo bash rtkc-pride installer
```

La commande demande votre accord. Elle télécharge une version fixée depuis le dépôt officiel, contrôle chaque fichier, puis construit le programme dans `/opt/pride-pppar`. Neuf fichiers dont la copie est interdite ne sont jamais téléchargés. En cas d'échec, rien n'est installé.

```
sudo rtkc-pride verifier    contrôle les fichiers installés
sudo rtkc-pride retirer     retire le programme, son compte et ses résultats
```

Retirez-le avant de désinstaller la Station. Les outils de construction de la distribution restent en place.

## Calculer

Le calcul demande au moins 2 h de mesures GPS à deux fréquences, une antenne étalonnée et les fichiers précis du centre CODE pour ce jour. Mettez les fichiers dans un dossier, avec ces noms :

| Nom | Contenu |
| --- | --- |
| `demande.json` | la demande, voir l'exemple |
| `mesures.rnx` | mesures, RINEX 3 non compressé |
| `ephemerides.rnx` | éphémérides diffusées, RINEX 3 |
| `orbites.sp3`, `horloges.clk`, `biais.bia`, `rotation.erp` | produits de CODE, décompressés |
| `antennes.atx` | table d'antennes de l'IGS (`igs20.atx`) |
| `maree.blq` | facultatif : marée océanique de votre lieu, format BLQ |

```json
{"version":1,"id":"essai-1","jour":"2026-12-06","final":true,"antenne":"TRM57971.00","radome":"","hauteur_m":2.0431,"gps_utc_s":18,"maree":""}
```

`hauteur_m` va du repère au sol au bas de l'antenne. L'antenne et la hauteur doivent être celles de l'enregistrement. `final` vaut `false` pour les produits rapides.

```
sudo -u rtkc-pride rtkc-station --second-calcul calculer <dossier> /var/lib/rtkc-pride/resultat
```

La position du repère au sol (ITRF2020, à la date des mesures) est dans `resultat.json` ; `journal.txt` garde les messages de PRIDE. En cas d'échec, `code` donne la raison.

## Limites

- Sans `maree.blq`, la marée océanique est prise dans la table de PRIDE si un point est à moins de 10 km. Sinon, le calcul se fait sans elle et le résultat le signale (`sans_maree`). Près des côtes, cela peut coûter plusieurs millimètres, surtout sur un enregistrement court.
- Avec un récepteur qui reçoit Galileo en E1 et E5b, comme le F9P, seuls les satellites GPS servent (`gps_seul`).
- Le calcul s'arrête au bout de 2 h, ou s'il dépasse 600 Mo de mémoire.
