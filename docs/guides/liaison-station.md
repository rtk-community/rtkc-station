<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Relier la Station à un hub

Dans **Réglages › Appairage**, saisissez le nom complet ou l’adresse IP du hub. Si
l’exploitant vous indique un port, ajoutez-le dans la même case, par exemple
`hub.exemple.fr:9443`. Une nouvelle adresse sans port utilise 8443. Une ancienne
liaison HTTPS enregistrée sans port garde le port 443 quand vous la refaites.

Choisissez les récepteurs à relier puis cliquez sur **Relier**. Si une liaison existe
déjà, la Station vous demande de confirmer son remplacement. L’administrateur du hub
peut alors accepter la demande. Seuls les anciens hubs exigent encore un code.

Une fois la demande reçue, vous pouvez fermer la page. La Station suit la demande
toutes les trois secondes sur la page et toutes les cinq minutes en arrière-plan.
Elle respecte le délai supplémentaire demandé par un hub occupé. Si elle redémarre
avant l’accord, elle refait la demande sous la même identité. En cas de refus,
la décision reste affichée jusqu’à votre intervention.

Après accord, vérifiez le nom attribué à chaque base. Si le nom proposé était déjà
pris, le hub peut lui ajouter un numéro. La Station enregistre les réglages et reprend
la diffusion après son redémarrage, même si la position n’est pas encore déclarée.

## Quand la liaison attend

Si le hub est injoignable et n’a encore jamais répondu à cette adresse, vérifiez
aussi l’adresse et le port. La Station se relie au port HTTPS des Stations, différent
de celui de la page d’administration du hub.

Si un récepteur est débranché, la demande reprend à son retour. Si la Station
connaît déjà son numéro de série, elle attend jusqu’à trois minutes après l’accord
pour le relire dans une trame RTCM 1033. Un numéro différent arrête la liaison.
Si aucun numéro ne revient, la Station garde le récepteur identifié par sa chaîne.
Le hub reçoit la version du logiciel et le modèle annoncé, sans numéro de série.

Si vous changez les réglages avant l’accord, la Station reprend la demande avec les
nouveaux réglages. Si les réglages changent entre l’accord et l’enregistrement,
la Station préserve vos modifications et demande au hub de retirer la demande.
Vérifiez les réglages avant de relancer la liaison.

**Accès refusé par le hub** signale en rouge les récepteurs concernés. La Station
regroupe les accès à renouveler sur le même hub. Elle fait au plus une demande
automatique par heure. **Abandonner** arrête cette reprise après confirmation.
Choisissez **Relier de nouveau** pour la reprendre vous-même.

Quand vous abandonnez une demande, la Station demande aussi au hub de la retirer.
La page n’attend pas plus de cinq secondes. Elle annonce une demande annulée
seulement si le hub ne la garde pas. Si le hub n’a pas confirmé le retrait, la page
le dit et garde un rappel. La Station réessaie page fermée et après un redémarrage,
jusqu’à la réponse du hub ou pendant sept jours, le temps que la demande expire.
L’administrateur du hub peut aussi la refuser. Une nouvelle demande au même hub la
remplace. La Station ne contacte pas un hub dont l’identité reste à vérifier.

Si le hub avait accepté la demande juste avant votre clic, la liaison se termine et
la page le dit. Retirez-la ensuite dans les réglages si vous n’en voulez plus. Si la
Station ne peut plus terminer cette liaison, elle l’oublie et la page vous invite à
la faire vérifier par l’administrateur du hub.

Une réponse interrompue est retentée. Après une coupure de plus d’une heure,
si le délai de remise a expiré, la Station rouvre la demande une fois avec sa clé.
Si le hub refuse la confirmation après l’enregistrement, la Station redémarre
avec les réglages écrits. Vérifiez la liaison avec l’administrateur du hub.

## Appliquer une position proposée par le hub

Le hub peut proposer une correction de la position déclarée. Si le hub indique son repère
et qu’il diffère de celui de la Station, elle la refuse. Si l’un des deux repères manque, ou
si leurs noms ne permettent pas de conclure, la page le dit et demande de confirmer après
vérification auprès de l’administrateur du hub. Quand un repère manque, un écart de 30 cm au
plus, mesuré avec les stations voisines, s’applique sans cette question. Entre
ITRF2020 et RGF93, l’écart approche un mètre en Europe. Indiquez le repère de votre
position dans **Réglages › Récepteur › Position**.

Un hub qui n’indique pas encore son repère provoque cette question à chaque correction venant
de sa référence. Au-delà de 5 m, aucune correction n’est appliquée : refaites une mesure.

## Recevoir les messages de l’opérateur du hub

Ils s’affichent sur la page. Ils partent aussi par vos alertes (courriel, ntfy, etc.), selon
**Réglages › Station › Alertes envoyées › Niveau envoyé**. D’origine, ce niveau est « Alertes et
pannes » : un message d’information, le cas ordinaire au hub, s’affiche mais ne part pas. Il part
seulement si vous avez choisi « Tout ».

## Vérifier l’identité

Avec un nom DNS, la Station vérifie l’annonce HTTPS du hub sur le port 443 et la
compare à l’autorité présentée au premier contact. Avec une IP, ou sans annonce
vérifiable, cette première connexion ne permet pas de confirmer l’identité du hub.
Dans les deux cas, la Station mémorise l’autorité pour les connexions suivantes.

Si l’autorité change, la liaison s’arrête. Consultez l’exploitant par un autre
moyen avant de réinitialiser la confiance. Si l’heure de la Station est incorrecte,
la demande attend que la Station se synchronise et reprend automatiquement. Sur un
réseau sans serveur de temps, elle essaie quand même après cinq minutes si la date
paraît juste. Le hub refuse une heure décalée de plus de deux minutes.

La clé privée est propre au boîtier. Si elle manque ou devient illisible, la
demande s’arrête et les liaisons enregistrées restent en place. Vérifiez les
droits du fichier avant de relancer la demande depuis la page. Une [restauration](sauvegarde-station.md)
sur un nouveau boîtier demande une nouvelle liaison. Pour reprendre le nom d’une
base existante, faites confirmer le remplacement par l’administrateur du hub.

## Enregistrement sur la Station

Quand la télémétrie est active et que le hub annonce la fonction dans `/api/v1/meta`, sa fiche de base
indique si la Station enregistre, attend des mesures ou a désactivé l’enregistrement. En cas de pause
involontaire, vérifiez la cause indiquée et la place libre du disque, si la Station a pu la mesurer.
Une sortie en pause reste signalée même si une autre enregistre. La reprise ou un arrêt volontaire
lève l’alerte au prochain relevé. L’absence de renseignement ne garantit pas que la Station écrit.
Aucun nom de disque ni chemin de fichier n’est envoyé dans ce relevé.

## État d'un enregistrement qui s'arrête (`stopping`, lu dans `/api/status`)

Dans `/api/status` de la Station, une sortie d'enregistrement (RINEX ou RTCM brut) arrêtée porte
`stopping` tant que l'arrêt n'est pas fini. Le champ est absent le reste du temps.

| `stopping` | Sens |
|---|---|
| `file` | le fichier en cours se ferme et se publie |
| `clock` | la Station attend que son heure soit sûre pour publier les dernières mesures |
| `space` | la place manque : les dernières mesures sont gardées sur le disque, pas encore publiées |
| `error` | le disque refuse l'écriture pour une autre raison : les mesures sont gardées, pas encore publiées |

La Station réessaie seule. Le détail de cette fermeture reste sur la Station. Un lecteur traite une valeur
qu'il ne connaît pas comme un arrêt encore en cours.
