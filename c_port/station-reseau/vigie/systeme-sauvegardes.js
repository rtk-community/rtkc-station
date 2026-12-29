// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », sous-onglet « Sauvegardes ». « Garder mes réglages »
// (POST /api/vigie/restauration/export, GET /api/vigie/restauration : date du dernier) et « Restaurer mes
// réglages » (restauration.js) ; puis les copies du boîtier, leur historique et la sauvegarde chiffrée. Dessin
// systeme-sauvegardes.html (generateur/subpages.py sys_sauvegardes) et ses fenêtres
// systeme-sauvegarde-creer, -creee, -echec (complements.py sauvegarde). Sources : /api/settings
// (copies de station.toml faites avant chaque changement ou à la demande, journal des changements),
// /api/backup (sauvegardes chiffrées, `[backup]`), /api/settings/copy-diff (ce qui changerait).
// Actions : « Créer une sauvegarde » (POST /api/vigie/sauvegarde, propre au C ; lance aussi la
// sauvegarde chiffrée si elle est réglée), « Télécharger » (GET /api/vigie/sauvegarde?name=),
// « Restaurer » une copie (POST /api/settings/apply config_restore, la Station redémarre). Une
// sauvegarde chiffrée ne se restaure pas depuis la page : la Station n'a jamais la clé privée qui la
// déchiffre. Adresse « systeme-sauvegardes.html#creer » : la page s'ouvre sur la fenêtre de création.
/* global SM, Vigie, VigieResto, VigieSys */
(function () {
  "use strict";
  var S = VigieSys, esc = S.esc, nb = S.nb;

  // Textes des deux cartes du haut et des copies : [français, anglais].
  var P = {
    h1: ["Sauvegardes", "Backups"],
    intro: ["Gardez vos réglages dans un fichier, hors du boîtier. Si la carte meurt, vous retrouvez votre base.", "Keep your settings in a file, away from the box. If the card dies, you get your base back."],
    garder_t: ["Garder mes réglages", "Keep my settings"],
    garder_x: ["Un seul fichier pour toute la base. Les enregistrements, le mot de passe de cette page et celui de la machine n'y sont pas.", "A single file for the whole base. The recordings, the password of this page and the one of the machine are not in it."],
    mdp: ["Inclure les mots de passe", "Include the passwords"],
    mdp_oui: ["Le fichier contient en clair les mots de passe de la base (casters, liaison au hub) : gardez-le pour vous.", "The file contains the passwords of the base (casters, hub link) in plain text: keep it to yourself."],
    mdp_non: ["Fichier sans aucun secret, à partager pour demander de l'aide. Il contient encore la position de la base et l'adresse de courriel des alertes. Les mots de passe seront à ressaisir.", "File without any secret, to share when asking for help. It still contains the position of the base and the email address of the alerts. The passwords will have to be typed again."],
    telecharger: ["Télécharger mes réglages", "Download my settings"],
    dernier: ["Dernier téléchargement : {date}. Refaites-le après un changement.", "Last download: {date}. Do it again after a change."],
    dernier_non: ["Aucun téléchargement pour l'instant.", "No download yet."],
    restaurer_t: ["Restaurer mes réglages", "Restore my settings"],
    restaurer_x: ["La Station reconnaît le fichier toute seule :", "The Station recognises the file by itself:"],
    sorte_station: ["Fichier de la Station", "Station file"],
    sorte_station_x: ["celui téléchargé ici, avec ou sans mots de passe", "the one downloaded here, with or without passwords"],
    sorte_rtkbase: ["settings.conf de RTKBase", "RTKBase settings.conf"],
    sorte_rtkbase_x: ["position, récepteur et casters", "position, receiver and casters"],
    restaurer_n: ["Vous vérifiez tout avant de restaurer.", "You check everything before restoring."],
    choisir: ["Choisir mon fichier", "Choose my file"],
    copies_t: ["Copies gardées sur le boîtier", "Copies kept on the box"],
    copies_x: ["Faites toutes seules avant chaque changement, pour revenir en arrière. Les préférences de la page et OSNMA n'y sont pas. Elles meurent avec la carte.", "Made automatically before each change, to go back. Page preferences and OSNMA are not in them. They die with the card."],
    copie: ["Faire une copie maintenant", "Make a copy now"]
  };
  function p(cle, lg, v) { return P[cle][lg === "en" ? 1 : 0].replace("{date}", v || ""); }

  var T = {
    fr: {
      creer: "Créer une sauvegarde", titre: "Copies gardées sur le boîtier", meta: function (n) { return n + " copie" + (n > 1 ? "s" : "") + " sur le boîtier"; },
      cols: ["Date", "Pourquoi", "Taille", "Où", "Restaurer"], restaurerAria: function (d) { return "Restaurer la sauvegarde du " + d; },
      demande: "à la demande", avantReglage: "avant un changement de réglage", avantConseil: "avant un conseil appliqué", avantCorrection: "avant une correction",
      avant: function (w) { return "avant « " + w + " »"; }, copie: "copie des réglages", automatique: "automatique, chiffrée", echouee: "chiffrée, échouée",
      boitier: "boîtier", depot: "dépôt", boitierDepot: "boîtier et dépôt",
      chiffreeOui: function (h, k) { return "Sauvegarde chiffrée réglée : toutes les " + h + " h, " + k + " gardées."; }, chiffreeNon: "Aucune sauvegarde chiffrée réglée ([backup] dans les réglages) : seules les copies du boîtier existent.",
      dlgTitre: "Créer une sauvegarde des réglages ?",
      dlgTexte: "La copie contient les réglages des récepteurs et de la station, les sorties, la position de référence et les alertes. Elle ne contient aucun mot de passe en clair.",
      pourquoi: "Pourquoi (facultatif)", taille: function (t) { return "Environ " + t + ". La diffusion continue pendant la copie."; },
      creee: "Sauvegarde créée",
      creeeTexte: function (d, h, t, b) {
        return "Sauvegarde du " + d + " à " + h + ", " + t + ", gardée sur le boîtier. " + (b === "started" ? "La sauvegarde chiffrée part aussi maintenant." : b === "running" ? "Une sauvegarde chiffrée était déjà en cours." :
          b === "not_configured" ? "Aucune sauvegarde chiffrée n'est réglée : la copie reste sur le boîtier." : "La sauvegarde chiffrée n'a pas démarré : " + b);
      },
      telecharger: "Télécharger", echec: "La sauvegarde n’a pas démarré", place: "Faire de la place",
      rTitre: "Remettre cette copie ?", rTexte: function (d) { return "Les réglages reviennent à la copie du " + d + ". La Station redémarre (environ 20 s sans diffusion). Ce qui changera (« - » part, « + » revient) :"; },
      rDiffVide: "Aucune différence avec les réglages du moment.", rLecture: "Lecture des différences…", rRemettre: "Remettre cette copie",
      rFait: "Copie remise", rFaitTexte: function (w) { return (w || "Réglages remis") + ". La Station redémarre : la page revient dès qu'elle répond."; }, rRefus: "Copie non remise",
      cTitre: "Sauvegarde chiffrée", cTexte: function (f, x) { return "Cette sauvegarde (" + f + ") se restaure hors de la Station, avec la clé privée gardée à part : " + x + " --restore-backup ARCHIVE --identity CLÉ --to DOSSIER. La Station n'a jamais cette clé."; }, cProgramme: "le programme de la Station",
      journal: "Historique des changements", journalVide: "Aucun changement noté."
    },
    en: {
      creer: "Create a backup", titre: "Copies kept on the box", meta: function (n) { return n + " cop" + (n > 1 ? "ies" : "y") + " on the box"; },
      cols: ["Date", "Why", "Size", "Where", "Restore"], restaurerAria: function (d) { return "Restore the backup of " + d; },
      demande: "on request", avantReglage: "before a settings change", avantConseil: "before an applied advice", avantCorrection: "before a correction",
      avant: function (w) { return "before “" + w + "”"; }, copie: "settings copy", automatique: "automatic, encrypted", echouee: "encrypted, failed",
      boitier: "box", depot: "repository", boitierDepot: "box and repository",
      chiffreeOui: function (h, k) { return "Encrypted backup set: every " + h + " h, " + k + " kept."; }, chiffreeNon: "No encrypted backup set ([backup] in the settings): only the box copies exist.",
      dlgTitre: "Create a settings backup?",
      dlgTexte: "The copy holds the receiver and station settings, the outputs, the reference position and the alerts. It holds no password in clear text.",
      pourquoi: "Why (optional)", taille: function (t) { return "About " + t + ". Broadcasting goes on during the copy."; },
      creee: "Backup created",
      creeeTexte: function (d, h, t, b) {
        return "Backup of " + d + " at " + h + ", " + t + ", kept on the box. " + (b === "started" ? "The encrypted backup is also leaving now." : b === "running" ? "An encrypted backup was already running." :
          b === "not_configured" ? "No encrypted backup is set: the copy stays on the box." : "The encrypted backup did not start: " + b);
      },
      telecharger: "Download", echec: "The backup did not start", place: "Free up space",
      rTitre: "Put this copy back?", rTexte: function (d) { return "The settings go back to the copy of " + d + ". The Station restarts (about 20 s without broadcasting). What will change (“-” goes, “+” comes back):"; },
      rDiffVide: "No difference with the current settings.", rLecture: "Reading the differences…", rRemettre: "Put this copy back",
      rFait: "Copy put back", rFaitTexte: function (w) { return (w || "Settings put back") + ". The Station restarts: the page comes back as soon as it answers."; }, rRefus: "Copy not put back",
      cTitre: "Encrypted backup", cTexte: function (f, x) { return "This backup (" + f + ") is restored outside the Station, with the private key kept apart: " + x + " --restore-backup ARCHIVE --identity KEY --to FOLDER. The Station never has that key."; }, cProgramme: "the Station program",
      journal: "Change history", journalVide: "No change recorded."
    }
  };

  var dejaOuverte = false; // Les relectures périodiques ne doivent pas rouvrir une fenêtre.

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  // Date du dernier téléchargement : lue seulement pour un visiteur connecté.
  function charger(api, outils, identite, statut) {
    var date = statut.then(function (s) { return s && s.logged_in ? lire(api, "/api/vigie/restauration") : null; });
    return Promise.all([lire(api, "/api/settings"), lire(api, "/api/backup"), date]).then(function (r) { return { cfg: r[0], bak: r[1], fic: r[2] }; });
  }

  // ---- « Garder mes réglages », « Restaurer mes réglages »
  var avecMdp = true; // allumé à chaque ouverture de la page
  var page = null, resto = VigieResto.creer({ langue: function () { return page.langue(); }, rendre: function () { page.rendre(); } });
  function garder(lg, d) {
    var R = VigieResto, fic = d.fic;
    return S.card("down", p("garder_t", lg), "", R.pile(R.para(p("garder_x", lg)) +
      R.bascule({ id: "avecMdp", icone: "lock", titre: p("mdp", lg), petit: p(avecMdp ? "mdp_oui" : "mdp_non", lg), actif: avecMdp, fort: avecMdp }) +
      "<div>" + S.btn(p("telecharger", lg), "down", "solid", "var(--ink)", ' id="garderFichier"') + "</div>" +
      (fic ? R.note(fic.dernier_ms ? p("dernier", lg, S.date(fic.dernier_ms, lg)) : p("dernier_non", lg)) : "")), "c6");
  }
  function restaurerCarte(lg) {
    var R = VigieResto;
    var sorte = function (k) { return '<li><span style="font-weight:600;color:var(--ink)">' + esc(p(k, lg)) + '</span><br><span style="font-size:13px;color:var(--mut)">' + esc(p(k + "_x", lg)) + "</span></li>"; };
    return S.card("retry", p("restaurer_t", lg), "", R.pile(R.para(p("restaurer_x", lg)) +
      '<ul style="margin:0;padding-left:20px;display:flex;flex-direction:column;gap:10px;font-size:14px;line-height:1.5">' + sorte("sorte_station") + sorte("sorte_rtkbase") + "</ul><div>" +
      S.btn(p("choisir", lg), "save", "solid", "var(--ink)", ' id="choisirFichier"') + "</div>" + R.note(p("restaurer_n", lg))), "c6");
  }
  // Le fichier arrive en mémoire puis va au navigateur ; la session est demandée d'abord (elle seule ouvre la fenêtre).
  function garderFichier(o) {
    var avec = avecMdp;
    Vigie.session().then(function (ok) {
      if (!ok) { throw new SM.Refus(401, { code: "login_required" }); }
      return fetch("/api/vigie/restauration/export", { method: "POST", credentials: "same-origin", cache: "no-store",
        headers: { "content-type": "application/json" }, body: JSON.stringify({ passwords: avec }) });
    }).then(function (r) {
      if (!r.ok) { return r.json().catch(function () { return null; }).then(function (j) { throw new SM.Refus(r.status, j); }); }
      var m = /filename="([^"]+)"/.exec(r.headers.get("content-disposition") || "");
      return r.blob().then(function (b) {
        var a = document.createElement("a"), u = URL.createObjectURL(b);
        a.href = u; a.download = m ? m[1] : "rtkc-station.json";
        document.body.appendChild(a); a.click(); a.remove();
        setTimeout(function () { URL.revokeObjectURL(u); }, 10000);
        o.rafraichir();
      });
    }).catch(function (e) {
      var lg = o.langue();
      S.ouvrir(o, S.resultatHtml("err", p("telecharger", lg), VigieResto.refus(e, lg), S.fermerBtn(lg, true)));
    });
  }

  function pourquoi(lg, c, journal) {
    var t = T[lg], j = journal.filter(function (l) { return l.backup === c.name; })[0], n = String(c.name || "");
    if (/\.sauvegarde-/.test(n)) {
      var w = j && /: (.+)$/.exec(String(j.what || ""));
      return w ? w[1] : t.demande;
    }
    if (j && j.what) { return t.avant(j.what); }
    if (/\.avant-reglage-/.test(n)) { return t.avantReglage; }
    if (/\.avant-conseil-/.test(n)) { return t.avantConseil; }
    if (/\.avant-correction-/.test(n)) { return t.avantCorrection; }
    return t.copie;
  }
  function lignes(lg, p) {
    var t = T[lg], cfg = p.cfg || {}, journal = Array.isArray(cfg.journal) ? cfg.journal : [];
    var out = (Array.isArray(cfg.copies) ? cfg.copies : []).map(function (c) {
      return { t: S.utc(c.modified_utc), why: pourquoi(lg, c, journal), size: c.size, ou: t.boitier, copie: c.name };
    });
    var bk = p.bak && p.bak.report && Array.isArray(p.bak.report.backups) ? p.bak.report.backups : [];
    bk.forEach(function (b) {
      out.push({ t: S.utc(b.at_utc), why: (b.ok ? t.automatique : t.echouee) + (b.error ? " : " + b.error : ""), size: b.size,
        ou: b.local && b.remote ? t.boitierDepot : b.remote ? t.depot : t.boitier, chiffree: b.file || "?" });
    });
    return out.sort(function (x, y) { return (y.t || 0) - (x.t || 0); });
  }

  function copies(lg, d) {
    var t = T[lg], l = lignes(lg, d), cfg = d.cfg || {}, e = S.etatBloc("sauvegardes", d);
    var bouton = "<div>" + S.btn(p("copie", lg), "plus", "ghost", null, " data-creer") + "</div>";
    // Liste des copies illisible (/api/settings) : « inconnu », jamais « vide ».
    if (e !== "donnees") { return S.bloc("sauvegardes", e, lg, "systeme-sauvegardes.html", "c12") + '<div class="c12">' + bouton + "</div>"; }
    var rows = l.map(function (x, k) {
      var j = x.t !== null ? S.dateHeure(x.t, lg) : "—";
      return '<tr><td class="m">' + esc(j) + '</td><td style="white-space:normal;overflow-wrap:anywhere">' + esc(x.why) + '</td><td class="m">' + esc(S.taille(x.size, lg)) + "</td><td>" + esc(x.ou) +
        '</td><td><button type="button" class="ib" data-restaurer="' + k + '" aria-label="' + esc(t.restaurerAria(j)) + '">' + S.ico("retry", 18) + "</button></td></tr>";
    });
    return S.card("disk", p("copies_t", lg), t.meta((cfg.copies || []).length), VigieResto.pile(VigieResto.para(p("copies_x", lg)) + S.tbl(t.cols, rows, 620) + bouton), "c12");
  }

  function chiffreeCarte(lg, d) {
    var t = T[lg], b = d.bak;
    return S.card("lock", t.cTitre, "", VigieResto.para(b && b.configured ? t.chiffreeOui(b.every_h, b.keep) : t.chiffreeNon), "c12");
  }

  function journalCarte(lg, p) {
    var t = T[lg], j = p.cfg && Array.isArray(p.cfg.journal) ? p.cfg.journal.slice().reverse().slice(0, 20) : [];
    var rows = j.map(function (l) {
      var at = S.utc(l.at_utc);
      return '<div style="display:flex;gap:12px;align-items:baseline;padding:10px 0;border-top:1px solid var(--line)"><span style="font-family:' + S.MONO + ';font-size:12px;color:var(--mut);flex:0 0 130px">' +
        esc(at !== null ? S.dateHeure(at, lg) : "—") + '</span><span style="font-size:13.500px;line-height:1.5;color:var(--ink2)">' + esc(l.what || "") + "</span></div>";
    }).join("");
    return S.card("clock", t.journal, "", rows || '<p style="margin:0;font-size:14px;color:var(--ink2)">' + esc(t.journalVide) + "</p>", "c12");
  }

  function contenu(lg, d, o) {
    page = o;
    if (resto.actif()) { return resto.html(lg); }
    var x = d.page || {};
    var html = S.pageHead(p("h1", lg), p("intro", lg), "") + '<div class="g">' + garder(lg, x) + restaurerCarte(lg) + copies(lg, x) + "</div>" +
      "\n<!-- vigie:ajouts -->\n" + '<div class="g" style="margin-top:16px">' + journalCarte(lg, x) + chiffreeCarte(lg, x) + "</div>";
    return S.inks(S.svgvars(html));
  }

  function telecharger(nom) {
    Vigie.session().then(function (ok) { if (ok) { prendre(nom); } }, function () { /* Station injoignable : dite par la page */ });
  }
  function prendre(nom) {
    var a = document.createElement("a");
    a.href = "/api/vigie/sauvegarde?name=" + encodeURIComponent(nom);
    a.setAttribute("download", nom);
    document.body.appendChild(a);
    a.click();
    a.remove();
  }

  function creer(o, d) {
    var lg = o.langue(), t = T[lg];
    var cfg = d.page && d.page.cfg, last = cfg && Array.isArray(cfg.copies) && cfg.copies[0];
    var corps = "<p>" + esc(t.dlgTexte) + '</p><div class="fg" style="margin-top:14px">' + S.field(t.pourquoi, "", { id: "sauvePourquoi", attr: ' maxlength="200" autocomplete="off"' }) + "</div>" +
      '<p style="font-size:12.5px;color:var(--mut)">' + esc(t.taille(last ? S.taille(last.size, lg) : "1 Ko")) + "</p>";
    S.ouvrir(o, S.fenetreHtml(t.dlgTitre, corps, S.annulerBtn(lg) + S.btn(t.creer, "plus", "solid", "var(--ink)", " data-ok")), function (dlg) {
      var ok = dlg.querySelector("[data-ok]"), champ = dlg.querySelector("#sauvePourquoi");
      champ.addEventListener("keydown", function (ev) { if (ev.key === "Enter") { ev.preventDefault(); ok.click(); } });
      ok.addEventListener("click", function () {
        ok.disabled = true;
        o.api("/api/vigie/sauvegarde", { methode: "POST", corps: { why: champ.value.trim() } }).then(function (r) {
          var at = S.utc(r.at_utc) || Date.now();
          S.ouvrir(o, S.resultatHtml("ok", t.creee, t.creeeTexte(S.date(at, lg), S.heureMinute(new Date(at)), S.taille(r.size, lg), r.backup),
            S.btn(t.telecharger, "down", "ghost", null, " data-telecharger") + S.fermerBtn(lg, true)), function (r2) {
            r2.querySelector("[data-telecharger]").addEventListener("click", function () { telecharger(r.name); });
          });
        }, function (e) {
          S.ouvrir(o, S.resultatHtml("err", t.echec, S.message(e), S.fermerBtn(lg) + S.lienBtn(t.place, o.adresse("systeme-disques.html") + "#place", "trash", "var(--ink)")));
        });
      });
    });
  }

  function differences(o, box, nom) {
    var t = T[o.langue()];
    box.textContent = t.rLecture;
    box.dataset.copie = nom;
    o.api("/api/settings/copy-diff?name=" + encodeURIComponent(nom)).then(function (r) {
      if (box.dataset.copie !== nom) { return; }
      var l = r && Array.isArray(r.lines) ? r.lines : [];
      box.innerHTML = l.length ? l.slice(0, 200).map(function (y) {
        return '<span style="color:var(--' + (y.k === "+" ? "okt" : "errt") + ')">' + esc(y.k) + " " + esc(y.l) + "</span>";
      }).join("\n") : esc(t.rDiffVide);
    }, function (e) { if (box.dataset.copie === nom) { box.textContent = S.message(e); } });
  }

  function comparer(o, copies) {
    var lg = o.langue(), fr = lg === "fr", t = T[lg];
    var options = copies.map(function (x) { return "<option>" + esc(x.copie) + "</option>"; }).join("");
    var titre = fr ? "Comparer les réglages" : "Compare settings";
    var corps = '<label class="fd">' + esc(t.copie) + '<select data-copie>' + options + '</select></label>' +
      '<p>' + (fr ? "− réglages actuels, + copie choisie" : "− current settings, + selected copy") + '</p><pre data-diff></pre>';
    S.ouvrir(o, S.fenetreHtml(titre, corps, S.btn(t.telecharger, "down", "ghost", null, " data-telecharger") + S.fermerBtn(lg, true)), function (dlg) {
      var liste = dlg.querySelector("[data-copie]");
      function lire() { differences(o, dlg.querySelector("[data-diff]"), liste.value); }
      liste.addEventListener("change", lire);
      dlg.querySelector("[data-telecharger]").addEventListener("click", function () { telecharger(liste.value); });
      lire();
    });
  }

  function restaurer(o, x) {
    var lg = o.langue(), t = T[lg], d = x.t !== null ? S.dateHeure(x.t, lg) : "—";
    if (x.chiffree) {
      // Commande à taper : nom réel de l'exécutable de la Station (/api/system), lu à l'ouverture.
      var montrer = function (sys) {
        var m = /([^/]+)$/.exec(String((sys && sys.executable) || ""));
        S.ouvrir(o, S.resultatHtml("warn", t.cTitre, t.cTexte(x.chiffree, m ? m[1] : t.cProgramme), S.fermerBtn(lg, true)));
      };
      o.api("/api/system").then(montrer, function () { montrer(null); });
      return;
    }
    S.ouvrir(o, S.fenetreHtml(t.rTitre, "<p>" + esc(t.rTexte(d)) + '</p><div data-diff style="font-family:' + S.MONO + ';font-size:12.5px;color:var(--ink2);max-height:240px;overflow:auto;white-space:pre-wrap;border:1px solid var(--line);border-radius:10px;padding:10px">' + esc(t.rLecture) + "</div>",
      S.annulerBtn(lg) + S.btn(t.rRemettre, "retry", "solid", "var(--ink)", " data-ok")), function (dlg) {
      differences(o, dlg.querySelector("[data-diff]"), x.copie);
      dlg.querySelector("[data-ok]").addEventListener("click", function (ev) {
        ev.currentTarget.disabled = true;
        o.api("/api/settings/apply", { methode: "POST", corps: { change: { op: "config_restore", name: x.copie } } }).then(function (r) {
          S.ouvrir(o, S.resultatHtml("ok", t.rFait, t.rFaitTexte(r && r.what), S.fermerBtn(lg, true)));
        }, function (e) {
          S.ouvrir(o, S.resultatHtml("err", t.rRefus, S.message(e), S.fermerBtn(lg, true)));
        });
      });
    });
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    page = o;
    if (resto.actif()) { resto.brancher(main); return; }
    main.querySelector("#avecMdp").addEventListener("click", function () { avecMdp = !avecMdp; o.rendre(); });
    main.querySelector("#garderFichier").addEventListener("click", function () { garderFichier(o); });
    main.querySelector("#choisirFichier").addEventListener("click", function () { resto.choisir(); });
    var c = main.querySelector("[data-creer]");
    if (c) { c.addEventListener("click", function () { creer(o, d); }); }
    var l = lignes(o.langue(), d.page || {});
    main.querySelectorAll("[data-restaurer]").forEach(function (b) {
      b.addEventListener("click", function () { var x = l[Number(b.getAttribute("data-restaurer"))]; if (x) { restaurer(o, x); } });
    });
    derniers = { o: o, d: d };
    if (!dejaOuverte) { atteindre(); }
  }
  // Adresse « #creer » prise sans recharger la page (lien de la même page) : la fenêtre s'ouvre aussitôt ; la
  // page n'est plus rebranchée à chaque relecture (rendu partiel), elle ne l'attend donc pas.
  var derniers = null;
  function atteindre() {
    if (!derniers || !/^#(creer|comparer|chiffree)$/.test(location.hash)) { return; }
    dejaOuverte = true;
    var o = derniers.o, d = derniers.d, lg = o.langue(), t = T[lg];
    if (location.hash === "#creer") { creer(o, d); return; }
    var l = lignes(lg, d.page || {});
    if (location.hash === "#chiffree") {
      // Montrer les consignes hors Station, même sans archive disponible.
      restaurer(o, l.find(function (x) { return x.chiffree; }) || { chiffree: "ARCHIVE", t: null });
      return;
    }
    var copies = l.filter(function (x) { return x.copie; });
    if (copies.length) { comparer(o, copies); }
    else { S.ouvrir(o, S.resultatHtml("warn", t.titre, lg === "fr" ? "Aucune copie accessible." : "No copy available.", S.fermerBtn(lg, true))); }
  }
  window.addEventListener("hashchange", atteindre);

  Vigie.page({ onglet: "systeme.html", sous: "systeme-sauvegardes.html", titre: { fr: "Système", en: "System" }, intervalle: 15000, injoignable: false,
    charger: charger, contenu: contenu, brancher: brancher });
})();
