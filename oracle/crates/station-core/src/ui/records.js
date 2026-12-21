/*
 * Station de RTK Community : « Enregistrements » (fin du lot S3) — fichiers RINEX et RTCM écrits par la
 * station, par sortie et par jour : taille, téléchargement, suppression (utilisateur connecté).
 */
(function () {
  'use strict';
  const root = () => document.getElementById("records");
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const size = (n) => n >= 1e9 ? (n / 1e9).toFixed(2) + " Go" : n >= 1e6 ? (n / 1e6).toFixed(1) + " Mo" : n >= 1e3 ? Math.round(n / 1e3) + " ko" : n + " o";
  const R = { data: null, open: new Set(), msg: null, qc: {}, loadError: null, sel: new Set(), busy: false };

  // Période d'un fichier d'après son nom long IGS (…_R_AAAAJJJHHMM_01H_… ou _01D_…) : début en UTC
  // et durée ; null si le nom ne suit pas cette forme (fichier RTCM brut, ancien nom).
  function periodOf(name) {
    const m = /_[A-Z]_(\d{4})(\d{3})(\d{2})(\d{2})_(\d{2})([MHD])_/.exec(name);
    if (!m) return null;
    const start = Date.UTC(+m[1], 0, +m[2], +m[3], +m[4]);
    const unit = { M: 60e3, H: 3600e3, D: 86400e3 }[m[6]];
    return { start, end: start + (+m[5]) * unit, hourly: m[5] === "01" && m[6] === "H" };
  }
  const hhmm = (t, utc) => new Date(t).toLocaleTimeString("fr", { hour: "2-digit", minute: "2-digit", ...(utc ? { timeZone: "UTC" } : {}) });
  // « 00:00–01:00 UTC (01:00–02:00 heure locale) » ; un fichier d'un jour : « 24 h ».
  function rangeOf(p) {
    if (p.end - p.start >= 86400e3) return "24 h (UTC)";
    return `${hhmm(p.start, true)}–${hhmm(p.end, true)} UTC (${hhmm(p.start)}–${hhmm(p.end)} heure locale)`;
  }
  // Heures manquantes d'un enregistrement RINEX horaire : entre la première et la dernière heure
  // enregistrées (un début ou une fin d'enregistrement n'est pas un trou). Par jour : liste de
  // plages [début, fin[ en millisecondes UTC.
  function gapsOf(o) {
    const hours = new Set();
    for (const d of o.days) for (const f of d.files) {
      if (!f.name.includes("_MO.")) continue;
      const p = periodOf(f.name);
      if (p && p.hourly) hours.add(p.start);
    }
    if (hours.size < 2) return {};
    const sorted = [...hours].sort((a, b) => a - b);
    const out = {};
    for (let t = sorted[0]; t < sorted[sorted.length - 1]; t += 3600e3) {
      if (hours.has(t)) continue;
      const day = new Date(t).toISOString().slice(0, 10).replace(/-/g, "");
      const list = out[day] || (out[day] = []);
      const last = list[list.length - 1];
      if (last && last[1] === t) last[1] = t + 3600e3; else list.push([t, t + 3600e3]);
    }
    return out;
  }
  function gapText(list) {
    const n = list.reduce((a, [s, e]) => a + (e - s) / 3600e3, 0);
    return `${n} h manquante${n > 1 ? "s" : ""} : ${list.map(([s, e]) => `${hhmm(s, true)}–${hhmm(e, true)}`).join(", ")} UTC`;
  }

  const CSS = `
  #records table { width: 100%; border-collapse: collapse; font-size: .88rem; margin-top: 6px; font-variant-numeric: tabular-nums; }
  #records td, #records th { text-align: left; padding: 3px 6px; border-bottom: 1px solid var(--line); }
  #records th { color: var(--muted); font-weight: 500; }
  #records td.r, #records th.r { text-align: right; }
  #records tr.day td:first-child { cursor: pointer; color: var(--accent); }
  #records tr.file td:first-child { padding-left: 22px; font-family: ui-monospace, monospace; font-size: .8rem; word-break: break-all; }
  #records button { font: inherit; font-size: .82rem; padding: 2px 9px; border-radius: 6px; border: 1px solid color-mix(in srgb, var(--accent) 45%, transparent); background: transparent; color: var(--link); cursor: pointer; }
  #records button.danger { border-color: var(--crit-ink); }
  #records a { color: var(--accent); }
  #records .out { border: 1px solid var(--line); border-radius: 10px; padding: 8px 10px; margin: 8px 0; }
  #records .out h4 { margin: 0; font-size: .95rem; display: flex; gap: 10px; flex-wrap: wrap; align-items: baseline; }
  #records .muted { color: var(--muted); font-weight: 400; font-size: .85rem; }
  #records .row { display: flex; gap: 8px; align-items: end; flex-wrap: wrap; margin: 6px 0; }
  #records label { display: flex; flex-direction: column; font-size: .85rem; color: var(--muted); gap: 2px; }
  #records input { font: inherit; padding: 5px 8px; border-radius: 8px; border: 1px solid var(--muted); background: var(--card, var(--panel)); color: var(--ink); }
  #records .note { margin: 6px 0; padding: 6px 10px; border-radius: 8px; border-left: 3px solid var(--ok); font-size: .9rem; }
  #records .note.err { border-left-color: var(--crit-ink); }
  #records tr.qc td { padding: 6px 10px 10px 22px; }
  #records td.sel { width: 1.6em; }
  #records .gap { color: var(--warn-ink, var(--crit-ink)); font-size: .82rem; }
  #records .selbar { display: flex; gap: 10px; align-items: center; flex-wrap: wrap; margin: 4px 0; font-size: .88rem; }
  #records .qcbox { border-left: 3px solid var(--ok); padding: 4px 10px; }
  #records .qcbox.bad { border-left-color: var(--crit-ink); }
  #records .qcbox ul { margin: 4px 0; padding-left: 18px; font-size: .85rem; }
  #records .qcbox li.w { color: var(--muted); }
  #records .qcbox table { font-size: .8rem; }
  `;

  function render() {
    const el = root(); if (!el) return;
    const recs = (R.data && R.data.recordings) || [];
    const partial = !!(R.data && R.data.partial);
    const notice = (R.loadError ? `<div class="note err"><span>${esc(R.loadError)}</span> — <span>Dernière liste conservée, suppression désactivée.</span></div>` : "") +
      (partial ? `<div class="note err">Liste partielle : les tailles et nombres ne concernent que les fichiers affichés. La suppression d'un jour entier est désactivée.</div>` : "");
    if (!R.data) { el.innerHTML = `<h3>Enregistrements</h3>${notice}<p>Liste des archives indisponible.</p>`; return; }
    if (!recs.length) { el.innerHTML = `<h3>Enregistrements</h3>${notice}<p class="muted">${partial ? "Liste incomplète." : "Aucun enregistrement déclaré. Ajoutez-en un dans Réglages (« Ajouter un enregistrement » : RINEX natif ou RTCM brut)."}</p>`; return; }
    el.innerHTML = `<h3>Enregistrements</h3>${notice}
      ${R.msg ? `<div class="note ${R.msg.err ? "err" : ""}">${esc(R.msg.text)}</div>` : ""}
      ${recs.map((o) => {
        const key = (d) => `${o.pipeline}:${o.index}:${d}`;
        const href = (d, f) => `api/records/file?${new URLSearchParams({ pipeline: o.pipeline, index: o.index, path: `${d}/${f}` })}`;
        const gaps = o.kind === "rinex" ? gapsOf(o) : {};
        const dayId = (d) => `${o.pipeline}|${o.index}|${d}`;
        const canDel = !partial && !R.loadError && !R.busy;
        const rows = o.days.map((d) => `<tr class="day"><td class="sel"><input type="checkbox" aria-label="Sélectionner le jour" ${canDel ? "" : "disabled"} ${R.sel.has(dayId(d.day)) ? "checked" : ""} data-sel="${esc(dayId(d.day))}"></td><td data-k="${esc(key(d.day))}">${R.open.has(key(d.day)) ? "▾" : "▸"} ${esc(d.day.slice(0, 4))}-${esc(d.day.slice(4, 6))}-${esc(d.day.slice(6))}${gaps[d.day] ? `<br><span class="gap">⚠ ${esc(gapText(gaps[d.day]))}</span>` : ""}</td><td class="r">${d.files.length} fichier(s)</td><td class="r">${size(d.size)}</td><td class="r"><button class="danger" ${canDel ? "" : "disabled"} data-del="${esc(o.pipeline)}|${o.index}|${esc(d.day)}">Supprimer le jour</button></td></tr>` +
          (R.open.has(key(d.day)) ? d.files.map((f) => {
            const id = `${o.pipeline}|${o.index}|${d.day}/${f.name}`;
            const chk = f.name.includes("_MO.") ? `<button data-qc="${esc(id)}">${R.qc[id] ? "Masquer le contrôle" : "Contrôler"}</button> ` : "";
            const p = periodOf(f.name);
            const when = p ? rangeOf(p) : f.modified_utc ? `écrit à ${hhmm(Date.parse(f.modified_utc))}` : "";
            return `<tr class="file"><td></td><td>${esc(f.name)}</td><td class="r">${esc(when)}</td><td class="r">${size(f.size)}</td><td class="r">${chk}<a href="${esc(href(d.day, f.name))}" download>Télécharger</a> <button class="danger" ${R.loadError ? "disabled" : ""} data-del="${esc(o.pipeline)}|${o.index}|${esc(d.day + "/" + f.name)}">Supprimer</button></td></tr>` + (R.qc[id] ? `<tr class="qc"><td colspan="5">${qcHtml(R.qc[id])}</td></tr>` : "");
          }).join("") : "")).join("");
        const mine = o.days.map((d) => dayId(d.day));
        const picked = o.days.filter((d) => R.sel.has(dayId(d.day)));
        const all = mine.length > 0 && picked.length === mine.length;
        const bar = o.days.length ? `<div class="selbar"><label style="flex-direction:row;gap:6px;align-items:center"><input type="checkbox" ${canDel ? "" : "disabled"} ${all ? "checked" : ""} data-all="${esc(`${o.pipeline}|${o.index}`)}"> <span>Tout sélectionner</span></label>
          ${picked.length ? `<button class="danger" ${canDel ? "" : "disabled"} data-delsel="${esc(`${o.pipeline}|${o.index}`)}">Supprimer la sélection (${picked.length} jour${picked.length > 1 ? "s" : ""}, ${size(picked.reduce((a, d) => a + d.size, 0))})</button>` : ""}</div>` : "";
        return `<div class="out"><h4>${o.kind === "rinex" ? "RINEX" : "RTCM brut"} · récepteur ${esc(o.pipeline)} <span class="muted">${esc(o.dir)} · ${size(o.size)} · gardé ${esc(o.keep_days)} j</span></h4>${bar}
          <table><thead><tr><th></th><th>Jour</th><th class="r">Fichiers</th><th class="r">Taille</th><th></th></tr></thead><tbody>${rows || `<tr><td colspan="5" class="muted">${o.unavailable ? 'Dossier indisponible' : 'rien encore'}</td></tr>`}</tbody></table></div>`;
      }).join("")}`;
    el.querySelectorAll("tr.day td[data-k]").forEach((td) => td.onclick = () => { const k = td.dataset.k; if (R.open.has(k)) R.open.delete(k); else R.open.add(k); render(); });
    el.querySelectorAll("[data-sel]").forEach((c) => c.onchange = () => { if (c.checked) R.sel.add(c.dataset.sel); else R.sel.delete(c.dataset.sel); render(); });
    el.querySelectorAll("[data-all]").forEach((c) => c.onchange = () => {
      const o = recs.find((x) => `${x.pipeline}|${x.index}` === c.dataset.all);
      if (o) for (const d of o.days) { const id = `${o.pipeline}|${o.index}|${d.day}`; if (c.checked) R.sel.add(id); else R.sel.delete(id); }
      render();
    });
    el.querySelectorAll("[data-delsel]").forEach((b) => b.onclick = async () => {
      const ids = [...R.sel].filter((id) => id.startsWith(b.dataset.delsel + "|"));
      if (!ids.length || R.loadError || partial || R.busy) return;
      if (!confirm(`Supprimer ${ids.length} jour${ids.length > 1 ? "s" : ""} d'enregistrement ? Cette suppression est définitive.`)) return;
      R.busy = true; render();
      let ok = 0, bytes = 0, err = null;
      // Un jour après l'autre, par la même route que « Supprimer le jour » ; arrêt au premier refus.
      for (const id of ids) {
        const [pipeline, index, path] = id.split("|");
        try {
          const r = await fetch("api/records/delete", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ pipeline, index: Number(index), path }) });
          const d = await r.json().catch(() => ({}));
          if (!r.ok) { err = `${path} : ${d.error || `refus (${r.status})`}`; break; }
          ok++; bytes += d.bytes || 0; R.sel.delete(id);
        } catch (e) { err = "station injoignable"; break; }
      }
      R.busy = false;
      R.msg = err ? { text: `${ok} jour(s) supprimé(s) (${size(bytes)}), puis arrêt : ${err}`, err: true } : { text: `${ok} jour(s) supprimé(s) (${size(bytes)}).` };
      load();
    });
    el.querySelectorAll("[data-qc]").forEach((b) => b.onclick = async () => {
      const id = b.dataset.qc;
      if (R.qc[id]) { delete R.qc[id]; render(); return; }
      const [pipeline, index, path] = id.split("|");
      R.qc[id] = { loading: true }; render();
      try {
        const r = await fetch(`api/records/check?${new URLSearchParams({ pipeline, index, path })}`, { cache: "no-store" });
        const d = await r.json().catch(() => ({}));
        R.qc[id] = r.ok ? d : { error: d.error || `refus (${r.status})` };
      } catch (e) { R.qc[id] = { error: "station injoignable" }; }
      render();
    });
    el.querySelectorAll("[data-del]").forEach((b) => b.onclick = async () => {
      const [pipeline, index, path] = b.dataset.del.split("|");
      if (R.loadError || (partial && !path.includes("/"))) return;
      if (!confirm(`Supprimer ${path} ?`)) return;
      try {
        const r = await fetch("api/records/delete", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ pipeline, index: Number(index), path }) });
        const d = await r.json().catch(() => ({}));
        R.msg = r.ok ? { text: `${path} supprimé (${size(d.bytes || 0)}).` } : { text: d.error || `refus (${r.status})`, err: true };
      } catch (e) { R.msg = { text: "station injoignable", err: true }; }
      load();
    });
  }

  // Rapport de conformité RINEX (gnss_engine::rinexqc) : verdict, constats, tableau par satellite.
  function qcHtml(q) {
    if (q.loading) return `<span class="muted">contrôle en cours…</span>`;
    if (q.error) return `<div class="qcbox bad">${esc(q.error)}</div>`;
    const pct = (x) => Math.round(100 * x) + " %";
    const verdict = q.conform
      ? `<b>Conforme</b> au format RINEX ${esc(q.version)}${q.warnings ? ` · ${q.warnings} remarque(s)` : ""}`
      : `<b>Non conforme</b> au format RINEX ${esc(q.version)} : ${q.errors} erreur(s)${q.warnings ? `, ${q.warnings} remarque(s)` : ""}`;
    const facts = `${q.epochs} époques${q.first ? ` de ${esc(q.first)} à ${esc(q.last)}` : ""}${q.interval_s ? ` · intervalle ${esc(q.interval_s)} s` : ""} · ${q.gaps ? `${q.gaps} trou(s), ${q.missing_epochs} époque(s) manquante(s)` : "aucun trou"} · systèmes ${esc((q.systems || []).join(" "))}`;
    const list = (q.findings || []).map((f) => `<li class="${f.level === "warning" ? "w" : ""}">${f.line ? `ligne ${f.line} : ` : ""}${esc(f.message)}</li>`).join("");
    const sats = (q.sats || []).map((s) => `<tr><td>${esc(s.sat)}</td><td class="r">${s.epochs}</td><td class="r">${pct(s.presence)}</td><td class="r">${s.slips}</td><td>${Object.entries(s.obs).map(([k, v]) => `${esc(k)} ${v}`).join(" · ")}</td></tr>`).join("");
    return `<div class="qcbox ${q.conform ? "" : "bad"}">${verdict}<br><span class="muted">${facts}</span>${list ? `<ul>${list}</ul>` : ""}
      <details><summary><span>Par satellite</span> (${(q.sats || []).length})</summary><table><thead><tr><th>Sat.</th><th class="r">Époques</th><th class="r">Présence</th><th class="r">Sauts</th><th>Observations</th></tr></thead><tbody>${sats}</tbody></table></details></div>`;
  }

  async function load() {
    try {
      const response = await fetch("api/records", { cache: "no-store" });
      const data = await response.json();
      if (!response.ok) throw new Error(data.error || `refus (${response.status})`);
      if (!Array.isArray(data.recordings) || typeof data.partial !== "boolean") throw new Error("réponse d'archives invalide");
      R.data = data;
      R.loadError = null;
      // Sélection : seulement les jours encore présents.
      const present = new Set(data.recordings.flatMap((o) => (o.days || []).map((d) => `${o.pipeline}|${o.index}|${d.day}`)));
      for (const id of [...R.sel]) if (!present.has(id)) R.sel.delete(id);
    } catch (e) { R.loadError = e.message || "station injoignable"; }
    const a = document.activeElement;
    if (!(a && root().contains(a) && a.tagName === "INPUT")) render();
  }

  function init() {
    if (!root()) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    load(); setInterval(load, 60000);
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
  if (window.RtkcI18n) window.RtkcI18n.add("en", {
    "Liste des archives indisponible.": "Archive list unavailable.",
    "Dossier indisponible": "Directory unavailable",
    "Liste incomplète.": "Incomplete list.",
    "une liste d'archives est déjà en cours": "An archive listing is already running",
    "une suppression d'archives est déjà en cours": "An archive deletion is already running",
    "liste des archives indisponible": "Archive list unavailable",
    "réponse d'archives invalide": "Invalid archive response",
    "Dernière liste conservée, suppression désactivée.": "Last list retained; deletion disabled.",
    "Liste partielle : les tailles et nombres ne concernent que les fichiers affichés. La suppression d'un jour entier est désactivée.": "Partial list: sizes and counts cover displayed files only. Whole-day deletion is disabled.",
    "Tout sélectionner": "Select all", "Supprimer la sélection": "Delete selection",
    "Sélectionner le jour": "Select day",
    "Contrôler": "Check", "Par satellite": "Per satellite", "Masquer le contrôle": "Hide the check", "contrôle en cours…": "checking…",
    "Conforme": "Conformant", "Non conforme": "Not conformant", "Sat.": "Sat.", "Époques": "Epochs",
    "Présence": "Presence", "Sauts": "Slips", "Observations": "Observations",
  });
})();
