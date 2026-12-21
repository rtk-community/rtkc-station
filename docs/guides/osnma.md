# Lecture OSNMA (Galileo)

La Station lit l'état d'authentification OSNMA que le récepteur (Septentrio mosaic-X5, message SBF d'état OSNMA) calcule lui-même. Elle l'affiche, l'envoie au hub, et le hub l'affiche dans « Bases › Signal des bases ». Galileo HAS n'est pas traité.

## Réglages (désactivés par défaut)
- `actif` : active la lecture. `alerte` : lève une alerte (journal de la Station, alerte du hub). `delai_s` : durée (30 à 86400 s) pendant laquelle un état « ni en service ni désactivé » est toléré avant l'alerte « non authentifié ».
- Réglables par `POST /api/osnma/settings` (connexion requise), enregistrés dans `osnma.json`, chaque changement est journalisé.
- **L'alerte n'est qu'une alerte** : aucune commande n'est envoyée au récepteur.
- `bloquer` : option de blocage, désactivée par défaut (voir « Blocage en option »).

## Page de la Station
`/vigie/osnma.html` (Diagnostics › Récepteurs, bouton en bas de cette page) : état par récepteur (authentifié, non authentifié, échec, usurpation, non disponible, en retard au-delà de 30 s, périmé au-delà de 300 s), satellites authentifiés, refusés et écartés, date de la dernière lecture, les quatre réglages (lecture, alerte, blocage, délai) et le blocage en cours. Les réglages demandent le mot de passe de la Station, comme les autres pages. Français et anglais.

## Blocage en option
Variante faite : **filtrage fin de la copie transmise** (variante i). Quand `actif` et `bloquer` sont vrais, les observations Galileo d'un satellite sont ôtées des messages RTCM MSM1 à MSM7 (1091 à 1097) de la copie que la Station transmet au hub ou à un caster, sert à son caster local et à son serveur TCP, ou écrit sur sa sortie série. **Rien n'est jamais envoyé au récepteur. Les enregistrements (fichiers, RINEX) ne sont jamais touchés.**
- Un satellite est écarté si le récepteur le met dans son masque « refusé » (tout de suite), ou si l'OSNMA du récepteur est « en_service » et que le satellite n'est pas dans son masque « authentifié » depuis plus de `delai_s` (30 s à 24 h, 600 s par défaut).
- Il est repris dès que la condition cesse (après 10 s, pour ne pas clignoter). Chaque blocage et chaque levée sont notés au journal des états (« Blocage OSNMA sur la chaîne … », « Blocage OSNMA levé … »), avec les satellites.
- **Sans information sûre, rien n'est écarté** : récepteur sans OSNMA (jamais vu), bloc de plus de 30 s, OSNMA en initialisation, en attente d'heure, en échec ou désactivé dans le récepteur. Un faux positif ne coupe donc que le satellite en cause, pendant que la condition dure.
- Les messages sans satellite écarté passent sans un octet changé (essai). Un message dont tous les satellites sont écartés est supprimé. Le reste du message est réécrit (en-tête, masques, tableaux par satellite et par cellule) avec un CRC recalculé ; essai : identique octet pour octet à un message fabriqué sans ces satellites, pour les sept niveaux.
- État par chaîne dans `GET /api/osnma` (`blocking` : satellites écartés, compteurs en nombre de copies envoyées).
- Variante (iii), côté hub : sous une alerte d'usurpation ou d'échec, un administrateur ou un opérateur voit une proposition « écarter la base du service » avec un lien vers la fiche de la base, où la mise en pause qui existe déjà se confirme. Jamais automatique.

## États
non_disponible (récepteur sans OSNMA), desactive, initialisation, attente_heure, en_service, echec, inconnu, perime (bloc plus vieux que 30 s).
Alertes : echec, usurpation (satellites rejetés par le récepteur : critique côté hub), non_authentifie (état prolongé).

## Données
Aucune donnée personnelle : seulement l'état, des numéros de satellites et un écart de temps.

## Ce qui n'est pas vérifié
- Le numéro du bloc SBF (4268) et sa disposition viennent de la mémoire / documentation publique, **pas d'un vrai récepteur**. À confirmer sur un mosaic-X5.
- UBX (u-blox) n'offre rien d'équivalent : état « non disponible ».
- La liste des satellites suivis n'est pas recoupée avec les mesures : seuls les masques « authentifiés / rejetés » du récepteur sont utilisés.
- Le trajet Station → hub n'a pas été essayé de bout en bout (le code est compilé, le hub est essayé par ses tests).
- La page Signal des bases n'a pas été comparée à sa référence visuelle (suite Chromium non lancée). La page OSNMA de la Station n'a pas de dessin de référence : elle est composée avec les éléments des pages voisines et n'a pas été comparée à un dessin.
- Blocage : le drapeau « message multiple » du message précédent n'est pas corrigé quand un message d'époque entier est supprimé ; le blocage ne s'évalue que pour une copie qu'on envoie à quelqu'un (une sortie sans client ne montre rien d'écarté) ; la sortie série et les sorties « source NTRIP » sont filtrées par le même code, mais seuls le serveur TCP et la page ont été essayés de bout en bout ; la liste des satellites suivis n'est pas recoupée avec les mesures : un satellite présent dans les mesures mais absent des deux masques est « non authentifié » ; sur un vrai récepteur, rien n'a été essayé (format du bloc SBF non vérifié).
