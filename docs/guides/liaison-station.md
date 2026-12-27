<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Relier la Station à un hub

Dans **Réglages › Appairage**, saisissez le nom complet ou l’adresse IP du hub. Si
l’exploitant vous indique un port, ajoutez-le dans la même case, par exemple
`hub.exemple.fr:9443`. Sans indication, la Station utilise le port 8443.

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
Si les réglages ont changé pendant l’attente, vérifiez-les avant de recommencer.

## Vérifier l’identité

Avec un nom DNS, la Station vérifie l’annonce HTTPS du hub sur le port 443 et la
compare à l’autorité présentée au premier contact. Avec une IP, ou sans annonce
vérifiable, cette première connexion ne permet pas de confirmer l’identité du hub.
Dans les deux cas, la Station mémorise l’autorité pour les connexions suivantes.

Si l’autorité change, la liaison s’arrête. Consultez l’exploitant par un autre
moyen avant de réinitialiser la confiance. Si l’heure de la Station est incorrecte,
laissez-la se synchroniser avant de relancer la demande.

La clé privée est propre au boîtier. Une [restauration](sauvegarde-station.md)
sur un nouveau boîtier demande une nouvelle liaison. Pour reprendre le nom d’une
base existante, faites confirmer le remplacement par l’administrateur du hub.
