// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Réglages », sous-onglet « Données ». Design : dessin
// reglages-donnees.html (générateur complements.py, donnees). Données et écriture :
// /api/vigie/settings (réglages propres au C, vigie.json, sans redémarrage) : historiques (courbes
// au-delà de 24 h), journal_acces (journal des accès à la page), duree_jours (1 à 182 jours ; le
// journal des accès en garde 30 au plus). Couper un réglage efface ce qu'il avait gardé (RGPD,
// AGENTS.md § 5) ; la purge suit la durée choisie, tout de suite puis chaque nuit. Le panneau
// « Valeur refusée » du dessin montre la dernière valeur refusée depuis l'ouverture de la page
// (sinon : aucune).
/* global Vigie, VR */
(function () {
  "use strict";
  var MAX = 182, ACCES_MAX = 30;
  var refusee = null; // dernière valeur de durée refusée {v, texte}
  var envoi = false;
  var T = {
    fr: {
      h1: "Données", sous: "Ce que la station garde en plus de ce qu’il faut pour diffuser. Rien de personnel n’est gardé sans votre accord.",
      gardees: "Données gardées", rien: "rien n’est gardé pour l’instant", garde: function (l) { return l.join(" et ") + " gardés"; },
      histo: "Historiques", histoTxt: "Garde les courbes et les chiffres au-delà des dernières 24 heures : signal, disponibilité, coupures, machine. Sans eux, les pages montrent seulement les dernières 24 heures. Les couper efface ceux déjà gardés.",
      acces: "Journal des accès", accesTxt: "Note chaque connexion à cette page, son adresse et ce qui a été changé. Utile si plusieurs personnes gèrent la station. Le couper efface le journal. À indiquer dans votre politique de confidentialité.",
      actif: "activé", coupe: "coupé", defOn: "Activé par défaut", defOff: "Désactivé par défaut",
      duree: "Durée de conservation", dureeTxt: "Combien de temps les historiques et le journal des accès (" + ACCES_MAX + " jours au plus) sont gardés. Au-delà, ils sont effacés chaque nuit.",
      jours: "Durée (jours)", hint: "Entre 1 et " + MAX + " jours.", trop: function (v) { return v + " jours, c’est trop : " + MAX + " jours au plus."; },
      mauvais: function (v) { return "« " + v + " » : un nombre entier de jours, entre 1 et " + MAX + "."; }, auPlus: MAX + " jours au plus",
      fixe: "Ce qui ne change pas", l1: "La diffusion aux rovers", l2: "Les fichiers RINEX et RTCM (leur durée se règle avec chaque enregistrement, dans Réglages › Récepteur)", l3: "Les dernières 24 heures, toujours affichées",
      refus: "Valeur refusée", refusMeta: "dernière refusée", aucune: "Aucune valeur refusée depuis l’ouverture de la page.",
      aucun: "Aucun changement.", n: function (k) { return k > 1 ? k + " changements à enregistrer." : "1 changement à enregistrer."; }, corriger: "Corrigez la durée avant d’enregistrer.",
      enregistrer: "Enregistrer", ok: "Enregistré.", reste: "Les dernières modifications restent à enregistrer.",
      nonConfirme: "Enregistrement non confirmé par la station.", plus: "Message"
    },
    en: {
      h1: "Data", sous: "What the station keeps beyond what broadcasting needs. Nothing personal is kept without your consent.",
      gardees: "Data kept", rien: "nothing is kept for now", garde: function (l) { return l.join(" and ") + " kept"; },
      histo: "History", histoTxt: "Keeps curves and figures beyond the last 24 hours: signal, availability, outages, machine. Without it, pages only show the last 24 hours. Turning it off erases what was kept.",
      acces: "Access log", accesTxt: "Records each sign-in to this page, its address and what was changed. Useful if several people manage the station. Turning it off erases the log. Mention it in your privacy policy.",
      actif: "on", coupe: "off", defOn: "On by default", defOff: "Off by default",
      duree: "Retention period", dureeTxt: "How long history and the access log (" + ACCES_MAX + " days at most) are kept. Beyond that, they are erased every night.",
      jours: "Period (days)", hint: "Between 1 and " + MAX + " days.", trop: function (v) { return v + " days is too long: " + MAX + " days at most."; },
      mauvais: function (v) { return "“" + v + "”: a whole number of days, between 1 and " + MAX + "."; }, auPlus: MAX + " days at most",
      fixe: "What does not change", l1: "Broadcasting to rovers", l2: "RINEX and RTCM files (their period is set with each recording, in Settings › Receiver)", l3: "The last 24 hours, always shown",
      refus: "Refused value", refusMeta: "last refused", aucune: "No value refused since the page was opened.",
      aucun: "No change.", n: function (k) { return k > 1 ? k + " changes to save." : "1 change to save."; }, corriger: "Fix the period before saving.",
      enregistrer: "Save", ok: "Saved.", reste: "Your latest changes are still unsaved.",
      nonConfirme: "Save not confirmed by the station.", plus: "Message"
    }
  };
  function verifier(lg, v) {
    var n = VR.lireNombre(v);
    if (n === null || Math.floor(n) !== n || n < 1) { return T[lg].mauvais(v); }
    if (n > MAX) { return T[lg].trop(v); }
    return null;
  }
  function ligne(t, cle, titre, texte, on, def) {
    return '<div class="reg">' + VR.sw(on, titre + " : " + (on ? t.actif : t.coupe), ' data-sw="' + cle + '"') +
      '<div style="flex:1 1 auto;min-width:0"><div class="rgt">' + VR.esc(titre) + '</div><div class="rgx">' + VR.esc(texte) + '</div></div><span class="etq" style="flex:none">' + VR.esc(def) + "</span></div>";
  }
  function contenu(lg, d) {
    var t = T[lg], s = d.page.vg || {};
    var h = String(VR.val("d:historiques", !!s.historiques)) === "true", j = String(VR.val("d:journal_acces", !!s.journal_acces)) === "true";
    var dv = VR.val("d:duree_jours", String(s.duree_jours || MAX)), err = VR.modifie("d:duree_jours", String(s.duree_jours || MAX)) ? verifier(lg, dv) : null;
    var n = ["d:historiques", "d:journal_acces", "d:duree_jours"].filter(function (k) {
      var reel = k === "d:duree_jours" ? String(s.duree_jours || MAX) : String(!!s[k.slice(2)]);
      return VR.modifie(k, reel);
    }).length;
    var l = [];
    if (s.historiques) { l.push(lg === "fr" ? "historiques" : "history"); }
    if (s.journal_acces) { l.push(lg === "fr" ? "journal des accès" : "access log"); }
    var html = VR.ph(t.h1, t.sous, "") + '<div class="g">' +
      VR.card("c8", VR.panelHead("db", t.gardees, l.length ? t.garde(l) : t.rien) +
        ligne(t, "historiques", t.histo, t.histoTxt, h, t.defOn) + ligne(t, "journal_acces", t.acces, t.accesTxt, j, t.defOff) +
        '<div class="reg"><span style="width:38px;flex:none"></span><div style="flex:1 1 auto;min-width:0"><div class="rgt">' + VR.esc(t.duree) + '</div><div class="rgx">' + VR.esc(t.dureeTxt) +
        '</div><div class="fg" style="margin-top:12px;max-width:320px">' + VR.fd({ label: t.jours, value: dv, k: "d:duree_jours", hint: err || t.hint, bad: !!err, mod: VR.modifie("d:duree_jours", String(s.duree_jours || MAX)), attrs: ' inputmode="numeric"' }) +
        '</div></div><span class="etq" style="flex:none">' + VR.esc(t.auPlus) + "</span></div>") +
      VR.card("c4", VR.panelHead("eye", t.fixe) + '<ul style="margin:0;padding-left:20px;font-size:14px;line-height:1.75;color:var(--ink2)"><li>' + VR.esc(t.l1) + "</li><li>" + VR.esc(t.l2) + "</li><li>" + VR.esc(t.l3) + "</li></ul>") +
      VR.card("c12", VR.panelHead("warn", t.refus, refusee ? t.refusMeta : "") + (refusee
        ? '<div class="fg" style="max-width:320px">' + VR.fd({ label: t.jours, value: refusee.v, ro: true, bad: true, hint: refusee.texte }) + "</div>"
        : VR.p(t.aucune, "margin:0;font-size:14px;color:var(--mut)"))) +
      '</div><div class="save"><span style="flex:1 1 auto;font-size:14px;color:var(--ink2)">' + VR.esc(err ? t.corriger : n ? t.n(n) : t.aucun) + "</span>" +
      (err ? VR.btn(t.enregistrer, "check", "off") : VR.btn(t.enregistrer, "check", envoi ? "off" : "pri", ' data-ra="enregistrer"')) + "</div>";
    return VR.inks(html) + "\n<!-- vigie:ajouts -->\n" + '<div class="g">' + VR.card("c12", VR.panelHead("sliders", t.plus) + VR.zoneMessage()) + "</div>";
  }
  function brancher(main, d, o) {
    var lg = o.langue(), s = d.page.vg || {};
    var inp = main.querySelector('[data-k="d:duree_jours"]');
    // Noter la durée dès la frappe, même si la réponse arrive avant la perte du focus.
    VR.brancherChamps(main, o, function () {
      var b = main.querySelector('[data-ra="enregistrer"]');
      if (b) { b.disabled = envoi || !!verifier(lg, inp.value); }
    });
    if (inp) {
      inp.addEventListener("change", function () {
        var e = verifier(lg, inp.value);
        if (e) { refusee = { v: inp.value, texte: e }; }
      });
    }
    main.querySelectorAll("[data-sw]").forEach(function (el) {
      VR.brancherSwitch(el, function () {
        var k = "d:" + el.getAttribute("data-sw"), reel = !!s[el.getAttribute("data-sw")], cur = String(VR.val(k, reel)) === "true";
        if (!cur === reel) { delete VR.brouillon[k]; } else { VR.brouillon[k] = String(!cur); }
        o.rendre();
      });
    });
    main.querySelectorAll('[data-ra="enregistrer"]').forEach(function (b) {
      b.addEventListener("click", function () {
        if (envoi) { return; }
        var corps = {}, br = VR.brouillon;
        if ("d:historiques" in br) { corps.historiques = br["d:historiques"] === "true"; }
        if ("d:journal_acces" in br) { corps.journal_acces = br["d:journal_acces"] === "true"; }
        if ("d:duree_jours" in br) { corps.duree_jours = Number(VR.lireNombre(br["d:duree_jours"])); }
        if (!Object.keys(corps).length) { VR.annoncer(o, T[lg].aucun, ""); return; }
        var soumis = Object.assign({}, br);
        envoi = true;
        VR.ecrire(o, lg, "/api/vigie/settings", corps).then(function (reglages) {
          envoi = false;
          // Le POST renvoie les réglages relus. Une seconde lecture différerait
          // le compteur tant que le champ de durée garde le focus.
          if (!reglages || Object.keys(corps).some(function (nom) { return reglages[nom] !== corps[nom]; })) {
            VR.annoncer(o, T[lg].nonConfirme, "err");
            return;
          }
          // Une valeur revenue à son état initial a disparu du brouillon. Après
          // validation de l'envoi précédent, elle devient un nouveau changement.
          Object.keys(corps).forEach(function (nom) {
            var k = "d:" + nom;
            if (br[k] === soumis[k]) { delete br[k]; }
            else if (!(k in br)) { br[k] = String(s[nom]); }
          });
          Object.assign(s, reglages);
          var reste = Object.keys(br).some(function (k) { return k.indexOf("d:") === 0; });
          VR.annoncer(o, reste ? T[lg].reste : T[lg].ok, reste ? "" : "ok");
        }, function () { envoi = false; o.rendre(); });
      });
    });
  }
  Vigie.page({
    onglet: "reglages.html", sous: "reglages-donnees.html", titre: { fr: "Réglages", en: "Settings" }, intervalle: 0,
    charger: function (api) { return api("/api/vigie/settings").then(function (r) { return { vg: r }; }); },
    contenu: contenu, brancher: brancher
  });
})();
