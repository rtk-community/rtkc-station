/*
 * Station de RTK Community : onglet « Machine » (ancien nom : Surveillance ; lot S2 bis) — le micro-ordinateur et les flux.
 * Se dessine dans #monitor. Lit GET api/monitor toutes les 10 s et GET api/monitor/history
 * (1 h, 6 h ou 24 h) toutes les 30 s. Graphiques SVG faits main : une courbe par graphique
 * (une seule échelle), réticule et infobulle au survol, valeurs du moment en clair à côté.
 * Couleurs : palette de référence validée (bleu, orange, aqua ; relief par étiquettes directes
 * et tableau des sorties) ; états avec icône et libellé, jamais la couleur seule.
 */
(function () {
  'use strict';
  const NS = "http://www.w3.org/2000/svg";
  const root = () => document.getElementById("monitor");
  let NOW = null, HIST = null, RANGE = 60, TIMER_NOW = null, TIMER_H = null, HOVER = false;
  try { RANGE = Number(localStorage.getItem("rtkc.monitor.range")) || 60; } catch (e) { /* indisponible */ }

  const CSS = `
  #monitor { --s1: #2a78d6; --s2: #eb6834; --s3: #1baf7a; --good: #0ca30c; --warning: #fab219; --critical: #d03b3b;
    --grid: color-mix(in srgb, var(--ink) 9%, transparent); --axis: color-mix(in srgb, var(--ink) 22%, transparent); }
  @media (prefers-color-scheme: dark) { :root:where(:not([data-theme="light"])) #monitor { --s1: #3987e5; --s2: #d95926; --s3: #199e70; } }
  :root[data-theme="dark"] #monitor { --s1: #3987e5; --s2: #d95926; --s3: #199e70; }
  #monitor h3 { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
  #monitor .rng { margin-left: auto; display: inline-flex; gap: 4px; font-weight: 400; }
  #monitor .rng button { font: inherit; font-size: .85rem; padding: 2px 10px; border-radius: 8px; border: 1px solid var(--line); background: transparent; color: var(--ink); cursor: pointer; }
  #monitor .rng button[aria-pressed="true"] { border-color: var(--ink); font-weight: 600; }
  #monitor .upd { color: var(--muted); font-size: .8rem; font-weight: 400; }
  #monitor .alerts { list-style: none; margin: 0 0 10px; padding: 0; }
  #monitor .alerts li { display: flex; gap: 8px; align-items: baseline; padding: 4px 0; border-bottom: 1px solid var(--line); }
  #monitor .ico { font-weight: 700; width: 1.1em; text-align: center; flex: none; }
  #monitor .ico.critical { color: var(--critical); } #monitor .ico.warning { color: var(--warning); } #monitor .ico.good { color: var(--good); }
  #monitor .lvl { font-size: 12px; text-transform: uppercase; letter-spacing: .05em; color: var(--muted); flex: none; }
  #monitor .since { margin-left: auto; color: var(--muted); font-size: .8rem; white-space: nowrap; }
  #monitor .tiles { display: grid; grid-template-columns: repeat(auto-fill, minmax(200px, 1fr)); gap: 10px; }
  #monitor .tile { border: 1px solid var(--line); border-radius: 10px; padding: 8px 10px 4px; position: relative; min-width: 0; }
  #monitor .tile .k { color: var(--muted); font-size: .8rem; }
  #monitor .tile .v { font-size: 1.35rem; line-height: 1.2; }
  #monitor .tile .v small { font-size: .8rem; color: var(--muted); margin-left: 3px; }
  #monitor .tile .mm { color: var(--muted); font-size: 13px; font-variant-numeric: tabular-nums; }
  #monitor .tile.wide { grid-column: 1 / -1; }
  #monitor svg.ch { display: block; overflow: visible; touch-action: none; }
  #monitor svg.ch text { font-size: 11px; fill: var(--muted); font-variant-numeric: tabular-nums; }
  #monitor .tip { position: absolute; pointer-events: none; background: var(--card, var(--panel)); border: 1px solid var(--line); border-radius: 8px; padding: 4px 8px; font-size: .8rem; box-shadow: 0 2px 8px rgba(0,0,0,.12); white-space: nowrap; z-index: 2; }
  #monitor .tip b { font-weight: 600; }
  #monitor .tip i { display: inline-block; width: 8px; height: 8px; border-radius: 50%; margin-right: 5px; }
  #monitor .facts2 { display: grid; grid-template-columns: repeat(auto-fill, minmax(220px, 1fr)); gap: 4px 16px; margin: 10px 0 0; font-size: .88rem; }
  #monitor .facts2 dt { color: var(--muted); font-size: 13px; } #monitor .facts2 dd { margin: 0 0 4px; }
  #monitor .chain { margin-top: 14px; }
  #monitor .chain h4 { margin: 0 0 6px; font-size: .95rem; }
  #monitor table.outs { width: 100%; border-collapse: collapse; font-size: .85rem; margin-top: 6px; font-variant-numeric: tabular-nums; }
  #monitor table.outs td, #monitor table.outs th { text-align: left; padding: 3px 6px; border-bottom: 1px solid var(--line); }
  #monitor table.outs th { color: var(--muted); font-weight: 500; }
  #monitor table.outs td.r, #monitor table.outs th.r { text-align: right; }
  #monitor .sw { display: inline-block; width: 10px; height: 3px; border-radius: 2px; vertical-align: middle; margin-right: 6px; }
  #monitor details { margin-top: 10px; }
  #monitor .muted { color: var(--muted); }
  `;

  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const fmt = (v, d = 0) => v === null || v === undefined || Number.isNaN(v) ? "—" : Number(v).toLocaleString("fr", { minimumFractionDigits: d, maximumFractionDigits: d });
  const kB = (bps) => bps === null || bps === undefined ? null : bps / 1000;
  const dur = (s) => { if (s === null || s === undefined) return "—"; const d = Math.floor(s / 86400), h = Math.floor(s % 86400 / 3600), m = Math.floor(s % 3600 / 60); return d ? `${d} j ${h} h` : h ? `${h} h ${m} min` : `${m} min`; };
  const hhmm = (t) => new Date(t).toLocaleTimeString("fr", { hour: "2-digit", minute: "2-digit" });

  /* ---------- Graphique en ligne (une échelle ; une ou plusieurs courbes de même unité) ---------- */
  function niceMax(v) {
    if (!(v > 0)) return 1;
    const p = Math.pow(10, Math.floor(Math.log10(v))), n = v / p;
    return (n <= 1 ? 1 : n <= 2 ? 2 : n <= 2.5 ? 2.5 : n <= 5 ? 5 : 10) * p;
  }
  function el(name, attrs) { const e = document.createElementNS(NS, name); for (const k in attrs) e.setAttribute(k, attrs[k]); return e; }

  function chart(host, t, series, opt) {
    // series : [{ name, values, color }], opt : { unit, digits, yMax, wide }
    host.textContent = "";
    // Dessiné à la taille réelle (pas d'étirement : le texte des axes garde sa forme).
    const W = Math.max(160, Math.round(host.getBoundingClientRect().width) || 300), H = opt.wide ? 120 : 64;
    const L = 30, R = opt.labels ? Math.min(140, Math.max(60, 7 * Math.max(...series.map((s) => s.name.length)))) : 6, T = 4, B = 12;
    const svg = el("svg", { class: "ch", viewBox: `0 0 ${W} ${H}`, width: W, height: H, role: "img", "aria-label": opt.aria || "" });
    const all = series.flatMap((s) => s.values).filter((v) => v !== null && v !== undefined);
    const ymax = opt.yMax || niceMax(Math.max(...all, opt.floor || 0) * 1.1);
    const n = t.length;
    const x = (i) => L + (n > 1 ? i / (n - 1) : 0) * (W - L - R);
    const y = (v) => T + (1 - Math.min(v, ymax) / ymax) * (H - T - B);
    for (const f of [0, 0.5, 1]) {
      const yy = y(ymax * f);
      svg.appendChild(el("line", { x1: L, x2: W - R, y1: yy, y2: yy, stroke: f === 0 ? "var(--axis)" : "var(--grid)", "stroke-width": 1, "vector-effect": "non-scaling-stroke" }));
      const tx = el("text", { x: L - 4, y: yy + 3, "text-anchor": "end" }); tx.textContent = fmt(ymax * f, ymax * f < 10 && f > 0 && ymax < 10 ? 1 : 0); svg.appendChild(tx);
    }
    if (n > 1) {
      const t0 = el("text", { x: L, y: H - 1, "text-anchor": "start" }); t0.textContent = hhmm(t[0]); svg.appendChild(t0);
      const t1 = el("text", { x: W - R, y: H - 1, "text-anchor": "end" }); t1.textContent = hhmm(t[n - 1]); svg.appendChild(t1);
    }
    for (const s of series) {
      let d = "", pen = false;
      s.values.forEach((v, i) => { if (v === null || v === undefined) { pen = false; return; } d += `${pen ? "L" : "M"}${x(i).toFixed(1)},${y(v).toFixed(1)}`; pen = true; });
      svg.appendChild(el("path", { d, fill: "none", stroke: s.color, "stroke-width": 2, "stroke-linejoin": "round", "stroke-linecap": "round", "vector-effect": "non-scaling-stroke" }));
      if (opt.labels) {
        // Étiquette directe en bout de courbe (relief de contraste, identité sans la couleur seule).
        let last = s.values.length - 1; while (last >= 0 && (s.values[last] === null || s.values[last] === undefined)) last--;
        if (last >= 0) { const tx = el("text", { x: W - R + 4, y: y(s.values[last]) + 3 }); tx.textContent = s.name; tx.style.fill = "var(--ink)"; svg.appendChild(tx); }
      }
    }
    const cross = el("line", { y1: T, y2: H - B, stroke: "var(--muted)", "stroke-width": 1, "vector-effect": "non-scaling-stroke", visibility: "hidden" });
    svg.appendChild(cross);
    const dots = series.map((s) => { const c = el("circle", { r: 3.5, fill: s.color, stroke: "var(--card, var(--panel))", "stroke-width": 2, visibility: "hidden" }); svg.appendChild(c); return c; });
    host.appendChild(svg);
    const tip = document.createElement("div"); tip.className = "tip"; tip.hidden = true; host.appendChild(tip);
    const move = (ev) => {
      if (n < 1) return;
      const r = svg.getBoundingClientRect(), px = (ev.clientX - r.left) / r.width * W;
      const i = Math.max(0, Math.min(n - 1, Math.round((px - L) / (W - L - R) * (n - 1))));
      cross.setAttribute("x1", x(i)); cross.setAttribute("x2", x(i)); cross.setAttribute("visibility", "visible");
      tip.textContent = "";
      const head = document.createElement("div"); head.textContent = new Date(t[i]).toLocaleString("fr", { hour: "2-digit", minute: "2-digit", second: "2-digit", day: "2-digit", month: "2-digit" }); head.className = "muted"; tip.appendChild(head);
      series.forEach((s, k) => {
        const v = s.values[i];
        if (v === null || v === undefined) { dots[k].setAttribute("visibility", "hidden"); } else { dots[k].setAttribute("cx", x(i)); dots[k].setAttribute("cy", y(v)); dots[k].setAttribute("visibility", "visible"); }
        const row = document.createElement("div");
        if (series.length > 1) { const sw = document.createElement("i"); sw.style.background = s.color; row.appendChild(sw); }
        const b = document.createElement("b"); b.textContent = `${fmt(v, opt.digits || 0)} ${opt.unit}`; row.appendChild(b);
        if (series.length > 1) row.appendChild(document.createTextNode(" " + s.name));
        tip.appendChild(row);
      });
      tip.hidden = false;
      const hr = host.getBoundingClientRect(), tx = ev.clientX - hr.left;
      tip.style.left = Math.min(Math.max(0, tx + 12), hr.width - tip.offsetWidth) + "px"; tip.style.top = "4px";
    };
    const leave = () => { tip.hidden = true; cross.setAttribute("visibility", "hidden"); dots.forEach((d) => d.setAttribute("visibility", "hidden")); };
    svg.onpointermove = move; svg.onpointerleave = leave;
  }

  function minmax(vals) {
    const v = (vals || []).filter((x) => x !== null && x !== undefined);
    return v.length ? [Math.min(...v), Math.max(...v)] : [null, null];
  }

  function tile(id, label, value, unit, digits) {
    return `<div class="tile ${id.startsWith("w:") ? "wide" : ""}" data-chart="${esc(id)}"><div class="k">${esc(label)}</div><div class="v">${fmt(value, digits)}<small>${esc(unit)}</small></div><div class="ch-host" style="position:relative"></div><div class="mm"></div></div>`;
  }

  const POWER = {
    under_voltage: ["critical", "sous-tension en ce moment"], throttled: ["warning", "processeur bridé"], freq_capped: ["warning", "fréquence plafonnée"],
    soft_temp_limit: ["warning", "limite de température douce"], under_voltage_occurred: ["warning", "sous-tension depuis le démarrage"],
    throttled_occurred: ["warning", "bridage depuis le démarrage"], freq_capped_occurred: ["warning", "plafonnement depuis le démarrage"], soft_temp_limit_occurred: ["warning", "limite douce depuis le démarrage"],
  };
  const OUTSTATE = { connected: ["good", "✓", "reliée"], listening: ["good", "✓", "à l'écoute"], writing: ["good", "✓", "en écriture"], waiting_data: ["warning", "▲", "attend le récepteur"], connecting: ["warning", "▲", "connexion…"], retry: ["warning", "▲", "nouvel essai"], conflict: ["warning", "▲", "point occupé"], auth_refused: ["critical", "✕", "mot de passe refusé"], not_found: ["critical", "✕", "point inconnu"], error: ["critical", "✕", "erreur"] };
  const ICON = { critical: "✕", warning: "▲", good: "✓" };

  // Rangs des sorties réseau (casters, serveur TCP) d'une chaîne : elles seules ont un débit
  // comparable ; les enregistrements sont dans le tableau.
  const netIdx = (p) => (p.outputs || []).map((o, j) => ["ntrip", "tcp_server", "ntrip_caster", "serial"].includes(o.kind) ? j : -1).filter((j) => j >= 0);

  function render() {
    const box = root(); if (!box) return;
    if (!NOW || !NOW.host) { box.innerHTML = `<h3>Machine</h3><p class="muted">Premier relevé dans quelques secondes…</p>${window.RtkcUI.skeleton("tuiles")}${window.RtkcUI.skeleton("graphique")}`; return; }
    // Système › Machine : seulement les alertes matérielles (température, alimentation, disque,
    // mémoire, charge, horloge, récepteur) ; flux et position sont dans Diagnostics.
    const h = NOW.host, al = (NOW.alerts || []).filter((a) => /^(temp|power:|disk|mem|load|clock|rx:)/.test(a.key || ""));
    const alerts = al.length
      ? `<ul class="alerts">${al.map((a) => `<li><span class="ico ${a.level}" aria-hidden="true">${ICON[a.level]}</span><span class="lvl">${a.level === "critical" ? "critique" : "attention"}</span><span>${esc(a.message)}</span><span class="since">depuis ${esc(hhmm(a.since_ms))}</span></li>`).join("")}</ul>`
      : `<ul class="alerts"><li><span class="ico good" aria-hidden="true">✓</span><span class="lvl">bon</span><span>Aucune alerte matérielle : machine en ordre.</span></li></ul>`;
    const ev = (NOW.events || []).slice().reverse().map((e) => `<li><span class="ico ${e.event === "resolved" ? "good" : e.level}" aria-hidden="true">${e.event === "resolved" ? "✓" : ICON[e.level]}</span><span class="lvl">${e.event === "resolved" ? "résolu" : e.event === "changed" ? "changé" : "levé"}</span><span>${esc(e.message)}</span><span class="since">${esc(new Date(e.at_utc).toLocaleString("fr"))}</span></li>`).join("");
    const net = (h.net || []).reduce((a, n) => [a[0] + n.rx_bps, a[1] + n.tx_bps], [0, 0]);
    const power = (h.power || []).length ? h.power.map((p) => { const [lv, txt] = POWER[p] || ["warning", p]; return `<span class="ico ${lv}" aria-hidden="true">${ICON[lv]}</span>${esc(txt)}`; }).join("<br>") : (h.power_measured || (h.throttled !== null && h.throttled !== undefined) ? `<span class="ico good" aria-hidden="true">✓</span>alimentation correcte` : "non mesurable sous ce système (voir Diagnostics › Micro-ordinateur)");
    const pipes = (NOW.pipelines || []).map((p, k) => {
      const outs = (p.outputs || []).map((o, j) => {
        const [lv, ic, txt] = OUTSTATE[o.state] || ["warning", "▲", o.state];
        const net = ["ntrip", "tcp_server", "ntrip_caster", "serial"].includes(o.kind), slot = netIdx(p).indexOf(j);
        const sw = net && slot >= 0 && slot < 3 ? `<span class="sw" style="background:var(--s${slot + 1})"></span>` : `<span class="sw"></span>`;
        const rate = net ? `${fmt(kB(o.bps), 2)} ko/s` : o.kind === "rinex" ? `${fmt(kB(o.bytes), 0)} ko (fichier en cours)` : `${fmt(kB(o.bps), 2)} ko/s`;
        return `<tr><td>${sw}${esc(o.name || o.label)}</td><td><span class="ico ${lv}" aria-hidden="true">${ic}</span>${esc(txt)}</td><td class="r">${rate}</td><td class="r">${o.connected_for_s !== null && o.connected_for_s !== undefined ? esc(dur(o.connected_for_s)) : "—"}</td><td class="muted">${esc(o.last_error || "")}</td></tr>`;
      }).join("");
      // Plusieurs récepteurs : un volet replié chacun (la page ne s'allonge pas), ouvert à la demande.
      return `<details class="chain" data-key="${esc(p.id)}" ${(NOW.pipelines || []).length < 2 ? "open" : ""}><summary><h4 style="display:inline">Récepteur ${esc(p.id)} <span class="muted" style="font-weight:400">${esc(p.input_label || "")} · ${fmt(kB(p.in_bps), 2)} ko/s · ${esc(p.satellites ?? "—")} satellites</span></h4></summary>
        <div class="tiles">
          ${tile(`in:${k}`, "Entrée du récepteur", kB(p.in_bps), " ko/s", 2)}
          ${tile(`sats:${k}`, "Satellites", p.satellites, "", 0)}
          ${tile(`lat:${k}`, "Latence", p.latency_ms, " ms", 0)}
          ${netIdx(p).length ? tile(`w:out:${k}`, "Envoi vers les casters et sorties locales (ko/s)", null, "", 0) : ""}
        </div>
        <table class="outs"><thead><tr><th>Sortie</th><th>État</th><th class="r">Débit</th><th class="r">Reliée depuis</th><th>Dernière erreur</th></tr></thead><tbody>${outs || '<tr><td colspan="5" class="muted">aucune sortie</td></tr>'}</tbody></table>
        <div class="muted" style="font-size:.8rem;margin-top:4px">Dernière trame il y a ${fmt(p.last_frame_age_s, 1)} s · ${fmt(p.in_fps, 1)} trames/s${p.crc_errors_step ? ` · <span class="ico warning" aria-hidden="true">▲</span>${fmt(p.crc_errors_step)} trame(s) corrompue(s) sur 10 s` : ""}</div></details>`;
    }).join("");
    window.RtkcUI.morph(box, `<h3>Machine <span class="upd">relevé toutes les ${esc(NOW.step_s)} s · ${esc(NOW.history_points)} points en mémoire (24 h)</span>
        <span class="rng" role="group" aria-label="Période">${[[60, "1 h"], [360, "6 h"], [1440, "24 h"]].map(([m, l]) => `<button data-r="${m}" aria-pressed="${RANGE === m}">${l}</button>`).join("")}</span></h3>
      ${alerts}
      <div class="tiles">
        ${tile("cpu", "Processeur", h.cpu_pct, " %", 0)}
        ${h.temp_c !== null && h.temp_c !== undefined ? tile("temp", "Température", h.temp_c, " °C", 1) : ""}
        ${tile("mem", "Mémoire", h.mem_used_pct, " %", 0)}
        ${tile("disk", "Disque", h.disk_used_pct, " %", 1)}
        ${tile("load", "Charge (1 min)", h.load && h.load[0], "", 2)}
        ${tile("rx", "Réseau reçu", kB(net[0]), " ko/s", 1)}
        ${tile("tx", "Réseau envoyé", kB(net[1]), " ko/s", 1)}
      </div>
      <dl class="facts2">
        <div><dt>Machine</dt><dd>${esc(h.model || "—")}</dd></div>
        <div><dt>Nom · noyau</dt><dd>${esc(h.hostname)} · ${esc(h.kernel)}</dd></div>
        <div><dt>Processeurs · fréquence</dt><dd>${esc(h.cpus)} · ${fmt(h.cpu_freq_mhz)} MHz</dd></div>
        <div><dt>Mémoire · échange</dt><dd>${fmt(h.mem_total_mb)} Mo · échange ${fmt(h.swap_used_pct)} %</dd></div>
        <div><dt>Disque (${esc(h.disk_path)})</dt><dd>${fmt(h.disk_total_gb, 1)} Go</dd></div>
        <div><dt>En marche depuis</dt><dd>${esc(dur(h.uptime_s))}</dd></div>
        <div><dt>Alimentation</dt><dd>${power}</dd></div>
        <div><dt>Horloge</dt><dd>${h.clock_synced === true ? '<span class="ico good" aria-hidden="true">✓</span>synchronisée' : h.clock_synced === false ? '<span class="ico warning" aria-hidden="true">▲</span>non synchronisée' : "inconnue"}</dd></div>
        <div><dt>Mémoire de la station</dt><dd>${fmt(h.station_rss_mb, 1)} Mo</dd></div>
        <div><dt>Interfaces</dt><dd>${(h.net || []).map((n) => `${esc(n.name)} ↓${fmt(kB(n.rx_bps), 1)} ↑${fmt(kB(n.tx_bps), 1)} ko/s`).join("<br>") || "—"}</dd></div>
      </dl>
      ${pipes}
      ${ev ? `<details><summary>Journal des alertes (${(NOW.events || []).length})</summary><ul class="alerts">${ev}</ul></details>` : ""}`);
    // Un volet de récepteur ouvert : ses graphiques se dessinent à sa taille.
    if (!box.dataset.toggle) { box.dataset.toggle = "1"; box.addEventListener("toggle", () => drawCharts(), true); }
    box.querySelectorAll(".rng button").forEach((b) => b.onclick = () => { RANGE = Number(b.dataset.r); try { localStorage.setItem("rtkc.monitor.range", RANGE); } catch (e) { /* ignoré */ } loadHist(); render(); });
    drawCharts();
  }

  function drawCharts() {
    const box = root(); if (!box || !HIST || !HIST.t) return;
    const t = HIST.t;
    const C = (id, vals, unit, digits, o = {}) => {
      const tl = box.querySelector(`[data-chart="${id}"]`); if (!tl) return;
      chart(tl.querySelector(".ch-host"), t, [{ name: "", values: vals, color: "var(--s1)" }], { unit, digits, ...o });
      const [mn, mx] = minmax(vals);
      tl.querySelector(".mm").textContent = mn === null ? "" : `min ${fmt(mn, digits)} · max ${fmt(mx, digits)} ${unit}`;
    };
    const kbs = (a) => (a || []).map(kB);
    C("cpu", HIST.cpu, "%", 0, { yMax: 100 });
    C("temp", HIST.temp, "°C", 1, { floor: 60 });
    C("mem", HIST.mem, "%", 0, { yMax: 100 });
    C("disk", HIST.disk, "%", 1, { yMax: 100 });
    C("load", HIST.load1, "", 2, { floor: 1 });
    C("rx", kbs(HIST.rx_bps), "ko/s", 1);
    C("tx", kbs(HIST.tx_bps), "ko/s", 1);
    (HIST.pipelines || []).forEach((p, k) => {
      C(`in:${k}`, kbs(p.in_bps), "ko/s", 2);
      C(`sats:${k}`, p.sats, "", 0, { floor: 10 });
      C(`lat:${k}`, p.latency_ms, "ms", 0, { floor: 500 });
      const tl = box.querySelector(`[data-chart="w:out:${k}"]`);
      const nowp = (NOW && NOW.pipelines || [])[k];
      if (tl && nowp) {
        const idx = netIdx(nowp);
        const outs = idx.slice(0, 3).map((j) => (p.outputs || [])[j]).filter(Boolean);
        chart(tl.querySelector(".ch-host"), t, outs.map((o, j) => ({ name: o.label, values: kbs(o.bps), color: `var(--s${j + 1})` })), { unit: "ko/s", digits: 2, wide: true, labels: true, aria: "débit vers les casters" });
        const avail = outs.map((o) => { const v = (o.ok || []); return v.length ? `${o.label} en service ${fmt(100 * v.filter(Boolean).length / v.length, 1)} %` : ""; }).filter(Boolean).join(" · ");
        tl.querySelector(".mm").textContent = avail + (idx.length > 3 ? ` · ${idx.length - 3} autre(s) sortie(s) dans le tableau` : "");
        const v = tl.querySelector(".v"); if (v) v.remove();
      }
    });
  }

  async function loadNow() {
    try { const r = await fetch("api/monitor", { cache: "no-store" }); if (r.ok) { NOW = await r.json(); if (!HOVER) render(); } }
    catch (e) { /* la page d'état signale déjà l'injoignabilité */ }
  }
  async function loadHist() {
    try { const r = await fetch(`api/monitor/history?minutes=${RANGE}&points=240`, { cache: "no-store" }); if (r.ok) { HIST = await r.json(); if (!HOVER) drawCharts(); } }
    catch (e) { /* idem */ }
  }
  function init() {
    if (!root()) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    // Pas de redessin sous le pointeur (l'infobulle ne disparaît pas pendant la lecture).
    root().addEventListener("pointerenter", () => { HOVER = true; });
    root().addEventListener("pointerleave", () => { HOVER = false; render(); });
    let rz = null;
    window.addEventListener("resize", () => { clearTimeout(rz); rz = setTimeout(drawCharts, 150); });
    render(); loadNow(); loadHist();
    TIMER_NOW = setInterval(loadNow, 10000);
    TIMER_H = setInterval(loadHist, 30000);
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
