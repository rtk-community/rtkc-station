# Appairage en lot — Station et Hub

## Périmètre actuel 0117

Le propriétaire a choisi des invitations individuelles à usage unique installées
avec chaque Station, pour un parc dépassant 1 000 stations. Cette tranche fournit
la **préparation côté Hub**, pas encore l’activation automatique ni son interface.

- `POST /api/v1/station-invitations` : administrateur et MFA selon la politique
  existante ; un identifiant de lot et 1 à 100 invitations par transaction.
- Chaque entrée porte `id`, `station_id`, `mountpoint`, `secret_sha256`, `scopes`,
  `expires_at`. Le point de montage doit déjà exister. Expiration maximale : sept
  jours. Le futur outil de préparation génère un secret aléatoire individuel de
  32 octets, garde ce secret dans le fichier destiné à la Station et transmet
  uniquement son empreinte au Hub. Le Hub ne peut pas prouver l’entropie d’un
  secret fourni par un administrateur ; l’outil officiel doit l’assurer.
- Les empreintes sont uniques dans toute la table : aucun secret commun au parc.
- Un lot répété avec le même contenu ne crée aucun doublon ; modifier le contenu
  en conservant son identifiant est refusé. Cette reprise est possible pendant
  la validité des invitations. Un lot invalide est intégralement annulé.
- `GET /api/v1/station-invitations?after=<id>&limit=100` : pagination par identifiant,
  100 résultats au plus ; aucune empreinte ni valeur secrète dans la réponse.
- `DELETE /api/v1/station-invitations/<id>` : annule une invitation inutilisée,
  avec audit atomique et répétition sans effet supplémentaire. Une invitation
  consommée exige la gestion séparée du jeton actif ; elle ne sert pas à couper
  silencieusement l’accès correspondant.

La durée et le résultat du banc de préparation sont des preuves sur PC local,
non une capacité opérationnelle certifiée pour 1 000 connexions simultanées.
Les états et champs de reçu réservés à l’activation ne sont pas exposés par
une route d’activation dans cette tranche.

## Suite requise

Fichier d’invitation privé avec autorité TLS épinglée, activation par la Station,
preuve de possession, persistance de reprise, remise et confirmation du jeton,
expiration du reçu, renouvellement contrôlé, interface de gestion FR/EN et banc
concurrent avec interruptions. Réutiliser le protocole d’appairage existant et
le mécanisme transactionnel de jetons ; ne pas créer un second système d’accès.

## English

Patch0117 provides bounded administrative provisioning, not automatic enrollment.
Each transaction accepts at most100 individually hashed invitations for existing
mountpoints, with an expiry within seven days. Replaying the same valid batch is
idempotent; a changed payload or any invalid entry rejects the transaction.
Listing uses keyset pagination with at most100 records and exposes no secrets or
secret hashes. Revocation of an unused invitation is independently audited and
idempotent; active access is managed separately. The provisioning client must
create unique cryptographically random32-byte secrets. Hub validation cannot
prove entropy of administrator-supplied hashes. Automatic enrollment, pinned TLS,
crash recovery, credential confirmation and lifecycle UI remain required work.

## Activation Hub 0118

`POST /api/v1/station-enrollment/<id>` exige HTTPS, un corps contenant `secret`
(base64 de32 octets) et `station_pub`, ainsi que la signature de requête du
protocole d’appairage v1 (méthode, chemin, heure, empreinte du corps). La Station
doit déjà posséder l’autorité TLS de son fichier d’invitation : aucun secret
d’invitation ne doit être envoyé lors d’une découverte TLS non vérifiée.

La première activation verrouille l’invitation, émet un jeton avec les portées
prévues pour son seul point de montage et lie la reprise à la clé présentée.
Le jeton actif dure90 jours ; la durée de l’invitation est indépendante. Les
répétitions avec cette même clé retrouvent le même reçu pendant10 minutes,
sans second jeton. Seize activations sont traitées au plus en parallèle ;
l’excédent reçoit une erreur de quota avec délai de reprise.

`POST /api/v1/station-enrollment/<id>/confirm` est signé par la même clé après
enregistrement durable côté Station. Il efface le jeton de livraison en clair
et accepte une répétition de confirmation. La tâche périodique efface aussi
les reçus expirés. Elle ne révoque pas automatiquement un accès potentiellement
déjà installé : cet accès reste visible par son identifiant pour l’opérateur.

