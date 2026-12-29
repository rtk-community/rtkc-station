// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », sous-onglet « Machine ». Design : dessin
// systeme.html (generateur/pages.py systeme). Sources : /api/monitor (processeur, température,
// mémoire, le boîtier), /api/monitor/history (courbes, en mémoire depuis le démarrage du programme,
// 24 h au plus), /api/diagnostics (interfaces réseau, route, alimentation, modèle), /api/system
// (système d'exploitation), /api/vigie (numéro de série). Carte « Mots de passe » : /api/login et
// /api/vigie/mots-de-passe (visiteur connecté) ; changement : /api/settings/apply (ui_password_set).
/* global Vigie, VigieSys */
(function () {
  "use strict";
  var S = VigieSys, esc = S.esc, nb = S.nb;
  var LIMITE_TEMP = 80; // °C : seuil d'alerte de la surveillance (st_monitor.c)

  var T = {
    fr: {
      h1: "Machine", intro: "Le micro-ordinateur qui fait tourner la Station. Courbes sur les dernières 24 heures.",
      cpu: "Processeur", temp: "Température", mem: "Mémoire",
      pointe: function (v, h) { return "pointe à " + v + " % à " + h; },
      depuis: function (h) { return " (courbe depuis " + h + ", démarrage du programme)"; },
      enCours: "courbe en préparation : un point toutes les 10 s",
      limite: "limite " + LIMITE_TEMP + " °C", tempAbsente: "capteur de température absent : non mesurée",
      memSub: function (u, t) { return u + " utilisés sur " + t; },
      reseau: "Réseau", secours: "secours 4G prêt", passerelle: function (g, i) { return "passerelle " + g + " sur " + i; }, sansRoute: "aucune route par défaut",
      cols: ["Interface", "Type", "Adresse", "Vitesse ou signal", "État"],
      cable: "Câble réseau", wifi: "Wi-Fi", mobile: "Modem mobile", autre: "Autre",
      utilisee: "Utilisée", prete: "Prête", coupee: "Coupée", qualite: function (q) { return "qualité " + q + " %"; },
      boitier: "Le boîtier", modele: "Modèle", systeme: "Système", allume: "Allumé depuis", alim: "Alimentation",
      heure: "Heure", serie: "Numéro de série", nom: "Nom sur le réseau", noyau: "Noyau", cpus: "Processeurs", charge: "Charge (1, 5, 15 min)",
      modeleInconnu: "non annoncé par le système", serieAbsente: "non disponible : le système ne donne pas de numéro de série",
      synchro: "synchronisée (NTP)", nonSynchro: "non synchronisée (NTP)", nonDispo: "non disponible",
      alimNonMesuree: function (d) { return "non mesurée" + (d ? " : " + d : ""); },
      alimSousTension: function (n) { return n + " sous-tension" + (n > 1 ? "s" : "") + " depuis le démarrage"; },
      mdp: {
        titre: "Mots de passe", page: "Page web", pageX: "Accès à distance.", local: "Demander un mot de passe aussi sur le réseau local",
        origine: "Mot de passe d'origine", change: "Changé", inconnu: "État inconnu", bouton: "Changer", boutonPage: "Changer le mot de passe de la page web",
        fPage: "Mot de passe de la page web", fPageX: "Les autres appareils connectés devront se reconnecter.",
        actuel: "Mot de passe actuel de la page web", nouveau: "Nouveau mot de passe (8 caractères au moins)", encore: "Le même, encore une fois",
        enCours: "Changement en cours…", fait: "Mot de passe de la page web changé.", court: "8 caractères au moins.",
        differents: "Les deux mots de passe ne sont pas les mêmes.",
        choisir: "Choisir", choisirPage: "Choisir le mot de passe de la station", aucun: "Aucun mot de passe",
        codes: { current_password_refused: "Mot de passe de la page faux.", login_locked: "Trop d'essais. Attendez un peu, puis réessayez.",
          setup_proof_required: "Retapez un mot de passe déjà enregistré dans la station.", setup_proof_refused: "Ce n'est aucun des mots de passe enregistrés dans la station." },
        parMachine: "Si vous n'en connaissez aucun, choisissez le mot de passe sur la machine : « sudo rtkc-station --reset-password », ou avec Docker « docker exec -it <conteneur> rtkc-station --reset-password », puis « docker restart <conteneur> »."
      }
    },
    en: {
      h1: "Machine", intro: "The small computer that runs the Station. Curves over the last 24 hours.",
      cpu: "CPU", temp: "Temperature", mem: "Memory",
      pointe: function (v, h) { return "peak at " + v + " % at " + h; },
      depuis: function (h) { return " (curve since " + h + ", program start)"; },
      enCours: "curve being built: one point every 10 s",
      limite: "limit " + LIMITE_TEMP + " °C", tempAbsente: "no temperature sensor: not measured",
      memSub: function (u, t) { return u + " used of " + t; },
      reseau: "Network", secours: "4G backup ready", passerelle: function (g, i) { return "gateway " + g + " on " + i; }, sansRoute: "no default route",
      cols: ["Interface", "Type", "Address", "Speed or signal", "State"],
      cable: "Network cable", wifi: "Wi-Fi", mobile: "Mobile modem", autre: "Other",
      utilisee: "In use", prete: "Ready", coupee: "Off", qualite: function (q) { return "quality " + q + " %"; },
      boitier: "The box", modele: "Model", systeme: "System", allume: "On since", alim: "Power supply",
      heure: "Clock", serie: "Serial number", nom: "Network name", noyau: "Kernel", cpus: "Processors", charge: "Load (1, 5, 15 min)",
      modeleInconnu: "not reported by the system", serieAbsente: "not available: the system gives no serial number",
      synchro: "synchronised (NTP)", nonSynchro: "not synchronised (NTP)", nonDispo: "not available",
      alimNonMesuree: function (d) { return "not measured" + (d ? ": " + d : ""); },
      alimSousTension: function (n) { return n + " under-voltage event" + (n > 1 ? "s" : "") + " since start-up"; },
      mdp: {
        titre: "Passwords", page: "Web page", pageX: "Remote access.", local: "Require a password on the local network too",
        origine: "Original password", change: "Changed", inconnu: "State unknown", bouton: "Change", boutonPage: "Change the web page password",
        fPage: "Web page password", fPageX: "Other signed-in devices will have to sign in again.",
        actuel: "Current web page password", nouveau: "New password (at least 8 characters)", encore: "The same, once more",
        enCours: "Changing…", fait: "Web page password changed.", court: "At least 8 characters.",
        differents: "The two passwords are not the same.",
        choisir: "Choose", choisirPage: "Choose the station password", aucun: "No password",
        codes: { current_password_refused: "Wrong page password.", login_locked: "Too many attempts. Wait a little, then try again.",
          setup_proof_required: "Retype a password already saved in the station.", setup_proof_refused: "This is none of the passwords saved in the station." },
        parMachine: "If you do not know any of them, choose the password on the machine: \"sudo rtkc-station --reset-password\", or with Docker \"docker exec -it <container> rtkc-station --reset-password\", then \"docker restart <container>\"."
      }
    }
  };

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api, outils, identite, statut) {
    return Promise.all([lire(api, "/api/monitor"), lire(api, "/api/monitor/history?minutes=1440&points=96"), lire(api, "/api/diagnostics"), lire(api, "/api/system"),
      lire(api, "/api/login"), Vigie.lireMotsDePasse(statut)])
      .then(function (r) { return { mon: r[0], hist: r[1], diag: r[2], sys: r[3], login: r[4], mdp: r[5] }; });
  }

  function f1(x) { return (Math.round(x * 10) / 10).toFixed(1); }
  // Courbe de la tuile (pages.py systeme spark) : rien n'est dessiné sous deux points.
  function spark(vals, lo, hi, col) {
    var W = 300, H = 56, pts = "";
    var v = vals.filter(function (x) { return nb(x) !== null; });
    var path = "";
    if (v.length >= 2) {
      v.forEach(function (x, i) {
        var y = H - 4 - (Math.min(hi, Math.max(lo, x)) - lo) / (hi - lo) * (H - 8);
        pts += (i ? "L" : "M") + f1(i / (v.length - 1) * W) + " " + f1(y);
      });
      path = '<path d="' + pts + "L" + W + " " + H + "L0 " + H + 'z" fill="' + col + '" fill-opacity=".12"/><path d="' + pts + '" fill="none" stroke="' + col +
        '" stroke-width="2" vector-effect="non-scaling-stroke"/>';
    }
    return '<svg aria-hidden="true" viewBox="0 0 ' + W + " " + H + '" preserveAspectRatio="none" style="width:100%;height:' + H + 'px;display:block">' + path + "</svg>";
  }
  function tuile(label, val, unit, sub, svg) {
    return '<div class="p c4" style="display:flex;flex-direction:column;gap:10px"><div style="display:flex;align-items:baseline;gap:8px;flex-wrap:wrap"><span style="font-size:13px;color:var(--ink2)">' + esc(label) + "</span>" +
      '<span style="margin-left:auto" class="kpi"><span style="font-family:' + S.MONO + ';font-weight:500">' + esc(val) + '</span></span><span style="font-size:13px;color:var(--ink2)">' + esc(unit) + "</span></div>" +
      svg + '<span style="font-size:12.5px;color:var(--mut)">' + esc(sub) + "</span></div>";
  }
  function serie(h, k) { return h && Array.isArray(h[k]) ? h[k] : []; }
  // Sous-titre d'une courbe : pointe (processeur), début de la courbe s'il y a moins de 24 h.
  function debut(lg, h) {
    var t = serie(h, "t");
    if (t.length < 2) { return ""; }
    return t[t.length - 1] - t[0] < 23.5 * 3600000 ? T[lg].depuis(S.heureMinute(new Date(t[0]))) : "";
  }

  function tuiles(lg, mon, h) {
    var t = T[lg], ho = (mon && mon.host) || {}, ts = serie(h, "t");
    var cpu = serie(h, "cpu"), temp = serie(h, "temp"), mem = serie(h, "mem");
    var sub;
    var imax = -1;
    cpu.forEach(function (x, i) { if (nb(x) !== null && (imax < 0 || x > cpu[imax])) { imax = i; } });
    if (cpu.filter(function (x) { return nb(x) !== null; }).length < 2) { sub = t.enCours; }
    else { sub = t.pointe(Vigie.nombre(Math.round(cpu[imax]), lg), S.heureMinute(new Date(ts[imax]))) + debut(lg, h); }
    var html = tuile(t.cpu, nb(ho.cpu_pct) !== null ? Vigie.nombre(Math.round(ho.cpu_pct), lg) : "—", "%", sub, spark(cpu, 0, 100, "var(--G)"));
    var tv = temp.filter(function (x) { return nb(x) !== null; });
    var lo = Math.min(30, Math.floor(Math.min.apply(null, tv.concat([30])) - 5)), hi = Math.max(60, Math.ceil(Math.max.apply(null, tv.concat([60])) + 5));
    html += tuile(t.temp, nb(ho.temp_c) !== null ? Vigie.nombre(Math.round(ho.temp_c), lg) : "—", "°C",
      nb(ho.temp_c) === null ? t.tempAbsente : t.limite + (tv.length < 2 ? " · " + t.enCours : debut(lg, h)), spark(temp, lo, hi, "var(--E)"));
    var tot = nb(ho.mem_total_mb), pct = nb(ho.mem_used_pct);
    html += tuile(t.mem, pct !== null ? Vigie.nombre(Math.round(pct), lg) : "—", "%",
      tot !== null && pct !== null ? t.memSub(S.taille(tot * pct / 100 * 1048576, lg), S.taille(tot * 1048576, lg)) + (mem.length < 2 ? " · " + t.enCours : "") : t.nonDispo,
      spark(mem, 0, 100, "var(--B)"));
    return html;
  }

  function typeInterface(lg, i) {
    var t = T[lg], n = String(i.name || "");
    if (i.wireless) { return t.wifi; }
    if (/^(wwan|ppp|usb|wwp)/.test(n)) { return t.mobile; }
    if (/^(eth|en)/.test(n)) { return t.cable; }
    return t.autre;
  }
  function vitesse(lg, i) {
    if (nb(i.speed_mbps) !== null && i.speed_mbps > 0) { return i.speed_mbps >= 1000 ? Vigie.nombre(i.speed_mbps / 1000, lg) + " Gb/s" : Vigie.nombre(i.speed_mbps, lg) + " Mb/s"; }
    if (nb(i.wifi_quality) !== null) { return T[lg].qualite(Math.round(i.wifi_quality)); }
    return "—";
  }
  function reseau(lg, diag) {
    var t = T[lg], net = diag && diag.network, e = S.etatBloc("reseau", { diag: diag });
    if (e !== "donnees") { return S.bloc("reseau", e, lg, "systeme.html"); }
    var route = net.route_v4 || {}, ifs = net.interfaces.filter(function (i) { return i.name !== "lo"; });
    var rows = ifs.map(function (i) {
      var adr = Array.isArray(i.addresses) && i.addresses.length ? i.addresses.join(", ") : "—";
      var etat = route.iface === i.name ? S.chipc("ok", t.utilisee) : i.state === "up" ? S.chipc("mut", t.prete) : S.chipc("mut", t.coupee);
      return '<tr><td class="m">' + esc(i.name) + "</td><td>" + esc(typeInterface(lg, i)) + '</td><td class="m">' + esc(adr) + '</td><td class="m">' + esc(vitesse(lg, i)) + "</td><td>" + etat + "</td></tr>";
    });
    // En-tête : liaison mobile de secours prête (interface mobile en marche, hors route par défaut), sinon la passerelle.
    var secours = ifs.some(function (i) { return typeInterface(lg, i) === t.mobile && i.state === "up" && route.iface !== i.name; });
    return S.card("hub", t.reseau, secours ? t.secours : route.gateway ? t.passerelle(route.gateway, route.iface || "?") : t.sansRoute, S.tbl(t.cols, rows, 520), "c7");
  }

  function boitier(lg, d) {
    var t = T[lg], p = d.page, ho = (p.mon && p.mon.host) || {}, dh = (p.diag && p.diag.host) || {}, sys = p.sys || {};
    // Ni surveillance (/api/monitor) ni bilan (/api/diagnostics) : rien n'est connu du boîtier.
    if (S.etatBloc("boitier", p) === "inconnu") { return S.bloc("boitier", "inconnu", lg, "systeme.html"); }
    var modele = ho.model || dh.model || t.modeleInconnu;
    var alim;
    var pw = dh.power || {};
    if (ho.power_measured && Array.isArray(ho.power) && ho.power.length) {
      alim = ho.power.map(function (x) { return x.label ? x.label + " " + x.value : String(x.value !== undefined ? x.value : ""); }).join(", ");
    } else if (nb(pw.kernel_undervoltage) && pw.kernel_undervoltage > 0) {
      alim = t.alimNonMesuree(t.alimSousTension(pw.kernel_undervoltage));
    } else {
      var c = p.diag && p.diag.host && Array.isArray(p.diag.host.checks) ? p.diag.host.checks.filter(function (x) { return x.key === "power"; })[0] : null;
      alim = t.alimNonMesuree(c && c.detail ? c.detail : "");
    }
    var up = nb(ho.uptime_s) !== null ? ho.uptime_s : nb(dh.uptime_s);
    var serieNo = d.vigie && d.vigie.host && d.vigie.host.serial;
    var body = S.kv(t.modele, modele) + S.kv(t.systeme, sys.os || t.nonDispo) + S.kv(t.allume, up !== null ? S.duree(up, lg) : t.nonDispo) +
      S.kv(t.alim, alim) + S.kv(t.heure, ho.clock_synced === true ? t.synchro : ho.clock_synced === false ? t.nonSynchro : t.nonDispo) +
      S.kv(t.serie, serieNo || t.serieAbsente);
    // Fonctions de l'ancien écran (monitor.js) : nom, noyau, processeurs, charge.
    body += S.kv(t.nom, ho.hostname || t.nonDispo) + S.kv(t.noyau, ho.kernel || t.nonDispo) +
      S.kv(t.cpus, nb(ho.cpus) !== null ? String(ho.cpus) : t.nonDispo) +
      S.kv(t.charge, Array.isArray(ho.load) ? ho.load.map(function (x) { return Vigie.nombre(x, lg, 2); }).join(" · ") : t.nonDispo);
    return S.card("box", t.boitier, "", body, "c5");
  }

  var fait = false;
  function motsDePasse(lg, p) {
    var t = T[lg].mdp, l = p.login || {}, vide = !!l.setup_allowed;
    var proteger = '<label class="protection-locale"><input type="checkbox" id="mdp-local"' +
      (l.local_password || l.read_protected ? " checked" : "") +
      (l.logged_in && l.configured && !l.origine && !l.read_protected ? "" : " disabled") + ">" + esc(t.local) + "</label>";
    var corps =
      '<div style="display:flex;flex-wrap:wrap;align-items:center;gap:10px 16px;padding:14px 0;border-top:1px solid var(--line)"><span style="flex:1 1 230px;min-width:0">' +
      '<span style="display:block;font-size:14px;font-weight:600">' + esc(t.page) + '</span><span style="display:block;margin-top:3px;font-size:13px;line-height:1.45;color:var(--mut)">' + esc(t.pageX) + "</span></span>" +
      S.btn(vide ? t.choisir : t.bouton, null, "ghost", null, ' id="mdp-page" aria-label="' + esc(vide ? t.choisirPage : t.boutonPage) + '"') + "</div>" + proteger +
      '<div role="status" id="mdp-fait" style="font-size:13px;color:var(--ink2)">' + (fait ? esc(t.fait) : "") + "</div>";
    return S.card("lock", t.titre, "", corps, "c12").replace("<section ", '<section id="mots-de-passe" ');
  }
  function changerPage(o, login) {
    var creation = login.setup_allowed;
    var lg = o.langue(), t = T[lg].mdp, pr = creation ? Vigie.preuves(login, lg) : null;
    var champ = function (id, label, auto) { return S.field(label, "", { id: id, attr: ' type="password" autocomplete="' + auto + '"' }); };
    var html = S.fenetreHtml(t.fPage, "<p>" + esc(t.fPageX) + "</p>" + (pr ? '<p id="mdp-preuve-x">' + esc(pr.texte + (pr.saisie ? " " + t.parMachine : "")) + "</p>" + (pr.saisie ? "" : "<p>" + esc(t.parMachine) + "</p>") : "") +
      '<div class="fg" style="margin-top:16px">' + (pr && pr.saisie ? champ("mdp-preuve", Vigie.preuveLibelle(lg), "off") : "") + (creation ? "" : champ("mdp-actuel", t.actuel, "current-password")) +
      champ("mdp-nouveau", t.nouveau, "new-password") + champ("mdp-encore", t.encore, "new-password") + '</div><div role="alert" id="mdp-msg" style="margin-top:12px;font-size:14px;color:var(--err)"></div>',
      S.annulerBtn(lg) + S.btn(t.bouton, "check", "solid", "var(--ink)", " data-ok"));
    S.ouvrir(o, html, function (dlg) {
      var ok = dlg.querySelector("[data-ok]"), msg = dlg.querySelector("#mdp-msg"), envoi = false;
      var val = function (id) { return dlg.querySelector("#" + id).value; };
      var dire = function (texte, id) {
        msg.textContent = texte;
        ["mdp-preuve", "mdp-actuel", "mdp-nouveau", "mdp-encore"].forEach(function (k) { var el = dlg.querySelector("#" + k); if (el) { el.toggleAttribute("aria-invalid", k === id); } });
        if (id) { dlg.querySelector("#" + id).focus(); }
      };
      var partir = function () {
        if (envoi) { return; }
        var p = val("mdp-nouveau");
        if (Array.from(p).length < 8) { dire(t.court, "mdp-nouveau"); return; }
        if (p !== val("mdp-encore")) { dire(t.differents, "mdp-encore"); return; }
        envoi = true; dire(t.enCours);
        o.api(creation ? "/api/login/setup" : "/api/settings/apply", { methode: "POST",
          corps: creation ? Object.assign({ password: p }, pr && pr.saisie ? { proof: val("mdp-preuve") } : {}) : { change: { op: "ui_password_set", password: p, current: val("mdp-actuel") } } }).then(function () {
          fait = true; S.fermer(o);
        }, function (e) {
          envoi = false;
          dire((e && t.codes[e.code]) || S.message(e), e && e.code === "current_password_refused" ? "mdp-actuel" : e && pr && pr.saisie && /^setup_proof_/.test(e.code) ? "mdp-preuve" : null);
        });
      };
      ok.addEventListener("click", partir);
      dlg.addEventListener("keydown", function (ev) { if (ev.key === "Enter" && ev.target.tagName === "INPUT") { ev.preventDefault(); partir(); } });
    });
  }
  var RAPPORT = {
    fr: {
      titre: "Rapport technique", lire: "Voir le rapport…", charger: "Préparation du rapport…",
      aide: "Consultez les mesures de la machine et les compteurs de la Station, même sans récepteur.",
      relire: "Le rapport reste ici. Relisez-le avant de le partager.",
      fichier: "Télécharger", signaler: "Signaler un problème", ouvrir: "Ouvrir GitHub",
      public: "Le formulaire est public. Seuls la version, le type de machine et les signes à vérifier sont préremplis. Le rapport n’est pas joint. Gardez les données privées et les failles de sécurité hors du formulaire.",
      erreur: "Rapport indisponible. Fermez cette fenêtre et réessayez.",
      occupe: "Un rapport est déjà en cours. Réessayez dans quelques instants."
    },
    en: {
      titre: "Technical report", lire: "View report…", charger: "Preparing report…",
      aide: "Read machine measurements and Station counters in French, even without a receiver.",
      relire: "The report stays here. Review it before sharing.",
      fichier: "Download", signaler: "Report a problem", ouvrir: "Open GitHub",
      public: "The public form includes only the version, machine type and signs to check. The report is never attached. Do not include private data or security vulnerabilities.",
      erreur: "Report unavailable. Close this window and try again.",
      occupe: "A report is already being prepared. Please try again shortly."
    }
  };
  function carteRapport(lg) {
    var t = RAPPORT[lg];
    return S.card("list", t.titre, "", '<div style="display:flex;align-items:center;gap:12px;flex-wrap:wrap">' +
      '<span style="flex:1 1 270px;color:var(--ink2);font-size:14px">' + esc(t.aide) + "</span>" +
      S.btn(t.lire, null, "ghost", null, " data-rapport") + "</div>", "c12");
  }
  // Le lien ne reprend aucune ligne du rapport. Les valeurs sont des choix fermés du
  // formulaire de la Station, des catégories fixes et le numéro de version compilé.
  function lienProbleme(texte, pi) {
    var u = new URL("https://github.com/rtk-community/rtkc-station/issues/new");
    u.searchParams.set("template", "probleme.yml");
    var version = /^version : (\d{1,5}\.\d{1,5}\.\d{1,5}(?:-rc\.\d{1,5})?)$/m.exec(texte);
    if (version) { u.searchParams.set("version", version[1]); }
    if (pi && /^Architecture : ARM 64 bits$/m.test(texte)) {
      u.searchParams.set("machine", "Raspberry Pi (64 bits / 64-bit)");
    } else if (pi && /^Architecture : ARM 32 bits$/m.test(texte)) {
      u.searchParams.set("machine", "Raspberry Pi (32 bits / 32-bit)");
    } else if (!pi && /^Architecture : x86_64$/m.test(texte)) {
      u.searchParams.set("machine", "PC x86_64");
    }
    var lignes = texte.split("\n");
    var signes = ["mémoire", "retards", "reconnexions", "redémarrages", "essais internes", "machine",
      "disque", "horloge", "files", "tâches"].filter(function (s) {
      return lignes.includes("[À SURVEILLER] " + s) || lignes.includes("[GRAVE] " + s);
    });
    if (signes.length) { u.searchParams.set("observe", "Signes à vérifier : " + signes.join(", ")); }
    return u.href;
  }
  function lireRapport(o, p) {
    var lg = o.langue(), t = RAPPORT[lg];
    // L'architecture ARM seule n'identifie pas le boîtier. Son modèle reste dans la page.
    var modele = (p.mon && p.mon.host && p.mon.host.model) || (p.diag && p.diag.host && p.diag.host.model) || "";
    var pi = /^Raspberry Pi(?:\s|$)/i.test(modele.trim());
    var html = S.fenetreHtml(t.titre, '<p role="status">' + esc(t.charger) + "</p><div data-lecture></div>", S.fermerBtn(lg));
    S.ouvrir(o, html, function (dlg) {
      var etat = dlg.querySelector('[role="status"]'), zone = dlg.querySelector("[data-lecture]");
      fetch("/api/system/technical-report", { credentials: "same-origin", cache: "no-store", headers: { accept: "text/plain" } })
        .then(function (r) {
          if (!dlg.isConnected) { return; }
          if (r.status === 401) {
            Vigie.session().then(function (ok) { S.fermer(o, false); if (ok) { lireRapport(o, p); } });
            return;
          }
          if (!r.ok) { etat.textContent = r.status === 409 ? t.occupe : t.erreur; return; }
          return r.text();
        }).then(function (texte) {
          if (!dlg.isConnected || texte === undefined) { return; }
          var fichier = new Blob([texte], { type: "text/plain;charset=utf-8" });
          if (fichier.size > 65536 || !texte.startsWith("RAPPORT TECHNIQUE RTKC\n") || !texte.endsWith("\nFIN DU RAPPORT\n")) {
            etat.textContent = t.erreur; return;
          }
          etat.textContent = t.relire;
          zone.innerHTML = '<pre data-texte-rapport tabindex="0" style="overflow:auto;max-height:40vh;white-space:pre-wrap;overflow-wrap:anywhere;line-height:1.55;font-size:13px"></pre>' +
            '<div style="display:flex;gap:10px;flex-wrap:wrap">' + S.btn(t.fichier, "down", "solid", "var(--ink)", " data-telecharger-rapport") +
            S.btn(t.signaler, null, "ghost", null, " data-signaler") + '</div><div data-formulaire></div>';
          zone.querySelector("pre").textContent = texte;
          zone.querySelector("[data-telecharger-rapport]").addEventListener("click", function () {
            var lien = document.createElement("a");
            lien.href = URL.createObjectURL(fichier);
            lien.download = "rtkc-station-rapport.txt";
            lien.click();
            setTimeout(function () { URL.revokeObjectURL(lien.href); }, 1000);
          });
          zone.querySelector("[data-signaler]").addEventListener("click", function () {
            var bloc = zone.querySelector("[data-formulaire]");
            bloc.innerHTML = '<p style="margin:14px 0">' + esc(t.public) + "</p>" +
              S.lienBtn(t.ouvrir, lienProbleme(texte, pi), null, "var(--ink)");
            var ouvrir = bloc.querySelector("a");
            ouvrir.target = "_blank";
            ouvrir.rel = "noopener noreferrer";
            ouvrir.focus();
          });
        }).catch(function () { etat.textContent = t.erreur; });
    });
  }
  // La carte n'existe qu'après la première lecture : l'ancre est rejointe à ce moment-là, une fois.
  var aRejoindre = location.hash === "#mots-de-passe";
  function rejoindre(racine) {
    var c = aRejoindre && racine.querySelector("#mots-de-passe");
    if (!c) { return; }
    aRejoindre = false;
    c.querySelector("#mdp-page").focus({ preventScroll: true });
    c.scrollIntoView({ block: "start" });
  }
  window.addEventListener("hashchange", function () { aRejoindre = location.hash === "#mots-de-passe"; rejoindre(document); });
  function brancher(main, d, o) {
    VigieMateriel.brancher(main, d, o);
    var rapport = main && main.querySelector("[data-rapport]");
    if (rapport) { rapport.addEventListener("click", function () { lireRapport(o, d.page || {}); }); }
    var b = main && main.querySelector("#mdp-page");
    if (!b) { return; }
    b.addEventListener("click", function () {
      var l = (d.page && d.page.login) || {};
      if (l.logged_in) { fait = false; changerPage(o, l); } else { location.assign("/vigie/connexion.html?retour=" + encodeURIComponent("systeme.html#mots-de-passe")); }
    });
    var local = main.querySelector("#mdp-local");
    local.addEventListener("change", function () {
      local.disabled = true;
      o.api("/api/login/local", { methode: "POST", corps: { required: local.checked } }).then(function () {
        fait = false; o.rafraichir();
      }, function (e) {
        local.checked = !local.checked; local.disabled = false;
        main.querySelector("#mdp-fait").textContent = S.message(e);
      });
    });
    rejoindre(main);
  }

  function contenu(lg, d, o) {
    var t = T[lg], p = d.page || {};
    var html = S.pageHead(t.h1, t.intro, "") + '<div class="g">' + tuiles(lg, p.mon, p.hist) + motsDePasse(lg, p) + reseau(lg, p.diag) + boitier(lg, d) + carteRapport(lg) + "</div>";
    return S.inks(S.svgvars(html)) + VigieMateriel.contenu(lg, d, o, true);
  }

  Vigie.page({ onglet: "systeme.html", sous: "systeme.html", titre: { fr: "Système", en: "System" }, intervalle: 10000, injoignable: false,
    charger: charger, contenu: contenu, brancher: brancher });
})();
