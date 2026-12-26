// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », sous-onglet « Programme ». Design : dessin
// systeme-programme.html (generateur/subpages.py sys_programme). La Station est un seul programme
// (nom de son exécutable, /api/system) : ses morceaux sont des fils du même processus, sa mémoire est
// mesurée pour le tout (/api/monitor station_rss_mb). Sources : /api/system (démarrage, processus,
// chemins, versions A/B, service d'alimentation), /api/update (version), /api/monitor (mémoire),
// /api/backup (sauvegarde chiffrée), /api/status (chaînes, hub), /api/vigie (date d'installation).
// « Redémarrer le programme » : POST /api/system/restart.
/* global Vigie, VigieSys */
var VigieProgramme = (function () {
  "use strict";
  var S = VigieSys, esc = S.esc, nb = S.nb;

  var T = {
    fr: {
      h1: "Programme", intro: "Les morceaux du logiciel de la Station et leur état.", redemarrer: "Redémarrer le programme",
      composants: "Composants", enMarche: function (n) { return n + " en marche"; },
      cols: ["Composant", "Version", "État", "Depuis", "Mémoire"],
      programme: "programme de la Station", chaine: function (id) { return "chaîne " + id; }, hub: "liaison au hub", sauvegarde: "sauvegarde chiffrée",
      alim: "service d'alimentation", page: "page web", marche: "En marche", muette: "Ne reçoit rien", arretee: "Arrêtée",
      relie: "Relié", injoignable: "Injoignable", nonRegle: "Non réglée", prete: "Prête", enCours: "Sauvegarde en cours",
      installe: "Installé", absent: "Absent", dansProg: "dans le programme",
      version: "Version", canal: "Canal", installeeLe: "Installée le", licence: "Licence",
      canalHub: function (h) { return "par le hub (" + h + ")"; }, canalFichier: "par fichier envoyé (aucun hub)",
      os: "Système d'exploitation", lancee: "Processus", chemin: "Programme", config: "Configuration", ab: "Versions installées (A/B)",
      abSimple: "installation simple", abCourante: function (v) { return "en service " + v; }, abPrec: function (v) { return "précédente " + v; },
      dernier: "Dernier redémarrage", edition: "Édition", nonDispo: "non disponible",
      dlgTitre: "Redémarrer le programme ?", dlgTexte: "Environ 20 s sans diffusion. Les réglages et les fichiers sont gardés. La page se reconnecte d'elle-même.",
      okTitre: "Redémarrage demandé", okTexte: function (s) { return "Le programme s'arrête dans " + s + " s et repart aussitôt (service système). La page revient dès qu'il répond."; },
      refus: "Redémarrage refusé"
    },
    en: {
      h1: "Software", intro: "The parts of the Station software and their state.", redemarrer: "Restart the program",
      composants: "Components", enMarche: function (n) { return n + " running"; },
      cols: ["Component", "Version", "State", "Since", "Memory"],
      programme: "Station program", chaine: function (id) { return "chain " + id; }, hub: "hub link", sauvegarde: "encrypted backup",
      alim: "power service", page: "web page", marche: "Running", muette: "Receives nothing", arretee: "Stopped",
      relie: "Linked", injoignable: "Unreachable", nonRegle: "Not set", prete: "Ready", enCours: "Backup running",
      installe: "Installed", absent: "Missing", dansProg: "within the program",
      version: "Version", canal: "Channel", installeeLe: "Installed on", licence: "Licence",
      canalHub: function (h) { return "through the hub (" + h + ")"; }, canalFichier: "by uploaded file (no hub)",
      os: "Operating system", lancee: "Process", chemin: "Program", config: "Configuration", ab: "Installed versions (A/B)",
      abSimple: "single installation", abCourante: function (v) { return "running " + v; }, abPrec: function (v) { return "previous " + v; },
      dernier: "Last restart", edition: "Edition", nonDispo: "not available",
      dlgTitre: "Restart the software?", dlgTexte: "About 20 s without broadcasting. Settings and files are kept. The page reconnects on its own.",
      okTitre: "Restart requested", okTexte: function (s) { return "The program stops in " + s + " s and starts again at once (system service). The page comes back as soon as it answers."; },
      refus: "Restart refused"
    }
  };

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/system"), lire(api, "/api/update"), lire(api, "/api/monitor"), lire(api, "/api/backup")])
      .then(function (r) { return { sys: r[0], upd: r[1], mon: r[2], bak: r[3] }; });
  }
  function hote(url) { var m = /^[a-z]+:\/\/([^/:]+)/i.exec(String(url || "")); return m ? m[1] : String(url || ""); }

  function composants(lg, d) {
    var t = T[lg], p = d.page, sys = p.sys || {}, ver = (p.upd && p.upd.version) || (d.status && d.status.version) || "—";
    // État du programme non donné (/api/system illisible) : démarrage et services inconnus.
    if (S.etatBloc("composants", p) === "inconnu") { return S.bloc("composants", "inconnu", lg, "systeme-programme.html"); }
    var debut = S.utc(sys.started_at_utc), depuis = debut !== null ? S.duree((Date.now() - debut) / 1000, lg, true) : "—";
    var rows = [], marche = 0;
    function ligne(nom, etat, dep, mem) {
      if (etat[0] === "ok") { marche++; }
      rows.push('<tr><td class="m">' + esc(nom) + '</td><td class="m">' + esc(ver) + "</td><td>" + S.chipc(etat[0], etat[1]) + '</td><td class="m">' + esc(dep) + '</td><td class="m">' + esc(mem) + "</td></tr>");
    }
    var rss = p.mon && p.mon.host && nb(p.mon.host.station_rss_mb);
    // Nom du programme : celui de son exécutable (/api/system), sinon un nom générique.
    var exe = /([^/]+)$/.exec(String(sys.executable || ""));
    ligne(exe ? exe[1] : t.programme, ["ok", t.marche], depuis, rss !== null && rss !== undefined ? S.taille(rss * 1048576, lg) : t.nonDispo);
    var chs = d.status && Array.isArray(d.status.pipelines) ? d.status.pipelines : [];
    chs.forEach(function (c) {
      var e = Array.isArray(c.inputs) ? c.inputs[nb(c.active_input) || 0] || c.inputs[0] : null;
      ligne(t.chaine(c.id), e && e.state === "receiving" ? ["ok", t.marche] : e ? ["warn", t.muette] : ["err", t.arretee], depuis, t.dansProg);
    });
    var hub = d.status && d.status.hub;
    ligne(t.hub, !hub ? ["mut", t.nonRegle] : hub.state === "ok" ? ["ok", t.relie] : ["err", t.injoignable], hub ? depuis : "—", hub ? t.dansProg : "—");
    var b = p.bak;
    ligne(t.sauvegarde, !b || !b.configured ? ["mut", t.nonRegle] : b.running ? ["ok", t.enCours] : ["ok", t.prete], b && b.configured ? depuis : "—", b && b.configured ? t.dansProg : "—");
    ligne(t.alim, sys.power_helper ? ["ok", t.installe] : ["mut", t.absent], "—", "—");
    ligne(t.page, ["ok", t.marche], depuis, t.dansProg);
    return S.card("chip", t.composants, t.enMarche(marche), S.tbl(t.cols, rows, 560), "c8");
  }

  // Chemin long : coupure permise après chaque « / » (espace sans largeur), pour le téléphone.
  function coupable(x) { return x ? String(x).replace(/\//g, "/\u200b") : x; }

  function version(lg, d) {
    var t = T[lg], p = d.page, sys = p.sys || {}, ver = (p.upd && p.upd.version) || (d.status && d.status.version) || "—";
    var hub = d.status && d.status.hub;
    var inst = d.vigie && nb(d.vigie.installed_ms);
    var body = S.kv(t.version, ver) + S.kv(t.canal, hub && hub.url ? t.canalHub(hote(hub.url)) : t.canalFichier) +
      S.kv(t.installeeLe, inst !== null && inst !== undefined ? S.date(inst, lg) : t.nonDispo) + S.kv(t.licence, "AGPL-3.0-or-later");
    // Fonctions de l'ancien écran (system.js, Programme et système).
    var ab = sys.ab || {};
    var abTxt = ab.current ? t.abCourante(ab.current) + (ab.previous ? " · " + t.abPrec(ab.previous) : "") : t.abSimple;
    var lr = sys.last_restart;
    body += S.kv(t.ab, abTxt);
    var suite = S.kv(t.edition, sys.edition_name || t.nonDispo) + S.kv(t.os, sys.os || t.nonDispo) + S.kv(t.lancee, nb(sys.pid) !== null ? "pid " + sys.pid : t.nonDispo) +
      S.kv(t.chemin, coupable(sys.executable) || t.nonDispo) + S.kv(t.config, coupable(sys.config) || t.nonDispo) +
      S.kv(t.dernier, lr && lr.cause ? lr.cause + (nb(lr.previous_exit_ms) !== null ? " · " + S.dateHeure(lr.previous_exit_ms, lg) : "") : t.nonDispo);
    if (p.online !== undefined) {
      body += '<details class="types"><summary>' + esc(t.edition + ' · ' + t.os) + '</summary>' + suite + '</details>';
    } else body += suite;
    return S.card("box", p.online !== undefined ? t.h1 : t.version, "", body, "c4");
  }

  function contenu(lg, d) {
    var t = T[lg];
    var html = S.pageHead(t.h1, t.intro, S.btn(t.redemarrer, "retry", "ghost", null, " data-redemarrer")) + '<div class="g">' + composants(lg, d) + version(lg, d) + "</div>";
    return S.inks(S.svgvars(html));
  }

  // Redémarrer le programme : confirmation, puis POST /api/system/restart (la Station s'arrête et son
  // service système la relance).
  function redemarrer(o) {
    var lg = o.langue(), t = T[lg];
    S.ouvrir(o, S.fenetreHtml(t.dlgTitre, "<p>" + esc(t.dlgTexte) + "</p>", S.annulerBtn(lg) + S.btn(t.redemarrer, "retry", "solid", "var(--ink)", " data-ok")), function (dlg) {
      dlg.querySelector("[data-ok]").addEventListener("click", function (ev) {
        ev.currentTarget.disabled = true;
        o.api("/api/system/restart", { methode: "POST", corps: {} }).then(function (r) {
          S.ouvrir(o, S.resultatHtml("ok", t.okTitre, t.okTexte(r && nb(r.restart_in_s) !== null ? r.restart_in_s : 2), S.fermerBtn(lg, true)));
        }, function (e) {
          S.ouvrir(o, S.resultatHtml("err", t.refus, S.message(e), S.fermerBtn(lg, true)));
        });
      });
    });
  }

  function brancher(main, d, o) {
    var b = main && main.querySelector("[data-redemarrer]");
    if (b) { b.addEventListener("click", function () { redemarrer(o); }); }
  }

  if (!document.querySelector('script[src="systeme-maj.js"]')) Vigie.page({ onglet: "systeme.html", sous: "systeme-programme.html", titre: { fr: "Système", en: "System" }, intervalle: 10000, injoignable: false,
    charger: charger, contenu: contenu, brancher: brancher });
  return { version: version, composants: composants, brancher: brancher,
    bouton: function (lg) { return S.btn(T[lg].redemarrer, "retry", "ghost", null, " data-redemarrer"); } };
})();
