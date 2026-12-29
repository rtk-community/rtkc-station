// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », sous-onglet « Mises à jour ». Design : dessin systeme-maj.html
// (generateur/subpages.py sys_maj). Sources : /api/vigie/maj (offre du hub : version, notes, fenêtre ; état ; préférences),
// /api/update (version en service, bascule en attente), /api/vigie/maj (historique, propre au C), /api/system/os (système
// d'exploitation). Une version proposée par le hub (contrat 17 : signature vérifiée, installation A/B, contrôle
// au démarrage) s'installe dans la fenêtre que le hub a fixée, avec l'accord de la Station (propre
// au C) : « Installer la … » et « Programmer cette nuit à … » donnent cet accord (POST /api/vigie/maj), le canal,
// l'installation automatique et le créneau de nuit sont les préférences de la Station (POST /api/vigie/settings,
// vigie.json) ; offre, état et préférences viennent de GET /api/vigie/maj. Fonctions de l'ancien écran (system.js) après
// <!-- vigie:ajouts --> : installer depuis un fichier (manifeste signé, empreinte), système d'exploitation (actualiser,
// mettre à jour, progression).
/* global Vigie, VigieSys */
(function () {
  "use strict";
  var S = VigieSys, esc = S.esc, nb = S.nb;
  var MANIFESTE_MAX = 6000; // octets (en-tête x-update-manifest, comme l'ancien écran)

  var T = {
    fr: {
      h1: "Mises à jour", intro: "Les nouvelles versions arrivent par le hub ; une version peut aussi s'installer depuis un fichier.",
      dispo: function (v) { return "Version " + v + " disponible"; }, publiee: function (d) { return "jusqu'au " + d; },
      installer: function (v) { return "Installer la " + v; }, programmer: "Programmer l'installation",
      parHub: function (a, b) { return "La Station l'installe d'elle-même dans la fenêtre fixée par le hub" + (a ? ", du " + a : "") + (b ? " au " + b : "") + ". Le lanceur contrôle les démarrages sans confirmation."; },
      aucune: "Aucune mise à jour proposée", aucuneMeta: function (v) { return "version en service " + v; },
      aucuneTexte: function (hub) { return hub ? "Le hub ne propose aucune version nouvelle pour cette Station." : "Aucun hub n'est réglé : une version s'installe depuis un fichier (plus bas)."; },
      enAttente: function (v) { return "La version " + v + " attend sa confirmation automatique. Voir les conditions de retour à la version précédente."; },
      retourTitre: "Retour à la version précédente",
      retourLimite: "Vigie ne permet pas de rétablir manuellement une ancienne version du programme.",
      retourInconnu: "État du programme indisponible.",
      retourAttente: "La mise à jour attend sa confirmation automatique.",
      retourCalme: "Aucune mise à jour en attente de confirmation signalée.",
      retourSignale: "Le lanceur a signalé un retour arrière.",
      retourCible: "La Station indique un autre programme à l’emplacement précédent, sans vérifier s’il peut démarrer.",
      retourIdentique: "Les deux emplacements désignent le même programme.",
      retourSansCible: "Aucun programme précédent signalé.",
      retourAuto: "Tant que la mise à jour A/B reste sans confirmation, le lanceur vérifie les limites à chaque démarrage. Par défaut, au quatrième démarrage ou si plus de 15 minutes se sont écoulées depuis la bascule, il reprend la version précédente si elle est utilisable, sinon le programme installé sur la machine.",
      retourPaquet: "Si la mise à jour a utilisé mettre-a-jour.sh, un administrateur peut utiliser le script retour-arriere.sh de la sauvegarde correspondante sur la machine. Par défaut, les réglages actuels sont conservés.",
      reglages: "Réglages des mises à jour", canal: "Canal", stable: "Stable", essai: "Essai", canalDefaut: "Par défaut",
      auto: "Installer automatiquement (offres du hub)", creneau: "Créneau de nuit",
      autos: [["jamais", "jamais"], ["correctifs", "les correctifs (même version x.y)"], ["toutes", "toutes les versions"]],
      creneaux: [["", "dès l'ouverture par le hub"], ["01:00", "01:00"], ["03:00", "03:00"], ["05:00", "05:00"]],
      reglagesNote: "Stable : une version d'essai (2.9.0-rc.1) attend votre accord ; Essai : elle s'installe comme les autres. Par défaut, la Station suit le canal proposé par le hub. Les versions restent toujours dans la fenêtre fixée par le hub.",
      enregistre: "Réglage enregistré.", refusReglage: "Réglage refusé",
      programmerA: function (h) { return "Programmer cette nuit à " + h; },
      etats: { waiting: "En attente", planned: "Fenêtre du hub pas encore ouverte", downloading: "Téléchargement en cours", applied: "Installée, redémarrage",
        failed: "Échec", skipped: "Ignorée", window_passed: "Fenêtre du hub passée", rolled_back: "Revenue à la version d'avant", confirmed: "Confirmée",
        disabled: "Mises à jour par le hub désactivées", idle: "Rien en cours", unavailable: "Non disponible" },
      etatLigne: function (e, r) { return "État : " + e + (r ? " — " + r : "") + "."; },
      accordMaintenant: "Installation demandée : la Station la lance au prochain passage (30 s au plus), si la fenêtre du hub est ouverte.",
      accordProgramme: function (h) { return "Installation programmée cette nuit à " + h + " (heure de la Station), si la fenêtre du hub est ouverte."; },
      annulerAccord: "Retirer l'accord", accordDonne: "Accord enregistré", accordRetire: "Accord retiré",
      confInstaller: function (v) { return ["Installer la " + v + " ?", "La Station vérifie la signature, installe la version à côté de celle en service, puis redémarre. La diffusion sera interrompue. En l’absence de confirmation automatique, le lanceur peut revenir à la version précédente au démarrage."]; },
      confProgrammer: function (v, h) { return ["Programmer la " + v + " à " + h + " ?", "La Station l'installera cette nuit à " + h + " (heure de la Station), dans la fenêtre fixée par le hub, avec la même vérification et le même retour arrière."]; },
      sansCle: "La clé du hub manque pour vérifier cette offre.",
      historique: "Historique", cols: ["Date", "Version", "Comment", "Résultat"], reussie: "Réussie", annulee: "Annulée",
      parFichier: "Envoyée depuis un fichier", parLeHub: function (id) { return "Reçue du hub" + (id ? " (n° " + id + ")" : ""); },
      retour: function (r) { return "Retour à la version d'avant" + (r ? " : " + r : ""); }, illisible: "marqueur illisible",
      histInconnu: "Le journal des mises à jour ne se lit pas.",
      partielle: "liste partielle",
      fichierQ: "Installer cette mise à jour ?",
      fichierX: function (f, m) { return "La Station vérifiera " + f + " avec le manifeste " + m + ". Si la mise à jour est acceptée, elle redémarrera et la diffusion sera temporairement interrompue."; },
      fichier: "Installer depuis un fichier", fichierMeta: "manifeste signé",
      fichierTexte: "Le programme ou son archive, avec le manifeste signé de la publication. La Station vérifie la signature, l’empreinte, l’architecture et l’édition avant la bascule A/B.",
      fFichier: "Fichier de la publication", fManifeste: "Manifeste signé", fSha: "SHA-256 publié (conseillé)", envoyer: "Envoyer et installer",
      manqueFichier: "Choisissez le fichier de la publication.", manqueManifeste: "Manifeste signé requis (6 000 octets au plus).",
      envoi: function (n, t) { return "Envoi et vérification de " + n + " (" + t + ")…"; },
      installee: "Version installée", installeeTexte: function (v) { return "Version " + v + " installée. La Station redémarre. La confirmation automatique peut intervenir au plus tôt après une minute."; },
      tropGros: "Envoi refusé : fichier trop volumineux, ou session terminée (connectez-vous de nouveau).",
      refus: "Installation refusée",
      os: "Système d'exploitation", osMeta: function (n) { return n + " paquet" + (n > 1 ? "s" : "") + " en attente"; }, osAJour: "à jour",
      osListe: function (d) { return "Liste des paquets du " + d + "."; }, osAbsent: "Service système absent : relancez install.sh pour l'installer ; sinon, sur la machine : sudo apt update && sudo apt full-upgrade.",
      actualiser: "Actualiser la liste", mettreOs: "Mettre à jour le système", osEnCours: function (p, a, s) { return Math.round(p) + " % · " + (a === "upgrade" ? "mise à jour du système" : "actualisation de la liste") + (s ? " · " + s : ""); },
      osFait: function (a, d, r) { return (a === "upgrade" ? "Système mis à jour" : "Liste des paquets actualisée") + " le " + d + "." + (r ? " Redémarrez la machine pour en profiter (Arrêt et redémarrage)." : ""); },
      osEchec: function (s, d) { if (s === "place") { return "Pas assez de place le " + d + " : rien n'a été mis à jour. Il doit rester 300 Mo après la mise à jour. Libérez de la place, puis réessayez."; } return "Échec (" + s + ") le " + d + ". La Station continue ; réessayez plus tard."; },
      osConfirm: { refresh: ["Actualiser la liste des paquets ?", "La Station continue de diffuser pendant ce temps."],
        upgrade: ["Mettre à jour le système d'exploitation ?", "De quelques minutes à une demi-heure ; ne coupez pas l'alimentation pendant ce temps. La Station continue de diffuser."] },
      osLance: "Demande envoyée", osProg: "Avancement de la mise à jour du système", nonDispo: "non disponible"
    },
    en: {
      h1: "Updates", intro: "New versions come through the hub; a version can also be installed from a file.",
      dispo: function (v) { return "Version " + v + " available"; }, publiee: function (d) { return "until " + d; },
      installer: function (v) { return "Install " + v; }, programmer: "Schedule the installation",
      parHub: function (a, b) { return "The Station installs it on its own within the window set by the hub" + (a ? ", from " + a : "") + (b ? " to " + b : "") + ". The launcher checks unconfirmed updates at startup."; },
      aucune: "No update offered", aucuneMeta: function (v) { return "running version " + v; },
      aucuneTexte: function (hub) { return hub ? "The hub offers no new version for this Station." : "No hub is set: a version is installed from a file (below)."; },
      enAttente: function (v) { return "Version " + v + " is awaiting automatic confirmation. See the conditions for reverting to the previous version."; },
      retourTitre: "Reverting to the previous version",
      retourLimite: "Vigie cannot manually restore an earlier version of the program.",
      retourInconnu: "Program status unavailable.",
      retourAttente: "The update is awaiting automatic confirmation.",
      retourCalme: "No update reported as awaiting confirmation.",
      retourSignale: "The launcher reported a rollback.",
      retourCible: "The previous slot points to a different program. Its ability to start has not been verified.",
      retourIdentique: "Both slots point to the same program.",
      retourSansCible: "No previous program reported.",
      retourAuto: "While an A/B update is unconfirmed, the launcher checks the limits at each startup. By default, on the fourth startup or if more than 15 minutes have passed since the switch, it reverts to the previous version if usable, otherwise to the program installed on the machine.",
      retourPaquet: "If the update used mettre-a-jour.sh, an administrator can use retour-arriere.sh from the corresponding backup on the machine. By default, the current settings are kept.",
      reglages: "Update settings", canal: "Channel", stable: "Stable", essai: "Test", canalDefaut: "Default",
      auto: "Install automatically (hub offers)", creneau: "Night slot",
      autos: [["jamais", "never"], ["correctifs", "fixes (same x.y version)"], ["toutes", "all versions"]],
      creneaux: [["", "as soon as the hub opens it"], ["01:00", "01:00"], ["03:00", "03:00"], ["05:00", "05:00"]],
      reglagesNote: "Stable: a test version (2.9.0-rc.1) waits for your approval; Test: it installs like the others. By default, the Station follows the channel offered by the hub. Versions always stay within the window set by the hub.",
      enregistre: "Setting saved.", refusReglage: "Setting refused",
      programmerA: function (h) { return "Schedule tonight at " + h; },
      etats: { waiting: "Waiting", planned: "Hub window not open yet", downloading: "Downloading", applied: "Installed, restarting",
        failed: "Failed", skipped: "Skipped", window_passed: "Hub window passed", rolled_back: "Back to the previous version", confirmed: "Confirmed",
        disabled: "Updates through the hub disabled", idle: "Nothing in progress", unavailable: "Not available" },
      etatLigne: function (e, r) { return "State: " + e + (r ? " — " + r : "") + "."; },
      accordMaintenant: "Installation requested: the Station starts it at its next check (30 s at most), if the hub window is open.",
      accordProgramme: function (h) { return "Installation scheduled tonight at " + h + " (Station time), if the hub window is open."; },
      annulerAccord: "Withdraw approval", accordDonne: "Approval saved", accordRetire: "Approval withdrawn",
      confInstaller: function (v) { return ["Install " + v + "?", "The Station checks the signature, installs the version next to the running one, then restarts. Broadcasting will be interrupted. Without automatic confirmation, the launcher may revert to the previous version at startup."]; },
      confProgrammer: function (v, h) { return ["Schedule " + v + " at " + h + "?", "The Station will install it tonight at " + h + " (Station time), within the window set by the hub, with the same check and the same roll-back."]; },
      sansCle: "Hub key missing. The hub offer cannot be checked.",
      historique: "History", cols: ["Date", "Version", "How", "Result"], reussie: "Succeeded", annulee: "Cancelled",
      parFichier: "Uploaded from a file", parLeHub: function (id) { return "Received from the hub" + (id ? " (no. " + id + ")" : ""); },
      retour: function (r) { return "Back to the previous version" + (r ? ": " + r : ""); }, illisible: "unreadable marker",
      histInconnu: "The update log cannot be read.",
      partielle: "partial list",
      fichierQ: "Install this update?",
      fichierX: function (f, m) { return "The Station will check " + f + " against the manifest " + m + ". If the update is accepted, the Station will restart and broadcasting will pause briefly."; },
      fichier: "Install from a file", fichierMeta: "signed manifest",
      fichierTexte: "The program or its archive, with the signed release manifest. The Station checks the signature, checksum, architecture and edition before switching A/B slots.",
      fFichier: "Release file", fManifeste: "Signed manifest", fSha: "Published SHA-256 (advised)", envoyer: "Upload and install",
      manqueFichier: "Choose the release file.", manqueManifeste: "Signed manifest required (6,000 bytes at most).",
      envoi: function (n, t) { return "Uploading and checking " + n + " (" + t + ")…"; },
      installee: "Version installed", installeeTexte: function (v) { return "Version " + v + " installed. The Station is restarting. Automatic confirmation takes at least one minute."; },
      tropGros: "Upload refused: file too large, or session ended (sign in again).",
      refus: "Installation refused",
      os: "Operating system", osMeta: function (n) { return n + " package" + (n > 1 ? "s" : "") + " waiting"; }, osAJour: "up to date",
      osListe: function (d) { return "Package list of " + d + "."; }, osAbsent: "System service missing: run install.sh again to install it; otherwise, on the machine: sudo apt update && sudo apt full-upgrade.",
      actualiser: "Refresh the list", mettreOs: "Update the system", osEnCours: function (p, a, s) { return Math.round(p) + " % · " + (a === "upgrade" ? "system update" : "list refresh") + (s ? " · " + s : ""); },
      osFait: function (a, d, r) { return (a === "upgrade" ? "System updated" : "Package list refreshed") + " on " + d + "." + (r ? " Restart the machine to use it (Shutdown and restart)." : ""); },
      osEchec: function (s, d) { if (s === "place") { return "Not enough space on " + d + ": nothing was updated. 300 MB must remain after the update. Free up space, then try again."; } return "Failed (" + s + ") on " + d + ". The Station goes on; try again later."; },
      osConfirm: { refresh: ["Refresh the package list?", "The Station keeps broadcasting meanwhile."],
        upgrade: ["Update the operating system?", "From a few minutes to half an hour; do not cut the power meanwhile. The Station keeps broadcasting."] },
      osLance: "Request sent", osProg: "System update progress", nonDispo: "not available"
    }
  };

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/update"), lire(api, "/api/vigie/maj"), lire(api, "/api/system/os"), lire(api, "/api/update/online"),
      lire(api, "/api/system"), lire(api, "/api/monitor"), lire(api, "/api/backup")])
      .then(function (r) { return { upd: r[0], hist: r[1], os: r[2], online: r[3], sys: r[4], mon: r[5], bak: r[6] }; });
  }

  function creneauDe(prefs) { return prefs && prefs.maj_creneau ? prefs.maj_creneau : "03:00"; }
  function offre(lg, d) {
    var t = T[lg], p = d.page, h = p.hist || {}, rel = h.offer, et = h.state || {}, prefs = h.prefs || {};
    var ver = (p.upd && p.upd.version) || (d.status && d.status.version) || "—";
    var attente = p.upd && p.upd.pending && p.upd.pending.version ? '<p style="margin:0 0 16px;font-size:14px;line-height:1.7;color:var(--ink2)">' + esc(t.enAttente(p.upd.pending.version)) + "</p>" : "";
    if (!rel || !rel.version) {
      return S.card("down", t.aucune, t.aucuneMeta(ver), attente + '<p style="margin:0;font-size:14px;line-height:1.7;color:var(--ink2)">' + esc(t.aucuneTexte(nb(h.hubs) > 0)) + "</p>", "c7");
    }
    var nb4 = S.utc(rel.not_before_utc), na4 = S.utc(rel.not_after_utc);
    var a = nb4 !== null ? S.date(nb4, lg) : "", b = na4 !== null ? S.date(na4, lg) : "";
    // Notes de version : une ligne par phrase (texte du hub).
    var notes = String(rel.notes || "").split(/(?<=[.!?])\s+|\n+/).map(function (x) { return x.trim(); }).filter(Boolean);
    var ul = notes.length ? '<ul style="margin:0 0 16px;padding-left:20px;font-size:14px;line-height:1.7;color:var(--ink2)">\n' + notes.map(function (x) { return "<li>" + esc(x.charAt(0).toUpperCase() + x.slice(1)) + "</li>"; }).join("") + "</ul>\n" : "";
    var acc = prefs.maj_accord && prefs.maj_accord.update_id === rel.update_id ? prefs.maj_accord : null;
    var sansCle = et.state === "disabled";
    var off = sansCle ? ' disabled title="' + esc(t.sansCle) + '"' : "";
    var cr = creneauDe(prefs);
    var boutons = '<div style="display:flex;gap:10px;flex-wrap:wrap">' + S.btn(t.installer(rel.version), "down", "solid", "var(--G)", ' data-maj="installer" data-id="' + esc(rel.update_id) + '" data-version="' + esc(rel.version) + '"' + off) +
      S.btn(t.programmerA(cr), "clock", "ghost", null, ' data-maj="programmer" data-id="' + esc(rel.update_id) + '" data-version="' + esc(rel.version) + '" data-creneau="' + esc(cr) + '"' + off) + "</div>\n";
    var lignes = '<p style="margin:12px 0 0;font-size:12.5px;color:var(--mut)">' + esc(t.aucuneMeta(ver) + " · " + t.parHub(a, b)) + "</p>";
    if (sansCle) { lignes += '<p style="margin:8px 0 0;font-size:12.5px;color:var(--mut)">' + esc(t.sansCle) + "</p>"; }
    if (acc) {
      lignes += '<div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center;margin-top:12px"><p role="status" style="margin:0;flex:1 1 220px;font-size:14px;color:var(--ink2)">' +
        esc(acc.creneau ? t.accordProgramme(acc.creneau) : t.accordMaintenant) + "</p>" + S.btn(t.annulerAccord, null, "ghost", null, ' data-maj="annuler"') + "</div>";
    }
    if (et.state && et.update_id === rel.update_id) {
      lignes += '<p role="status" data-maj-etat style="margin:8px 0 0;font-size:13px;color:var(--ink2)">' + esc(t.etatLigne(t.etats[et.state] || et.state, et.reason || "")) + "</p>";
    }
    return S.card("down", t.dispo(rel.version), b ? t.publiee(b) : "", attente + ul + boutons + lignes, "c7");
  }

  var canalEnCours = false;
  var msgReglage = ""; // dernier résultat d'un réglage (montré jusqu'au prochain)
  function reglages(lg, d) {
    var t = T[lg], prefs = ((d.page || {}).hist || {}).prefs || null;
    var off = prefs ? "" : " disabled";
    var canal = prefs && (prefs.maj_canal || "defaut");
    var seg = function (v, txt) { return '<button type="button" data-canal="' + v + '" aria-pressed="' + (canal === v) + '"' + off + ">" + esc(txt) + "</button>"; };
    return S.card("sliders", t.reglages, "", '<div class="mrow"><span class="ml">' + esc(t.canal) + '</span><div class="seg maj-canaux" role="group" aria-label="' + esc(t.canal) + '">' +
      seg("defaut", t.canalDefaut) + seg("stable", t.stable) + seg("essai", t.essai) + "</div></div>" +
      '<div class="fg" style="margin-top:16px">' + S.field(t.auto, prefs ? prefs.maj_auto : "jamais", { id: "majAuto", kind: "select", opts: t.autos, attr: off }) +
      S.field(t.creneau, prefs && prefs.maj_creneau ? prefs.maj_creneau : "", { id: "majCreneau", kind: "select", opts: t.creneaux, attr: off }) + "</div>" +
      '<p style="margin:12px 0 0;font-size:12.5px;color:var(--mut)">' + esc(prefs ? t.reglagesNote : t.histInconnu) + "</p>" +
      (msgReglage ? '<p role="status" data-maj-reglage style="margin:8px 0 0;font-size:13px;color:var(--ink2)">' + esc(msgReglage) + "</p>" : ""), "c5");
  }

  function historique(lg, h) {
    var t = T[lg], e = S.etatBloc("historique", { hist: h });
    if (e !== "donnees") { return S.bloc("historique", e, lg, "systeme-maj.html"); }
    var l = h.entries;
    var rows = l.map(function (e) {
      var quand = S.utc(e.applied_at_utc) !== null ? S.utc(e.applied_at_utc) : S.utc(e.archived_utc);
      var ok = e.kind === "installed";
      var comment = !e.readable ? t.illisible : !ok ? t.retour(e.reason || "") : e.origin === "manual" ? t.parFichier : t.parLeHub(e.update_id);
      return '<tr><td class="m">' + esc(quand !== null ? S.date(quand, lg) : "—") + '</td><td class="m">' + esc(e.version || "—") + "</td><td>" + esc(comment) + "</td><td>" +
        S.chipc(ok ? "ok" : "warn", ok ? t.reussie : t.annulee) + "</td></tr>";
    });
    return S.card("clock", t.historique, h.partial ? t.partielle : "", S.tbl(t.cols, rows, 520), "c12");
  }

  // ---- ajouts : installer depuis un fichier, système d'exploitation
  function fichier(lg) {
    var t = T[lg];
    return S.card("down", t.fichier, t.fichierMeta, '<p style="margin:0 0 14px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.fichierTexte) + "</p>" +
      '<div class="fg fg3">' +
      '<div class="fd "><label for="majFichier">' + esc(t.fFichier) + '</label><input id="majFichier" type="file" accept=".tar.gz,.tgz,application/gzip,application/octet-stream"></div>' +
      '<div class="fd "><label for="majManifeste">' + esc(t.fManifeste) + '</label><input id="majManifeste" type="file" accept=".json,application/json"></div>' +
      S.field(t.fSha, "", { id: "majSha", attr: ' maxlength="64" spellcheck="false" autocomplete="off"' }) + "</div>" +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:14px;align-items:center">' + S.btn(t.envoyer, "down", "ghost", null, " data-envoyer") +
      '<span role="status" data-envoi style="font-size:13px;color:var(--ink2)"></span></div>', "c7");
  }
  function quand(u, lg) { return nb(u) !== null ? S.dateHeure(u * 1000, lg) : "—"; }
  function systemeOs(lg, os) {
    var t = T[lg];
    if (!os) { return S.carteVide({ lg: lg, icone: "chip", titre: t.os, etat: "inconnu", texte: t.nonDispo, cls: "c5" }); }
    var p = os.progress || {}, pd = os.pending || null, enCours = p.phase === "running";
    var meta = pd && !pd.error ? (pd.count ? t.osMeta(pd.count) : t.osAJour) : "";
    var h = "";
    if (enCours) {
      var pct = Math.max(0, Math.min(100, nb(p.pct) || 0));
      h += '<div role="progressbar" aria-label="' + esc(t.osProg) + '" aria-valuemin="0" aria-valuemax="100" aria-valuenow="' + Math.round(pct) + '" class="draw" style="display:flex;height:14px;border-radius:7px;overflow:hidden;background:var(--p2);margin-bottom:12px"><div style="width:' +
        Math.max(3, pct) + '%;background:var(--G)"></div></div><p role="status" style="margin:0 0 12px;font-size:14px;color:var(--ink2)">' + esc(t.osEnCours(pct, p.action, p.step)) + "</p>";
    } else {
      if (p.phase === "done") { h += '<p role="status" style="margin:0 0 12px;font-size:14px;color:var(--ink2)">' + esc(t.osFait(p.action, quand(p.finished_unix, lg), p.reboot_required)) + "</p>"; }
      if (p.phase === "failed") { h += '<p role="alert" style="margin:0 0 12px;font-size:14px;color:var(--errt)">' + esc(t.osEchec(p.failed_step || "?", quand(p.finished_unix, lg))) + "</p>"; }
      if (pd && pd.error) { h += '<p style="margin:0 0 12px;font-size:14px;color:var(--ink2)">' + esc(pd.error) + "</p>"; }
      else if (pd) { h += '<p style="margin:0 0 12px;font-size:14px;color:var(--ink2)">' + esc(t.osListe(quand(pd.lists_unix, lg))) + "</p>"; }
    }
    var off = !os.available || enCours ? " disabled" : "";
    h += '<div style="display:flex;gap:10px;flex-wrap:wrap">' + S.btn(t.actualiser, "retry", "ghost", null, ' data-os="refresh"' + off) +
      S.btn(t.mettreOs + (pd && pd.count ? " (" + pd.count + ")" : ""), "down", "ghost", null, ' data-os="upgrade"' + off) + "</div>";
    if (!os.available) { h += '<p style="margin:12px 0 0;font-size:12.5px;color:var(--mut)">' + esc(t.osAbsent) + "</p>"; }
    return S.card("chip", t.os, meta, h, "c5");
  }

  // GET /api/update décrit des liens et des marqueurs. Il ne valide ni le
  // programme précédent ni la présence du lanceur ou d’une sauvegarde du paquet.
  function retourVersion(lg, upd) {
    var t = T[lg], etat = t.retourInconnu;
    if (upd && (upd.pending === null || (upd.pending && upd.pending.version))) {
      etat = upd.pending ? t.retourAttente : upd.rollback ? t.retourSignale : t.retourCalme;
      if (upd.previous) { etat += " " + (upd.previous === upd.current ? t.retourIdentique : t.retourCible); }
      else if (upd.previous === null) { etat += " " + t.retourSansCible; }
    }
    return '<aside class="p c12" id="retour-version" tabindex="-1" aria-label="' + esc(t.retourTitre) + '" style="overflow-wrap:anywhere">' +
      S.panelHead("clock", t.retourTitre, "") +
      '<div style="font-size:14px;line-height:1.55;color:var(--ink2)"><strong>' + esc(t.retourLimite) + '</strong>' +
      '<p data-retour-etat>' + esc(etat) + '</p><p>' + esc(t.retourAuto) + '</p><p style="margin-bottom:0">' + esc(t.retourPaquet) + '</p></div></aside>';
  }

  var retourDemande = location.hash === "#retour-version";
  function rejoindreRetour(racine) {
    if (!retourDemande) { return; }
    var cible = racine.querySelector("#retour-version");
    if (!cible) { return; }
    retourDemande = false;
    cible.focus({ preventScroll: true });
    cible.scrollIntoView({ block: "start" });
  }
  window.addEventListener("hashchange", function () {
    retourDemande = location.hash === "#retour-version";
    // Quand le même lien est choisi deux fois, Fonctions se ferme après l’événement.
    queueMicrotask(function () { rejoindreRetour(document); });
  });

  function contenu(lg, d) {
    var t = T[lg], p = d.page || {};
    var html = S.pageHead(t.h1, MiseEnLigne.intro(lg, d, t.intro), "") +
      '<div class="versions"><div class="offres">' + MiseEnLigne.carte(lg, d, offre) + '</div>' +
      '<div class="programme" id="programme">' + VigieProgramme.version(lg, d) + VigieProgramme.bouton(lg) + '</div></div>' +
      '<div class="g">' + reglages(lg, d) + VigieProgramme.composants(lg, d) + historique(lg, p.hist) + "</div>" +
      "\n<!-- vigie:ajouts -->\n" + '<div class="g">' + fichier(lg) + systemeOs(lg, p.os) + retourVersion(lg, p.upd) + "</div>";
    return S.inks(S.svgvars(html));
  }

  function b64(buf) {
    var s = "", u = new Uint8Array(buf);
    for (var i = 0; i < u.length; i++) { s += String.fromCharCode(u[i]); }
    return btoa(s);
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    VigieProgramme.brancher(main, d, o);
    rejoindreRetour(main);
    MiseEnLigne.brancher(main, d, o);
    // Accord à l'offre du hub : « Installer », « Programmer », « Retirer l'accord ».
    main.querySelectorAll("[data-maj]").forEach(function (b) {
      b.addEventListener("click", function () {
        var lg = o.langue(), t = T[lg], act = b.getAttribute("data-maj"), id = Number(b.getAttribute("data-id")), v = b.getAttribute("data-version");
        var envoyer = function (bouton) {
          if (bouton) { bouton.disabled = true; }
          o.api("/api/vigie/maj", { methode: "POST", corps: act === "annuler" ? { action: act } : { action: act, update_id: id } }).then(function () {
            S.ouvrir(o, S.resultatHtml("ok", act === "annuler" ? t.accordRetire : t.accordDonne,
              act === "annuler" ? t.accordRetire + "." : act === "programmer" ? t.accordProgramme(b.getAttribute("data-creneau")) : t.accordMaintenant, S.fermerBtn(lg, true)));
          }, function (e) { S.ouvrir(o, S.resultatHtml("err", t.refus, S.message(e), S.fermerBtn(lg, true))); });
        };
        if (act === "annuler") { envoyer(b); return; }
        var c = act === "programmer" ? t.confProgrammer(v, b.getAttribute("data-creneau")) : t.confInstaller(v);
        S.ouvrir(o, S.fenetreHtml(c[0], "<p>" + esc(c[1]) + "</p>", S.annulerBtn(lg) +
          S.btn(act === "programmer" ? t.programmerA(b.getAttribute("data-creneau")) : t.installer(v), act === "programmer" ? "clock" : "down", "solid", "var(--G)", " data-ok")), function (dlg) {
          dlg.querySelector("[data-ok]").addEventListener("click", function (ev) { envoyer(ev.currentTarget); });
        });
      });
    });
    // Préférences des mises à jour : enregistrées à chaque changement, relues par la page.
    var regler = function (corps) {
      var lg = o.langue(), t = T[lg];
      return o.api("/api/vigie/settings", { methode: "POST", corps: corps }).then(function () { msgReglage = t.enregistre; return o.rafraichir(); },
        function (e) { msgReglage = t.refusReglage + " : " + S.message(e); return o.rafraichir(); });
    };
    main.querySelectorAll("[data-canal]").forEach(function (b) {
      b.addEventListener("click", function () {
        if (canalEnCours || b.getAttribute("aria-pressed") === "true") { return; }
        var canal = b.getAttribute("data-canal");
        canalEnCours = true;
        regler({ maj_canal: canal === "defaut" ? null : canal }).finally(function () { canalEnCours = false; });
      });
    });
    var sa = main.querySelector("#majAuto"), sc = main.querySelector("#majCreneau");
    if (sa) { sa.addEventListener("change", function () { regler({ maj_auto: sa.value }); }); }
    if (sc) { sc.addEventListener("change", function () { regler({ maj_creneau: sc.value || null }); }); }
    var env = main.querySelector("[data-envoyer]");
    if (env) {
      env.addEventListener("click", function () {
        var lg = o.langue(), t = T[lg], st = main.querySelector("[data-envoi]");
        var f = main.querySelector("#majFichier").files[0], m = main.querySelector("#majManifeste").files[0], sha = main.querySelector("#majSha").value.trim();
        if (!f) { st.textContent = t.manqueFichier; return; }
        if (!m || m.size > MANIFESTE_MAX) { st.textContent = t.manqueManifeste; return; }
        Vigie.confirmer(main, t.fichierQ, t.fichierX(f.name, m.name), t.envoyer, function () {
          env.disabled = true;
          // La session d'abord : un gros fichier n'est reçu que d'un appareil connecté.
          Vigie.session().then(function (ok) {
            if (!ok) { env.disabled = false; return null; }
            st.textContent = t.envoi(f.name, S.taille(f.size, lg));
            return Promise.all([m.arrayBuffer(), f.arrayBuffer()]).then(envoyer);
          }).catch(function (e) {
            S.ouvrir(o, S.resultatHtml("err", t.refus, S.message(e), S.fermerBtn(lg, true)));
          });
        });
        function envoyer(b) {
          return fetch("/api/update/upload?sha256=" + encodeURIComponent(sha), { method: "POST", credentials: "same-origin",
            headers: { "content-type": "application/octet-stream", "x-update-manifest": b64(b[0]) }, body: b[1] }).then(function (r) {
            return r.json().catch(function () { return {}; }).then(function (j) {
              if (!r.ok) { throw new Error(j.error || (r.status === 413 ? t.tropGros : "HTTP " + r.status)); }
              S.ouvrir(o, S.resultatHtml("ok", t.installee, t.installeeTexte((j.installed && j.installed.version) || "?"), S.fermerBtn(lg, true)));
            });
          });
        }
      });
    }
    main.querySelectorAll("[data-os]").forEach(function (b) {
      b.addEventListener("click", function () {
        var lg = o.langue(), t = T[lg], act = b.getAttribute("data-os"), c = t.osConfirm[act];
        S.ouvrir(o, S.fenetreHtml(c[0], "<p>" + esc(c[1]) + "</p>", S.annulerBtn(lg) + S.btn(act === "upgrade" ? t.mettreOs : t.actualiser, act === "upgrade" ? "down" : "retry", "solid", "var(--ink)", " data-ok")), function (dlg) {
          dlg.querySelector("[data-ok]").addEventListener("click", function (ev) {
            ev.currentTarget.disabled = true;
            o.api("/api/system/os", { methode: "POST", corps: { action: act } }).then(function () { S.fermer(o); }, function (e) {
              S.ouvrir(o, S.resultatHtml("err", c[0].replace(/ \?$|\?$/, ""), S.message(e), S.fermerBtn(lg, true)));
            });
          });
        });
      });
    });
  }

  Vigie.page({ onglet: "systeme.html", sous: "systeme-maj.html", titre: { fr: "Système", en: "System" }, intervalle: 30000, injoignable: false,
    charger: charger, contenu: contenu, brancher: brancher });
})();
