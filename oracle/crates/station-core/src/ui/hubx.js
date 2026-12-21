/*
 * Station de RTK Community : « Échanges avec le hub » — chaque requête et réponse entre la station et
 * le Hub de RTK Community (heure, méthode, ressource, état, durée, octets, corps), jamais le jeton.
 * Se dessine dans #hubx ; lit GET api/hub/exchanges toutes les 5 s quand le volet est ouvert.
 */
(function () {
  'use strict';
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const root = () => document.getElementById("hubx");
  let OPENED = new Set(), TIMER = null, LAST = [];
  const CSS = `
  #hubx table { width: 100%; border-collapse: collapse; font-size: .85rem; font-variant-numeric: tabular-nums; }
  #hubx td, #hubx th { text-align: left; padding: 3px 6px; border-bottom: 1px solid var(--line); vertical-align: top; }
  #hubx th { color: var(--muted); font-weight: 500; }
  #hubx td.r { text-align: right; white-space: nowrap; }
  #hubx .st { font-weight: 600; } #hubx .st.ok { color: var(--good-ink); } #hubx .st.warn { color: var(--warn-ink); } #hubx .st.error { color: var(--crit-ink); }
  #hubx tr.row { cursor: pointer; } #hubx tr.row:hover td { background: color-mix(in srgb, var(--accent) 6%, transparent); }
  #hubx pre { margin: 4px 0 8px; padding: 8px; max-height: 320px; overflow: auto; font-size: .78rem; background: color-mix(in srgb, var(--ink) 5%, transparent); border-radius: 8px; white-space: pre-wrap; word-break: break-word; }
  #hubx .tools { display: flex; gap: 12px; align-items: center; flex-wrap: wrap; margin: 6px 0; color: var(--muted); font-size: .85rem; }
  #hubx .tools a { color: var(--accent); }
  `;
  function level(x) {
    if (x.status === null || x.status === undefined) return "error";
    return x.status < 300 ? "ok" : x.status === 403 || x.status === 404 || x.status === 409 ? "warn" : "error";
  }
  function render() {
    const el = root(); if (!el) return;
    const body = el.querySelector("tbody"); if (!body) return;
    const rows = LAST.slice().reverse().map((x, i) => {
      const key = x.at_utc + x.path;
      const t = new Date(x.at_utc);
      const hh = t.toLocaleTimeString("fr", { hour12: false }) + "." + String(t.getMilliseconds()).padStart(3, "0");
      const st = x.status !== null && x.status !== undefined ? `${x.status}${x.code ? " " + esc(x.code) : ""}` : `— ${esc(x.code || "réseau")}`;
      const open = OPENED.has(key);
      return `<tr class="row" data-k="${esc(key)}"><td class="r">${esc(hh)}</td><td>${esc(x.method)} ${esc(x.path)}</td><td><span class="st ${level(x)}">${st}</span></td><td class="r">${esc(x.ms)} ms</td><td class="r">${esc(x.sent)} / ${esc(x.received)}</td></tr>` +
        (open ? `<tr><td colspan="5"><pre>${esc(typeof x.body === "string" ? x.body : JSON.stringify(x.body, null, 1))}</pre></td></tr>` : "");
    }).join("");
    body.innerHTML = rows || `<tr><td colspan="5" style="color:var(--muted)">Aucun échange pour l'instant.</td></tr>`;
    body.querySelectorAll("tr.row").forEach((r) => r.onclick = () => { const k = r.dataset.k; if (OPENED.has(k)) OPENED.delete(k); else OPENED.add(k); render(); });
    const n = el.querySelector(".count"); if (n) n.textContent = `${LAST.length} échange(s) en mémoire (400 au plus)`;
  }
  async function load() {
    try { const r = await fetch("api/hub/exchanges?n=400", { cache: "no-store" }); if (r.ok) { LAST = (await r.json()).exchanges || []; render(); } }
    catch (e) { /* la page d'état signale déjà l'injoignabilité */ }
  }
  function init() {
    const el = root(); if (!el) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    el.innerHTML = `<details id="hubxd"><summary>Échanges avec le hub (requêtes, réponses et corps JSON masqués)</summary>
      <div class="tools"><span class="count"></span><a href="api/hub/exchanges?n=400" download="echanges-hub.json">Exporter en JSON</a><span>Le jeton et les champs sensibles connus sont masqués. Les corps non JSON ou trop grands ne sont pas conservés. Cliquez une ligne pour voir le détail.</span></div>
      <table><thead><tr><th>Heure</th><th>Requête</th><th>Réponse</th><th class="r">Durée</th><th class="r">Octets envoyés / reçus</th></tr></thead><tbody></tbody></table></details>`;
    const d = el.querySelector("details");
    const tick = () => { if (d.open) load(); };
    d.addEventListener("toggle", () => { if (d.open) { load(); if (!TIMER) TIMER = setInterval(tick, 5000); } else if (TIMER) { clearInterval(TIMER); TIMER = null; } });
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