Une nouvelle invitation pour la même Station remplace une invitation réclamée
mais non confirmée dont le reçu est terminé. Tant que ce reçu est valable,
la création répond 409. L'ancien accès n'est pas révoqué.
Une panne de base de données peut retarder cet effacement ; aucune garantie
d’effacement en temps réel ou après restauration de sauvegarde n’est donnée.

Les83 contrôles du banc local couvrent notamment huit activations concurrentes
d’une même invitation, le refus d’une autre clé, la confirmation répétée et
l’expiration sans nouvelle requête. Ils incluent les contrôles de préparation
de1001 invitations. Ce n’est pas un essai de1001 activations simultanées. Le
client automatique Station, sa reprise durable et l’interface restent à compléter.

EN: HTTPS enrollment uses the existing signed-request proof and a unique32-byte
invitation secret. The first claim binds the receipt to the Station public key
and transactionally issues one90-day scoped token. Same-key retries recover that
receipt for10 minutes; confirmation erases it and is idempotent. A periodic job
erases expired receipts without revoking potentially installed access. Admission
is bounded to16 active requests. The Station must pin the invitation CA before
sending its secret. Automatic Station integration and UI remain pending.

## Client Station 0119 — installation initiale hors service

`rtkc-station --config station.toml --enroll-invitation invitation.json`
(également disponible dans Master) effectue une tentative bornée d’installation
initiale avant démarrage du service. Le fichier privé0600, appartenant au compte
exécutant Station, contient `id`, `station_id`, `pipeline`, `mountpoint`, `url`,
`ca_pem`, `secret`. L’URL est numérique et HTTPS ; l’AC est épinglée avant tout
envoi du secret. Aucun récepteur n’est interrogé et aucun flux n’est démarré par
cette commande. Une liaison déjà présente est refusée avant consommation.

Le journal privé `secrets/enrollment-<id>.json` est créé avant le premier appel.
Il lie la clé de preuve, l’invitation et l’état initial de la configuration. Le
reçu est enregistré avant l’installation atomique de la liaison. Une reprise
après perte de confirmation reconnaît la liaison déjà installée et confirme
sans la remplacer ni émettre un autre jeton. Répéter la commande après succès
ne modifie pas la configuration. Un journal remplacé ou une configuration
modifiée avant activation est refusé. L’invitation et le journal ne doivent pas
être copiés dans des rapports publics. Le journal et ses sauvegardes privées
conservent des secrets de reprise : aucune promesse de purge locale n’est faite.

Après expiration du reçu sans confirmation, l’accès peut déjà être installé :
une erreur n’autorise ni nouvel appairage implicite ni révocation automatique.
L’opérateur doit alors vérifier l’état avant renouvellement. La commande ne
recharge pas un service actif ; le raccord automatique à l’installation et
le gestionnaire graphique restent à compléter. La restauration complète du
stockage local et les coupures électriques matérielles restent hors preuve.

EN: `--enroll-invitation` performs one bounded initial enrollment attempt before
service startup. It requires a private owned invitation file, numeric HTTPS
endpoint and pinned CA. It persists its proof key before networking and its
receipt before installing configuration. Retrying after a lost confirmation
recognizes the installed binding and does not create a second token. Existing
bindings are never implicitly replaced. Private journals and backups retain
recovery secrets. This CLI does not reload a live service; deployment automation
and graphical lifecycle management still require integration.

## Préparation hors ligne des lots 0120

Le programme `tools/station/prepare_invitations.py` génère les secrets sur le
poste de préparation, sans réseau. Exécuter sous Linux/WSL avec un répertoire
parent de confiance et un stockage qui applique réellement les permissions
Unix (par exemple le dossier personnel Linux, pas un partage Windows ouvert).
L’inventaire JSON est une liste d’objets `station_id`, `pipeline`, `mountpoint`
et, facultativement, `scopes`. La portée par défaut est `status:read` seulement.
Les points de montage doivent déjà exister dans le Hub.

```sh
python3 tools/station/prepare_invitations.py --inventory inventory.json \
  --url https://127.0.0.1:8443 --ca hub-ca.pem --output "$HOME/private-enrollment" --hours 24
```

