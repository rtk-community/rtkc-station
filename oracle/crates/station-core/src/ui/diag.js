/*
 * Station de RTK Community : bilan détaillé de l'onglet Diagnostics (11/11) — Récepteur, Réseau,
 * Micro-ordinateur, Journaux, rapport à envoyer au support. Se dessine dans #diag, sous les
 * diagnostics des agents. Lit GET api/diagnostics toutes les 30 s ; les journaux par
 * GET api/diagnostics/logs (station, service, noyau), relus toutes les 5 s en mode « suivre ».
 * Chaque ligne : icône et libellé de gravité (jamais la couleur seule), depuis quand, cause
 * probable, ce qu'il faut vérifier.
 */
(function () {
  'use strict';
  const root = () => document.getElementById("diag");
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const LV = {
    critical: ["error", "✕", "critique"], warning: ["warn", "▲", "attention"], info: ["info", "ℹ", "information"],
    ok: ["ok", "✓", "bon"], unknown: ["unk", "?", "non mesurable"],
  };
  const PANES = [["recepteur", "Récepteur"], ["reseau", "Réseau"], ["machine", "Micro-ordinateur"], ["journaux", "Journaux"]];
  const SOURCES = [["station", "Station (depuis son démarrage)"], ["service", "Service (journal système)"], ["kernel", "Noyau"]];
  const S = { data: null, pane: "recepteur", source: "station", level: "info", q: "", n: 300, all: false, follow: true, logs: null, err: null, etats: null, evt: null };
  try { S.pane = localStorage.getItem("rtkc.diag.pane") || S.pane; } catch (e) { /* stockage indisponible */ }

  const CSS = `
  #diag { margin-top: 18px; }
  #diag h3 { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
  #diag .rep { margin-left: auto; font-size: .88rem; font-weight: 400; padding: 5px 12px; border-radius: 6px; border: 1px solid color-mix(in srgb, var(--accent) 45%, transparent); background: color-mix(in srgb, var(--accent) 14%, var(--surface)); color: var(--link); font-weight: 600; text-decoration: none; }
  .diag-subs #diag .panes { display: none; }
  #diag .panes { display: flex; gap: 6px; flex-wrap: wrap; margin: 6px 0 10px; }
  #diag .panes button { font: inherit; padding: 4px 12px; border-radius: 99px; border: 1px solid var(--line); background: transparent; color: var(--ink); cursor: pointer; display: inline-flex; gap: 6px; align-items: center; }
  #diag .panes button[aria-selected="true"] { border-color: var(--ink); font-weight: 600; }
  #diag .n { font-size: .72rem; padding: 0 6px; border-radius: 99px; color: #fff; font-weight: 600; }
  #diag .n.error { background: var(--err); } #diag .n.warn { background: var(--warn); }
  #diag .card { border: 1px solid var(--line); border-radius: 10px; padding: 8px 12px; margin: 8px 0; }
  #diag .card h4 { margin: 0 0 4px; font-size: 1rem; }
  #diag ul.checks { list-style: none; margin: 0; padding: 0; }
  #diag ul.checks > li { padding: 6px 0; border-bottom: 1px solid var(--line); }
  #diag ul.checks > li:last-child { border-bottom: 0; }
  #diag .row { display: flex; gap: 8px; align-items: baseline; flex-wrap: wrap; }
  #diag .ico { font-weight: 700; width: 1.1em; text-align: center; flex: none; }
  #diag .ico.error { color: var(--crit-ink); } #diag .ico.warn { color: var(--warn-ink); } #diag .ico.ok { color: var(--good-ink); } #diag .ico.info { color: var(--accent); } #diag .ico.unk { color: var(--muted); }
  #diag .t { font-weight: 600; } #diag .lvl { font-size: 12px; text-transform: uppercase; letter-spacing: .04em; color: var(--muted); }
  #diag .since { margin-left: auto; color: var(--muted); font-size: .8rem; white-space: nowrap; }
  #diag .d { margin: 2px 0 0 1.6em; font-size: .9rem; overflow-wrap: anywhere; }
  #diag .why { margin: 4px 0 0 1.6em; font-size: .88rem; }
  #diag .why ul { margin: 2px 0 0 18px; padding: 0; }
  #diag .mut { color: var(--muted); font-size: .85rem; }
  #diag table.tb { width: 100%; border-collapse: collapse; font-size: .85rem; margin-top: 6px; }
  #diag table.tb td, #diag table.tb th { text-align: left; padding: 3px 6px; border-bottom: 1px solid var(--line); vertical-align: top; overflow-wrap: anywhere; }
  #diag table.tb th { color: var(--muted); font-weight: 500; }
  #diag .ctl { display: flex; gap: 8px; flex-wrap: wrap; align-items: end; margin: 6px 0; }
  #diag .ctl label { display: flex; flex-direction: column; font-size: .85rem; color: var(--muted); gap: 2px; }
  #diag .ctl label.r1 { flex-direction: row; align-items: center; gap: 6px; color: var(--ink); }
  #diag .ctl input, #diag .ctl select { font: inherit; padding: 5px 8px; border-radius: 8px; border: 1px solid var(--muted); background: var(--card, var(--panel)); color: var(--ink); }
  #diag .ctl a { font-size: .9rem; padding: 5px 12px; border-radius: 6px; border: 1px solid color-mix(in srgb, var(--accent) 45%, transparent); color: var(--link); text-decoration: none; }
  #diag .log { max-height: 460px; overflow: auto; border: 1px solid var(--line); border-radius: 8px; margin-top: 6px; }
  #diag .log table { width: 100%; border-collapse: collapse; font-family: ui-monospace, monospace; font-size: .76rem; }
  #diag .log td { padding: 2px 6px; border-bottom: 1px solid var(--line); vertical-align: top; overflow-wrap: anywhere; }
  #diag .log td.tm { color: var(--muted); white-space: nowrap; } #diag .log td.l { white-space: nowrap; font-weight: 600; }
  #diag .log tr.error td.l { color: var(--crit-ink); } #diag .log tr.warn td.l { color: var(--warn-ink); }
  #diag .note { margin: 6px 0; padding: 6px 10px; border-radius: 8px; border-left: 3px solid var(--warn); background: color-mix(in srgb, var(--warn) 8%, transparent); font-size: .9rem; }
  @media (max-width: 560px) { #diag .since { margin-left: 1.6em; } }
  #diag .etats { margin: 0 0 12px; } #diag .etats h4 { margin: 0 0 6px; font-size: 15px; } #diag .etats ul { list-style: none; padding: 0; margin: 0; }
  #diag .etats li { padding: 6px 0; border-bottom: 1px solid var(--line); } #diag .etats .row { display: flex; gap: 10px; align-items: center; flex-wrap: wrap; }
  #diag details.goodfold { margin: 4px 0 8px; } #diag details.goodfold > summary { font-size: 13px; }
  `;

  const when = (ms) => ms ? new Date(ms).toLocaleString("fr", { day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit" }) : "";
  const bad = (cs) => (cs || []).filter((c) => c.level === "critical" || c.level === "warning");
  const worst = (cs) => (cs || []).some((c) => c.level === "critical") ? "error" : "warn";

  function check(c) {
    const [cls, ic, lbl] = LV[c.level] || LV.unknown;
    const why = c.cause || (c.check || []).length
      ? `<details class="why"${c.level === "critical" || c.level === "warning" ? " open" : ""}><summary class="mut">Cause probable et vérifications</summary>
          ${c.cause ? `<div><b>Cause probable :</b> ${esc(c.cause)}</div>` : ""}
          ${(c.check || []).length ? `<div><b>À vérifier :</b><ul>${c.check.map((x) => `<li>${esc(x)}</li>`).join("")}</ul></div>` : ""}
          ${c.source === "agents" ? `<div class="mut">Constat repris des agents (voir ci-dessus).</div>` : ""}</details>`
      : "";
    return `<li data-key="${esc(c.key)}"><div class="row"><span class="ico ${cls}" aria-hidden="true">${ic}</span><span class="t">${esc(c.title)}</span><span class="lvl">${esc(lbl)}</span>${c.since_ms ? `<span class="since">depuis le ${esc(when(c.since_ms))}</span>` : ""}</div>
      <div class="d">${esc(c.detail)}</div>${why}</li>`;
  }
  // Ce qui est « bon » est replié par défaut (une ligne) ; seul ce qui demande attention est ouvert.
  const list = (cs) => {
    const all = cs || [], hot = (c) => c.level === "critical" || c.level === "warning";
    const att = all.filter(hot), rest = all.filter((c) => !hot(c)), good = rest.filter((c) => c.level === "ok").length;
    const lbl = good === rest.length ? `${good} contrôle${good > 1 ? "s" : ""} bon${good > 1 ? "s" : ""}` : `${rest.length} autre${rest.length > 1 ? "s" : ""} contrôle${rest.length > 1 ? "s" : ""} (bons ou non mesurables)`;
    return `${att.length ? `<ul class="checks">${att.map(check).join("")}</ul>` : ""}${rest.length ? `<details class="goodfold"><summary class="mut">${lbl} : ${esc(rest.map((c) => c.title).join(", "))}</summary><ul class="checks">${rest.map(check).join("")}</ul></details>` : ""}`;
  };

  function paneReceivers(d) {
    const rs = d.receivers || [];
    if (!rs.length) return `<p class="mut">Aucun récepteur déclaré.</p>`;
    return rs.map((r) => {
      const u = r.usb ? ` · USB ${esc(r.usb.port)}${r.usb.product ? ` (${esc(r.usb.product)})` : ""}` : "";
      const ev = (r.events || []).map((e) => `<li>${esc(when(e.at_ms))} — ${esc(e.text)}</li>`).join("");
      // Un récepteur sans constat reste replié (une ligne) : la page ne s'allonge que pour ce qui ne va pas.
      const bad = (r.checks || []).filter((c) => c.level === "critical" || c.level === "warning").length;
      return `<details class="card" data-key="${esc(r.id)}" ${rs.length < 2 || (bad && r === rs.find((x) => (x.checks || []).some((c) => c.level === "critical" || c.level === "warning"))) ? "open" : ""}><summary><h4 style="display:inline">Récepteur ${esc(r.id)} <span class="mut" style="font-weight:400">${esc(r.label || "")}${u}</span></h4> <span class="mut">${bad ? `${bad} problème(s) relevé(s)` : "rien à signaler"}</span></summary>${list(r.checks)}
        ${ev ? `<details><summary class="mut">Événements (${(r.events || []).length})</summary><ul>${ev}</ul></details>` : ""}</details>`;
    }).join("");
  }

  function paneNetwork(d) {
    const n = d.network || {};
    const ifs = (n.interfaces || []).map((i) => `<tr><td>${esc(i.name)}${i.wireless ? " (Wi-Fi)" : ""}</td><td>${i.state === "up" ? "active" : "inactive"}</td><td>${esc((i.addresses || []).join(", ") || "—")}</td></tr>`).join("");
    const pr = (n.probes || []).map((p) => `<tr><td>${esc(p.name)}</td><td>${esc(p.host)}:${esc(p.port)}</td><td>${p.dns_ms !== null && p.dns_ms !== undefined ? esc(p.dns_ms) + " ms" : esc(p.dns_error || "—")}</td><td>${p.tcp_ms !== null && p.tcp_ms !== undefined ? esc(p.tcp_ms) + " ms" : esc(p.tcp_error || "—")}</td></tr>`).join("");
    return `<div class="card">${list(n.checks)}</div>
      <details><summary class="mut">Interfaces et essais de connexion</summary>
        <table class="tb"><thead><tr><th>Interface</th><th>État</th><th>Adresses</th></tr></thead><tbody>${ifs || '<tr><td colspan="3">—</td></tr>'}</tbody></table>
        <table class="tb"><thead><tr><th>Caster</th><th>Adresse</th><th>Nom (DNS)</th><th>Connexion TCP</th></tr></thead><tbody>${pr || '<tr><td colspan="4">aucun caster configuré</td></tr>'}</tbody></table>
        <p class="mut">Essai toutes les minutes : ouverture d'une connexion TCP, aussitôt refermée ; aucun identifiant n'est envoyé.</p></details>`;
  }

  function paneHost(d) {
    const h = d.host || {};
    const usb = (h.usb || []).map((u) => `<tr><td>${esc(u.port)}</td><td>${esc(u.name || "—")}</td><td>${esc(u.kind)}</td><td>${esc(u.id)}</td><td>${u.speed_mbps ? esc(u.speed_mbps) + " Mb/s" : "—"}</td><td>${esc((u.drivers || []).join(", ") || "—")}${(u.disks || []).length ? " → " + esc(u.disks.join(", ")) : ""}</td></tr>`).join("");
    const size = (b) => b ? (b / 1e9).toLocaleString("fr", { maximumFractionDigits: 0 }) + " Go" : "—";
    const disks = (h.disks || []).map((x) => `<tr><td>${esc(x.device)}</td><td>${esc(x.model || "—")}</td><td>${esc(x.kind)}${x.usb ? " (USB)" : ""}</td><td>${size(x.size_bytes)}</td><td>${esc((x.volumes || []).map((v) => v.mount).join(", ") || "non monté")}</td></tr>`).join("");
    const ker = (h.kernel || []).map((k) => `<tr><td>${esc(k.label)}</td><td>${esc(k.count)}</td><td>${esc(when(k.last_ms))}</td><td>${esc(k.last)}</td></tr>`).join("");
    const boots = (h.boots || []).map((b) => `<tr><td>${esc(when(b.started_ms))}</td><td>${esc(when(b.last_seen_ms))}</td><td>${esc(b.end || "en cours")}</td></tr>`).join("");
    return `<div class="card">${list(h.checks)}</div>
      <details><summary class="mut">Appareils USB (${(h.usb || []).length})</summary><table class="tb"><thead><tr><th>Port</th><th>Appareil</th><th>Type</th><th>Identifiant</th><th>Vitesse</th><th>Pilotes</th></tr></thead><tbody>${usb || '<tr><td colspan="6">—</td></tr>'}</tbody></table></details>
      <details><summary class="mut">Disques (${(h.disks || []).length})</summary><table class="tb"><thead><tr><th>Disque</th><th>Modèle</th><th>Type</th><th>Taille</th><th>Monté sur</th></tr></thead><tbody>${disks || '<tr><td colspan="5">—</td></tr>'}</tbody></table></details>
      <details><summary class="mut">Noyau depuis le démarrage${h.kernel_source ? ` (${esc(h.kernel_source)})` : ""}</summary><table class="tb"><thead><tr><th>Catégorie</th><th>Lignes</th><th>Dernière</th><th>Texte</th></tr></thead><tbody>${ker || '<tr><td colspan="4">rien de notable</td></tr>'}</tbody></table></details>
      <details><summary class="mut">Démarrages</summary><table class="tb"><thead><tr><th>Démarré le</th><th>Vu en marche jusqu'au</th><th>Fin</th></tr></thead><tbody>${boots || '<tr><td colspan="3">—</td></tr>'}</tbody></table></details>`;
  }

  function logUrl(txt) {
    const p = `source=${encodeURIComponent(S.source)}&level=${encodeURIComponent(S.level)}&q=${encodeURIComponent(S.q)}${S.all ? "&all=1" : ""}`;
    return txt ? `api/diagnostics/logs.txt?${p}` : `api/diagnostics/logs?${p}&n=${S.n}`;
  }

  // Changements d'état (liaison au hub, mode SSR) : heure, état, raison, cause probable et quoi
  // faire en clair, message brut replié ; un lien « Voir dans Diagnostics » montre son sujet.
  const ETAT = { good: ["relie", "retour au vert"], info: ["pret", "prêt"], warn: ["incomplet", "attention"], crit: ["interrompu", "interrompu"] };
  const SUBJ = { hub: "Liaison au hub", ssr: "Mode base SSR" };
  // Incidents : une coupure suivie de son retour au vert (même sujet) tient une seule ligne,
  // repliée sous « Incidents résolus seuls » ; seul un état encore mauvais reste déplié avec sa
  // cause probable et quoi faire (retours du propriétaire du 01/12/2026, point 12).
  function incidents(all) {
    const open = {}, done = [], now = [];
    // « good » (retour au vert) et « info » (« prêt ») ne sont pas des incidents : ils ferment
    // celui en cours. Une coupure courte de la liaison au hub n'ouvre pas d'incident : la Station
    // l'inscrit à son retour en une ligne, avec son début (`since_utc`). Un incident inscrit après
    // le délai de grâce porte aussi son vrai début.
    const debut = (e) => e.since_utc || e.at_utc;
    for (const e of all) {
      if (e.level === "good" || e.level === "info") {
        const o = open[e.subject];
        if (o) { done.push({ subject: e.subject, first: o.first, start: debut(o.first), end: e.at_utc }); delete open[e.subject]; }
        else if (e.since_utc) done.push({ subject: e.subject, first: e, start: e.since_utc, end: e.at_utc, courte: true });
      } else if (!open[e.subject]) open[e.subject] = { first: e, last: e };
      else open[e.subject].last = e;
    }
    for (const k of Object.keys(open)) now.push(Object.assign({}, open[k].last, { since_utc: debut(open[k].first) }));
    return { now, done: done.reverse() };
  }
  const duree = (ms) => { const s = Math.max(0, Math.round(ms / 1000)); return s < 90 ? `${s} s` : s < 5400 ? `${Math.round(s / 60)} min` : `${(s / 3600).toFixed(1).replace(".", ",")} h`; };
  const quand = (t) => new Date(t).toLocaleString("fr", { day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit", second: "2-digit" });
  function etatsHtml() {
    if (!S.etats) return "";
    const all = S.evt ? S.etats.filter((e) => e.subject === S.evt) : S.etats;
    const { now, done } = incidents(all);
    const head = `<h4>Changements d'état${S.evt ? ` · ${esc(SUBJ[S.evt] || S.evt)} <button type="button" class="linkbtn" data-evt-all>tout montrer</button>` : ""}</h4>`;
    if (!now.length && !done.length) return `<div class="etats">${head}${window.RtkcUI ? window.RtkcUI.vide("Aucun incident : la liaison au hub et le mode SSR n'ont pas varié.", "ok") : ""}</div>`;
    const ouvert = now.map((e) => {
      const [k, w] = ETAT[e.level] || ["", e.level];
      return `<li><div class="row"><span class="etat ${k}">${esc(e.title || w)}</span><span class="t">${esc(SUBJ[e.subject] || e.subject)}</span><span class="since">depuis ${esc(quand(e.since_utc))}</span></div>
        ${e.cause || e.todo ? `<dl class="diagnose">${e.cause ? `<dt>Cause probable</dt><dd>${esc(e.cause)}</dd>` : ""}${e.todo ? `<dt>Que faire</dt><dd>${esc(e.todo)}${e.link ? ` · <a href="${esc(e.link)}">ouvrir le réglage</a>` : ""}</dd>` : ""}</dl>` : ""}
        ${e.reason ? `<details class="why"><summary class="mut">Message brut</summary><code>${esc(e.reason)}</code></details>` : ""}</li>`;
    }).join("");
    const lignes = done.slice(0, 50).map((i) => `<li class="ligne"><span class="t">${esc(SUBJ[i.subject] || i.subject)}</span> : ${i.courte ? `coupée ${esc(duree(Date.parse(i.end) - Date.parse(i.start)))}, rétablie seule` : `${esc((i.first.title || "coupure").toLowerCase())} pendant ${esc(duree(Date.parse(i.end) - Date.parse(i.start)))}, rétabli seul`} <span class="since">${esc(quand(i.start))} → ${esc(quand(i.end).slice(-8))}</span>${i.first.reason || (i.courte && i.first.cause) ? ` <details class="why"><summary class="mut">détail</summary>${i.courte && i.first.cause ? `<span class="mut">${esc(i.first.cause)}</span> ` : ""}<code>${esc(i.first.reason || "")}</code></details>` : ""}</li>`).join("");
    const resolus = done.length ? `<details class="resolus"><summary>Incidents résolus seuls (${done.length})</summary><ul>${lignes}</ul>${done.length > 50 ? `<p class="mut">Les 50 plus récents.</p>` : ""}</details>` : "";
    return `<div class="etats">${head}${ouvert ? `<ul>${ouvert}</ul>` : `<p class="mut">Aucun incident en cours.</p>`}${resolus}</div>`;
  }
  async function loadEtats() {
    try { const r = await fetch("api/journal/etats", { cache: "no-store" }); if (r.ok) S.etats = (await r.json()).entries || []; } catch (e) { /* hors ligne */ }
    const box = root() && root().querySelector && root().querySelector("#dgetats"); if (box) box.innerHTML = etatsHtml();
  }

  function paneLogs() {
    return `<div id="dgetats">${etatsHtml()}</div><div class="ctl">
        <label>Journal<select id="dgsource">${SOURCES.map(([v, l]) => `<option value="${v}" ${S.source === v ? "selected" : ""}>${l}</option>`).join("")}</select></label>
        <label>Niveau<select id="dglevel">${[["error", "erreurs"], ["warn", "avertissements et erreurs"], ["info", "informations"], ["debug", "détail"]].map(([v, l]) => `<option value="${v}" ${S.level === v ? "selected" : ""}>${l}</option>`).join("")}</select></label>
        <label>Lignes<select id="dgn">${[100, 300, 1000, 5000].map((v) => `<option value="${v}" ${S.n === v ? "selected" : ""}>${v}</option>`).join("")}</select></label>
        <label>Chercher<input id="dgq" value="${esc(S.q)}" placeholder="caster, ttyACM0, usb…"></label>
        ${S.source === "kernel" ? `<label class="r1"><input type="checkbox" id="dgall" ${S.all ? "checked" : ""}> toutes les lignes</label>` : ""}
        <label class="r1"><input type="checkbox" id="dgfollow" ${S.follow ? "checked" : ""}> suivre</label>
        <a id="dgdl" href="${esc(logUrl(true))}" download>Télécharger</a></div>
      <div id="dglogbox">${logsHtml()}</div>
      <p class="mut" style="margin:4px 0 0">Mots de passe, jetons et codes masqués (« ••• »). Le noyau : lignes utiles seulement (USB, disques, alimentation, température, mémoire, erreurs), sauf « toutes les lignes ».</p>`;
  }

  function logsHtml() {
    const L = S.logs;
    if (!L) return `<p class="mut">Lecture…</p>`;
    const note = L.available === false ? `<div class="note">Journal non disponible : ${esc(L.reason || "")}</div>` : "";
    const rows = (L.lines || []).map((e) => `<tr class="${esc(e.level)}"><td class="tm">${esc(e.at_utc ? new Date(e.at_utc).toLocaleString("fr") : "")}</td><td class="l">${esc(String(e.level || "").toUpperCase())}</td><td>${esc(String(e.target || "").replace(/^station_core::/, ""))}</td><td>${esc(e.message)}</td></tr>`).join("");
    return `${note}<div class="log"><table><tbody>${rows || '<tr><td class="mut">aucune ligne</td></tr>'}</tbody></table></div>`;
  }

  function render() {
    const el = root(); if (!el) return;
    const d = S.data;
    const head = `<h3>Bilan détaillé <a class="rep" href="api/diagnostics/report.txt" download>Télécharger le rapport de diagnostic</a></h3>`;
    if (!d) { el.innerHTML = `${head}${S.err ? `<p class="mut">${esc(S.err)}</p>` : window.RtkcUI ? window.RtkcUI.skeleton("tuiles") : ""}`; return; }
    const counts = {
      recepteur: (d.receivers || []).flatMap((r) => r.checks || []),
      reseau: (d.network || {}).checks || [], machine: (d.host || {}).checks || [], journaux: [],
    };
    const tabs = PANES.map(([id, l]) => {
      const b = bad(counts[id]);
      return `<button type="button" role="tab" data-p="${id}" aria-selected="${S.pane === id}">${l}${b.length ? `<span class="n ${worst(b)}">${b.length}</span>` : ""}</button>`;
    }).join("");
    const body = S.pane === "reseau" ? paneNetwork(d) : S.pane === "machine" ? paneHost(d) : S.pane === "journaux" ? paneLogs() : paneReceivers(d);
    const html = `${head}<p class="mut" style="margin:0">Contrôles détaillés du récepteur, du réseau et du micro-ordinateur, et journaux de la station. Bilan toutes les ${esc(d.step_s || 30)} s${d.at_utc ? ` · dernier le ${esc(new Date(d.at_utc).toLocaleTimeString("fr"))}` : ""}.</p>
      <div class="panes" role="tablist" aria-label="Volets du diagnostic">${tabs}</div><div class="pane">${body}</div>`;
    // Pendant la saisie dans les journaux, on ne redessine pas le volet (le curseur resterait perdu).
    const a = document.activeElement;
    if (S.pane === "journaux" && a && el.contains && el.contains(a) && el.querySelector && el.querySelector("#dglogbox")) { drawLogs(); return; }
    if (window.RtkcUI && window.RtkcUI.morph && el.firstChild) window.RtkcUI.morph(el, html); else el.innerHTML = html;
  }

  function drawLogs() {
    const el = root(); const box = el && el.querySelector && el.querySelector("#dglogbox");
    if (!box) { render(); return; }
    box.innerHTML = logsHtml();
    const lg = box.querySelector && box.querySelector(".log"); if (S.follow && lg) lg.scrollTop = lg.scrollHeight;
    const dl = el.querySelector("#dgdl"); if (dl) dl.setAttribute("href", logUrl(true));
  }

  async function load() {
    try {
      const r = await fetch("api/diagnostics", { cache: "no-store" });
      if (r.ok) { S.data = await r.json(); S.err = null; } else S.err = `diagnostic indisponible (${r.status})`;
    } catch (e) { S.err = "station injoignable"; }
    if (!S.data || !S.data.at_utc) S.err = S.err || "Premier bilan dans quelques secondes…";
    render();
  }

  async function loadLogs() {
    // Venu d'un lien « Voir dans Diagnostics » : seulement ce sujet.
    try { const e = sessionStorage.getItem("rtkc.evt"); if (e) { S.evt = e; sessionStorage.removeItem("rtkc.evt"); } } catch (e) { /* ignoré */ }
    loadEtats();
    try {
      const r = await fetch(logUrl(false), { cache: "no-store" });
      S.logs = r.ok ? await r.json() : { available: false, reason: `refus (${r.status})`, lines: [] };
    } catch (e) { S.logs = { available: false, reason: "station injoignable", lines: [] }; }
    if (S.pane === "journaux") drawLogs();
  }

  function wire(el) {
    el.addEventListener("click", (ev) => {
      const all = ev.target.closest && ev.target.closest("[data-evt-all]");
      if (all && all.hasAttribute && all.hasAttribute("data-evt-all")) { S.evt = null; loadEtats(); return; }
      const b = ev.target.closest && ev.target.closest("button[data-p]");
      if (!b) return;
      S.pane = b.dataset.p;
      try { localStorage.setItem("rtkc.diag.pane", S.pane); } catch (e) { /* ignoré */ }
      render();
      if (S.pane === "journaux") loadLogs();
    });
    el.addEventListener("change", (ev) => {
      const t = ev.target; if (!t || !t.id) return;
      if (t.id === "dgsource") { S.source = t.value; S.logs = null; render(); }
      else if (t.id === "dglevel") S.level = t.value;
      else if (t.id === "dgn") S.n = Number(t.value) || 300;
      else if (t.id === "dgall") S.all = t.checked;
      else if (t.id === "dgfollow") { S.follow = t.checked; return; }
      else return;
      loadLogs();
    });
    let qt = null;
    el.addEventListener("input", (ev) => {
      if (!ev.target || ev.target.id !== "dgq") return;
      clearTimeout(qt); qt = setTimeout(() => { S.q = ev.target.value; loadLogs(); }, 300);
    });
  }

  function init() {
    const el = root(); if (!el) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    wire(el);
    // `#journaux` (lien de la page Système) ouvre directement le volet des journaux.
    const fromHash = () => { if (location.hash === "#journaux") { S.pane = "journaux"; render(); loadLogs(); } };
    window.addEventListener("hashchange", fromHash);
    if (location.hash === "#journaux") S.pane = "journaux";
    // Sous-onglets de Diagnostics (tabs.js) : Récepteurs, Réseau, Micro-ordinateur, Journaux pilotent
    // le volet ; la rangée de volets propre au bilan est alors cachée (doublon).
    document.addEventListener("rtkc:sub", (e) => {
      const k = e.detail && e.detail.tab === "agents" ? e.detail.sub : null;
      if (!k || !PANES.some(([id]) => id === k)) return;
      if (document.documentElement) document.documentElement.classList.add("diag-subs");
      if (S.pane === k) return;
      S.pane = k; render(); if (k === "journaux") loadLogs();
    });
    const pre = window.RtkcTabs && window.RtkcTabs.sub("agents");
    if (pre && PANES.some(([id]) => id === pre)) { S.pane = pre; if (document.documentElement) document.documentElement.classList.add("diag-subs"); }
    render(); load();
    if (S.pane === "journaux") loadLogs();
    setInterval(load, 30000);
    setInterval(() => { if (S.pane === "journaux" && S.follow && !document.hidden) loadLogs(); }, 5000);
  }

  if (window.RtkcI18n) window.RtkcI18n.add("en", {
    "Bilan détaillé": "Detailed check-up", "Télécharger le rapport de diagnostic": "Download the diagnostic report",
    "Récepteur": "Receiver", "Réseau": "Network", "Micro-ordinateur": "Computer", "Journaux": "Logs",
    "Volets du diagnostic": "Diagnostic panes", "critique": "critical", "attention": "attention", "information": "information", "bon": "good", "non mesurable": "not measurable",
    "Cause probable et vérifications": "Likely cause and checks", "Cause probable :": "Likely cause:", "À vérifier :": "To check:",
    "Constat repris des agents (voir ci-dessus).": "Finding taken from the agents (see above).",
    "Aucun récepteur déclaré.": "No receiver declared.", "Interfaces et essais de connexion": "Interfaces and connection tests",
    "Interface": "Interface", "État": "State", "Adresses": "Addresses", "active": "up", "inactive": "down", "Caster": "Caster", "Adresse": "Address", "Nom (DNS)": "Name (DNS)", "Connexion TCP": "TCP connection",
    "aucun caster configuré": "no caster configured",
    "Essai toutes les minutes : ouverture d'une connexion TCP, aussitôt refermée ; aucun identifiant n'est envoyé.": "Tested every minute: a TCP connection is opened and closed at once; no credentials are sent.",
    "Port": "Port", "Appareil": "Device", "Type": "Type", "Identifiant": "ID", "Vitesse": "Speed", "Pilotes": "Drivers", "Disque": "Disk", "Modèle": "Model", "Taille": "Size", "Monté sur": "Mounted on", "non monté": "not mounted",
    "Catégorie": "Category", "Lignes": "Lines", "Dernière": "Last", "Texte": "Text", "rien de notable": "nothing notable", "Démarrages": "Boots", "Démarré le": "Started on", "Vu en marche jusqu'au": "Seen running until", "Fin": "End", "en cours": "current",
    "propre": "clean", "brutale": "abrupt", "inconnue": "unknown",
    "Journal": "Log", "Station (depuis son démarrage)": "Station (since its start)", "Service (journal système)": "Service (system journal)", "Noyau": "Kernel",
    "Niveau": "Level", "erreurs": "errors", "avertissements et erreurs": "warnings and errors", "informations": "information", "détail": "detail", "Chercher": "Search",
    "toutes les lignes": "all lines", "suivre": "follow", "Télécharger": "Download", "Lecture…": "Reading…", "aucune ligne": "no line",
    "Mots de passe, jetons et codes masqués (« ••• »). Le noyau : lignes utiles seulement (USB, disques, alimentation, température, mémoire, erreurs), sauf « toutes les lignes ».": "Passwords, tokens and codes are masked (“•••”). Kernel: relevant lines only (USB, disks, power, temperature, memory, errors), unless “all lines”.",
    "Premier bilan dans quelques secondes…": "First check-up in a few seconds…", "station injoignable": "station unreachable",
    // Titres des lignes.
    "Données reçues": "Data received", "Trames intactes": "Intact frames", "Messages RTCM (position, observations, éphémérides)": "RTCM messages (position, observations, ephemerides)",
    "Constellations et satellites": "Constellations and satellites", "Force du signal (C/N0)": "Signal strength (C/N0)", "Antenne (selon le récepteur)": "Antenna (as reported by the receiver)",
    "Redémarrages et interruptions du récepteur": "Receiver restarts and interruptions", "Liaison USB": "USB link", "Heure du récepteur et de la station": "Receiver and station time",
    "Interfaces réseau": "Network interfaces", "Passerelle (route par défaut)": "Gateway (default route)", "Résolution des noms (DNS)": "Name resolution (DNS)", "Accès à Internet": "Internet access", "Horloge (NTP)": "Clock (NTP)",
    "Alimentation": "Power supply", "Température du processeur": "CPU temperature", "Mémoire": "Memory", "Place sur le disque": "Disk space",
    "Santé des disques (carte SD, eMMC, SSD)": "Disk health (SD card, eMMC, SSD)", "Disque supplémentaire non utilisé par la Station": "Extra disk not used by the Station",
    "Disque USB vu mais non reconnu": "USB disk seen but not recognised", "Disque détecté mais non monté": "Disk detected but not mounted",
    "Appareils USB": "USB devices", "Journal du noyau": "Kernel log", "Démarrages de la machine": "Machine boots",
    "non mesurable sous ce système": "not measurable on this system",
  }, [
    [/^Récepteur (.+)$/, "Receiver $1"], [/^Caster (.+)$/, "Caster $1"],
    [/^depuis le (.+)$/, "since $1"], [/^Événements \((\d+)\)$/, "Events ($1)"],
    [/^Appareils USB \((\d+)\)$/, "USB devices ($1)"], [/^Disques \((\d+)\)$/, "Disks ($1)"],
    [/^Noyau depuis le démarrage(.*)$/, "Kernel since boot$1"], [/^Journal non disponible : (.*)$/, "Log not available: $1"],
    [/^Contrôles détaillés du récepteur, du réseau et du micro-ordinateur, et journaux de la station\. Bilan toutes les (\d+) s(.*)\.$/, "Detailed checks of the receiver, the network and the computer, and station logs. Check-up every $1 s$2."],
  ]);
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
