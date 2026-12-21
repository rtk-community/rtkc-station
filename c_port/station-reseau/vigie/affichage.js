// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : menu « Affichage » (langue, thème, couleurs pour daltoniens,
// animations). Repris du script des dessins (vigie.js) ; seuls changent les noms sous lesquels les
// choix sont gardés sur l'appareil (rtkc.lang, rtkc.theme, rtkc.daltonien, rtkc.animations, comme les
// pages du hub C) et l'état est remis après chaque rendu d'une page (événement « vigie:rendu » de
// coquille.js). Rien n'est envoyé à la Station : ces choix restent dans le navigateur.
(function () {
  "use strict";
  var OLD = "vigie-affichage";
  var root = document.documentElement;
  var s = { en: false, light: false, cb: false, still: false };
  function get(k) { try { return localStorage.getItem(k); } catch (e) { return null; } }
  function put(k, v) { try { localStorage.setItem(k, v); } catch (e) { } }
  try { var saved = JSON.parse(get(OLD) || "null"); if (saved) { s = Object.assign(s, saved); } } catch (e) { }
  var lang = get("rtkc.lang"), theme = get("rtkc.theme"), cb = get("rtkc.daltonien"), anim = get("rtkc.animations");
  if (lang === "fr" || lang === "en") { s.en = lang === "en"; }
  if (theme === "light" || theme === "dark") { s.light = theme === "light"; }
  if (cb === "1" || cb === "0") { s.cb = cb === "1"; }
  if (anim === "off" || anim === "on") { s.still = anim === "off"; }
  var open = false;
  function save() {
    put("rtkc.lang", s.en ? "en" : "fr"); put("rtkc.theme", s.light ? "light" : "dark");
    put("rtkc.daltonien", s.cb ? "1" : "0"); put("rtkc.animations", s.still ? "off" : "on");
    put(OLD, JSON.stringify(s));
  }
  var pressed = { fr: function () { return !s.en; }, en: function () { return s.en; }, dark: function () { return !s.light; },
    light: function () { return s.light; }, cb: function () { return s.cb; }, still: function () { return s.still; } };
  function apply() {
    root.lang = s.en ? "en" : "fr";
    document.querySelectorAll(".app").forEach(function (el) {
      el.classList.toggle("cb", s.cb); el.classList.toggle("still", s.still); el.classList.toggle("light", s.light);
    });
    document.querySelectorAll("[data-lang]").forEach(function (el) { el.hidden = (el.getAttribute("data-lang") === "en") !== s.en; });
    document.querySelectorAll("[data-menu]").forEach(function (el) { el.hidden = !open; });
    document.querySelectorAll("[data-act=menu]").forEach(function (el) { el.setAttribute("aria-expanded", open ? "true" : "false"); });
    document.querySelectorAll("[data-p]").forEach(function (el) { el.setAttribute("aria-pressed", pressed[el.getAttribute("data-p")]() ? "true" : "false"); });
  }
  var acts = {
    menu: function () { open = !open; },
    fr: function () { s.en = false; save(); }, en: function () { s.en = true; save(); },
    dark: function () { s.light = false; save(); }, light: function () { s.light = true; save(); },
    cb: function () { s.cb = !s.cb; save(); }, still: function () { s.still = !s.still; save(); }
  };
  document.addEventListener("click", function (ev) {
    var b = ev.target.closest("[data-act]");
    if (b) { ev.preventDefault(); acts[b.getAttribute("data-act")](); apply(); return; }
    if (open && !ev.target.closest("[data-menu]")) { open = false; apply(); }
  });
  document.addEventListener("keydown", function (ev) { if (ev.key === "Escape" && open) { open = false; apply(); } });
  // Pages écrites par coquille.js : l'état de l'affichage est remis après chaque rendu.
  document.addEventListener("vigie:rendu", apply);
  apply();
})();