Remplacer l’adresse de démonstration par l’adresse numérique HTTPS du Hub lors
de la préparation réelle. Importer les fichiers `batch-*.json` dans le Hub :
ils contiennent des empreintes, jamais les secrets d’invitation. Après succès,
installer uniquement le fichier `<station_id>.invitation.json` correspondant
sur chaque Station. Ne jamais publier ou inclure ce dossier privé dans un ZIP
de développement. `complete.json` contient le manifeste SHA256 et marque la
fin de génération ; un dossier incomplet est à conserver pour examen, jamais
à distribuer. Le programme refuse de réutiliser un dossier existant. Il ne
transfère ni n’enregistre lui-même les lots sur le Hub.

Limites : 10 000 stations par génération, lots de 100 au plus, expiration de
1 à 168 heures. Les sept tests locaux incluent 1 001 invitations distinctes,
les empreintes correspondantes, les permissions, les liens symboliques, les
entrées invalides et une interruption. Ils ne représentent pas 1 001 clients
connectés. La protection contre un administrateur du poste ou la restauration
d’une sauvegarde n’est pas garantie.

EN: The offline standard-library Python tool creates one random 32-byte secret
per Station and public hash-only Hub batches (up to 100 entries). Run it on
Linux/WSL in a trusted parent on a filesystem enforcing owned 0700/0600 modes.
Register batches first, then distribute only each Station’s own invitation.
The complete marker includes SHA256 checksums; never distribute partial output
or publish the private directory. Existing output is never overwritten. There
is no network transfer in this tool. Tests cover 1,001 generated invitations,
not 1,001 simultaneous clients. Default scope is status:read only.

## Interface des invitations 0121

Dans Bases › Appairages, les administrateurs peuvent importer les fichiers
publics de lots. Toute la sélection est validée avant le premier envoi ; les
fichiers privés, champs inconnus et doublons sont refusés. Les lots sont envoyés
un par un. Une interruption conserve le décompte des lots confirmés ; reprendre
avec les mêmes fichiers réutilise les identifiants idempotents du Hub. Une réponse
perdue peut donc nécessiter cette reprise même si le Hub a déjà enregistré le lot.
Chaque lot est atomique ; une sélection de plusieurs lots ne l’est pas.

La liste est paginée par 100 et présente l’état, l’échéance et l’accès associé.
Révoquer une invitation non utilisée ne révoque pas un jeton déjà créé : le lien
vers la fiche de la base donne accès au gestionnaire des jetons existant. Les
opérateurs consultent ; l’import et la révocation d’invitations sont réservés aux
administrateurs, avec le contrôle de double authentification du Hub. Aucun secret
n’est affiché dans cette liste. Les vingt contrôles JS utilisent les vraies
fonctions de rendu et des substituts DOM/API ; ils ne sont pas une validation
visuelle dans un navigateur ni un essai de charge du serveur.

EN: Bases › Pairing supports sequential public-batch import for administrators,
strict whole-selection validation before sending, and resumable idempotent batch
IDs. Multi-batch imports are not one transaction. The cursor-paginated list shows
invitation state and links to the existing base access manager. Revoking an
invitation does not revoke an already issued access token. Existing server roles
and MFA apply. Twenty JavaScript checks cover parsing, import failures, navigation,
pagination and escaped rendering with DOM/API substitutes, not a browser/load test.

## Reprises bornées à l’installation 0122

L’option `--enroll-attempts 1..6` (défaut 1) accompagne exclusivement
`--enroll-invitation`. Elle réutilise l’invitation et son journal, sans nouveau
secret ni nouvelle identité à chaque essai. Seules les erreurs de connexion,
délai, lecture du corps HTTP, HTTP 429 et HTTP 5xx sont réessayées. Les erreurs
de fichier, configuration, identité ou refus HTTP 4xx définitif arrêtent la
commande. Un intervalle aléatoire de 10 à 30 secondes, choisi par lancement,
répartit les reprises du parc. Les requêtes restent bornées à 10 secondes.
Aucun service ni flux n’est lancé par cette commande, même après succès.

Les modèles facultatifs `deploy/station/rtkc-station-enrollment.service`
et `enrollment-required.conf` permettent de placer cette étape avant Station
sur une installation neuve : remplacer `@BIN@` par l’édition installée, placer
l’unité dans systemd et le second fichier dans les drop-ins du service Station.
Cette préparation est réservée à une future installation autorisée ; aucun
installateur actuel ne l’active implicitement. L’invitation doit appartenir au
compte rtkc avec les droits 0600. Un échec de l’étape empêche le démarrage
du service dépendant. Pas de redémarrage en boucle : six essais au plus par
activation, limite systemd de 300 secondes. Après échec, l’opérateur vérifie
l’état avant de relancer explicitement l’étape. Un redémarrage de machine peut
rejouer une étape déjà confirmée, qui reste idempotente. Ces modèles systemd
ne constituent pas une qualification matérielle ni une autorisation de les
installer sur une Station active.

EN: Optional --enroll-attempts (1..6, default 1) retries only transient transport,
HTTP 429 and server errors, reusing the same private journal. Local validation
and permanent refusal stop immediately. A per-invocation random 10–30 second
delay spreads retries. Optional oneshot systemd templates order this step before
Station on a new installation and block startup on failure; they are not enabled
by default. Six attempts and a 300-second systemd timeout bound each activation.
No receiver or stream is started by enrollment. Service templates still need
platform validation; local tests do not qualify deployment hardware.

La liaison individuelle du [contrat 20](20-appairage.md) conserve la même autorité.
Elle ne consomme aucune invitation. Les lots restent associés à leurs Stations et à
leurs bases respectives, avec une activation individuelle à usage unique.

## Nom DNS commun pour les sites Hub (0125)

La demande de bascule mondiale modifie la restriction historique « IP numérique » :
Station et le générateur d’invitations acceptent aussi un nom DNS complet en HTTPS.
L’AC privée reste obligatoire et le certificat du Hub doit couvrir ce nom DNS.
Les deux sites doivent présenter l’identité TLS prévue ; changer une adresse DNS
ne change pas l’autorité de confiance. Aucun certificat invalide n’est accepté,
aucune AC système implicite n’est ajoutée, les redirections restent interdites.
HTTP reste limité à une adresse IP de boucle locale pour les essais. Le client
API ignore également les mandataires implicites de l’environnement.

L’opérateur prépare les invitations avec le nom commun, puis le contrôleur Hub
publiera l’adresse du site actif après admission et isolement. Le pilote DNS reste
à raccorder au fournisseur choisi : cette modification de validation d’URL ne
change aucun enregistrement DNS. La résolution et les caches des clients peuvent
retarder la reconnexion ; les 35,59 secondes du banc PostgreSQL local ne sont pas
une garantie de délai pour les Stations/rovers distants. Les flux NTRIP existants
ne sont pas modifiés par cette évolution de l’API Station.

EN: Worldwide Hub failover requires a stable DNS name. Station and the invitation
generator now accept a complete DNS hostname over HTTPS as well as numeric IPs.
The explicitly supplied CA and TLS hostname verification remain mandatory; no
implicit system roots, redirects or environment proxy are allowed. HTTP is still
numeric loopback only. This patch does not update DNS records. Provider integration,
WAN routing and client-cache/reconnection timing remain to be qualified separately.

## Renouvellement des accès actifs Station (0131)

Le renouvellement manuel depuis Réglages conserve maintenant chaque jeton et
chaque AC dans un nouveau fichier privé. La configuration choisit ces fichiers
uniquement lors de son commit ; un échec ou une modification concurrente ne
remplace plus la clé encore référencée par l'ancienne liaison. Les sauvegardes
restent cohérentes avec leurs fichiers, y compris après suppression/recréation
d'une liaison. Ces fichiers privés peuvent contenir des clés anciennes : pas de
purge automatique prétendue ni de réactivation d'une clé révoquée côté Hub.

L'essai intégré optionnel PAIRING_TEST_ACTIVE_RENEWAL=1 du banc0112 fait tourner
les vrais binaires Station/Hub et PostgreSQL sur boucle locale TLS. Il couvre
rotation opérateur, installation Station, sortie76/redémarrage, lecture réelle
des générations avec la nouvelle clé, révocation de l'ancienne puis refus401
observé par Station après révocation de la nouvelle.57contrôles passent. Le
premier essai attendait20s alors que l'absence de QC demande un recul30s : délai
du banc corrigé à45s, sans changer les cadences ni les décisions du produit.

EN: Manual active-access renewal writes fresh private token/CA files and commits
only their references, preserving previous binding and backup credentials on
failure. Old private files are retained, not claimed purged. The optional local
Station/Hub/PostgreSQL TLS lifecycle probe passes57checks, including actual
Station reads after renewal and401 after revocation. The fixture wait respects
the existing30-second no-observation backoff; product timing was unchanged.
