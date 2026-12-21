/*
 * Station de RTK Community : onglet « Flux » — contrôle des flux RTCM chaîne par chaîne, façon Spider /
 * Pivot : messages par seconde et par type, satellites par constellation, C/N0 moyen par bande,
 * débit reçu, latence (1 h, 6 h, 24 h), C/N0 selon l'élévation, entrées (secours compris),
 * sorties, messages, contrôle croisé des récepteurs. Lit api/status et api/flux/history.
 */
(function () {
  'use strict';
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const root = () => document.getElementById("flux");
  const SYS = { G: "GPS", R: "GLONASS", E: "Galileo", C: "BeiDou", J: "QZSS", S: "SBAS", I: "NavIC" };
  const SYSCOL = { G: "#2c6e8f", R: "#c0503b", E: "#2f9e5b", C: "#d99a1e", J: "#8a5bb5", S: "#7a7a7a", I: "#b0457b" };
  const BAND = { 1: "L1/E1/B1", 2: "L2", 5: "L5/E5a", 6: "E6/B3", 7: "E5b/B2b", 8: "E5ab" };
  const BANDCOL = { 1: "#2a78d6", 2: "#eb6834", 5: "#1baf7a", 6: "#8a5bb5", 7: "#d99a1e", 8: "#b0457b" };
  const PAL = ["#2a78d6", "#eb6834", "#1baf7a", "#8a5bb5", "#d99a1e", "#c0503b", "#2c6e8f", "#b0457b", "#5f8f2a", "#7a7a7a"];
  const MSG = {
    1005: "position de la station", 1006: "position et hauteur", 1007: "antenne", 1008: "antenne et n° de série", 1033: "récepteur et antenne",
    1013: "paramètres du système", 1019: "éphémérides GPS", 1020: "éphémérides GLONASS", 1041: "éphémérides NavIC", 1042: "éphémérides BeiDou",
    1044: "éphémérides QZSS", 1045: "éphémérides Galileo F/NAV", 1046: "éphémérides Galileo I/NAV", 1230: "biais GLONASS",
    4072: "propriétaire u-blox", 4094: "propriétaire Trimble", 4076: "SSR IGS",
  };
  const msmName = (t) => {
    const fam = { 107: "GPS", 108: "GLONASS", 109: "Galileo", 110: "SBAS", 111: "QZSS", 112: "BeiDou", 113: "NavIC" }[Math.floor(t / 10)];
    return fam && t % 10 >= 1 && t % 10 <= 7 ? `${fam} MSM${t % 10}` : null;
  };
  const typeName = (t) => MSG[t] || msmName(+t) || (t >= 1001 && t <= 1012 ? "observations (ancien format)" : "");
  const LV = { receiving: "ok", connected: "ok", listening: "ok", writing: "ok", connecting: "warn", retry: "warn", waiting_data: "warn", silent: "warn", maintenance: "warn", conflict: "warn", error: "error", auth_refused: "error", not_found: "error", disabled: "", absent: "" };
  const NAME = { receiving: "reçoit", connected: "relié", listening: "à l'écoute", writing: "en écriture", connecting: "connexion", retry: "nouvel essai", waiting_data: "attend des données", silent: "muet", maintenance: "maintenance", conflict: "point de montage occupé", error: "erreur", auth_refused: "mot de passe refusé", not_found: "point de montage inconnu", disabled: "suspendu", absent: "débranché" };
  const CSS = `
  #flux .ctl { display: flex; gap: 6px; align-items: center; margin: 4px 0 10px; flex-wrap: wrap; }
  #flux .ctl button { font: inherit; padding: 3px 10px; border-radius: 8px; border: 1px solid var(--line); background: none; color: var(--muted); cursor: pointer; }
  #flux .ctl button.on { color: var(--ink); font-weight: 600; border-color: var(--ink); }
  #flux .chain { border: 1px solid var(--line); border-radius: 12px; padding: 12px 14px; margin: 0 0 16px; background: var(--panel, var(--card)); }
  #flux .chain h4 { margin: 0 0 6px; font-size: 1.05rem; display: flex; flex-wrap: wrap; gap: 8px; align-items: center; }
  #flux .pill { font-size: .8rem; font-weight: 500; padding: 1px 9px; border-radius: 99px; border: 1px solid var(--line); color: var(--muted); }
  #flux .charts { display: grid; grid-template-columns: repeat(auto-fit, minmax(300px, 1fr)); gap: 10px; margin: 8px 0; }
  #flux .ch { border: 1px solid var(--line); border-radius: 10px; padding: 8px 10px; position: relative; min-width: 0; }
  #flux .ch b { font-size: .9rem; } #flux .ch small { color: var(--muted); }
  #flux .ch svg { display: block; width: 100%; height: auto; margin-top: 4px; overflow: visible; }
  #flux .ch svg text { fill: var(--muted); font-size: 11px; }
  #flux .ch .grid { stroke: var(--line); stroke-width: 1; }
  #flux .lg { display: flex; flex-wrap: wrap; gap: 4px 10px; font-size: 13px; color: var(--muted); margin-top: 4px; }
  #flux .lg i { display: inline-block; width: 10px; height: 3px; border-radius: 2px; margin-right: 4px; vertical-align: middle; }
  #flux .tip { position: absolute; pointer-events: none; background: var(--panel, var(--card)); border: 1px solid var(--line); border-radius: 8px; padding: 4px 8px; font-size: .78rem; white-space: nowrap; z-index: 5; box-shadow: 0 2px 8px rgba(0,0,0,.15); }
  #flux table { width: 100%; border-collapse: collapse; font-size: .88rem; font-variant-numeric: tabular-nums; }
  #flux td, #flux th { text-align: left; padding: 4px 6px; border-bottom: 1px solid var(--line); vertical-align: top; }
  #flux th { color: var(--muted); font-weight: 500; } #flux td.r, #flux th.r { text-align: right; }
  #flux .st { font-weight: 600; } #flux .st.ok { color: var(--good-ink); } #flux .st.warn { color: var(--warn-ink); } #flux .st.error { color: var(--crit-ink); }
  #flux .sub { color: var(--muted); font-size: .8rem; }
  #flux { --r1: #2a78d6; --r2: #eb6834; --r3: #1baf7a; --r4: #eda100; }
  @media (prefers-color-scheme: dark) { :root:where(:not([data-theme="light"])) #flux { --r1: #3987e5; --r2: #d95926; --r3: #199e70; --r4: #c98500; } }
  :root[data-theme="dark"] #flux { --r1: #3987e5; --r2: #d95926; --r3: #199e70; --r4: #c98500; }
  #flux .lg i.sw, #flux th i.sw { display: inline-block; width: 10px; height: 10px; border-radius: 3px; margin-right: 5px; vertical-align: baseline; }
  #flux table.cmpt { table-layout: fixed; width: 100%; }
  #flux table.cmpt col.lab { width: 11.5em; }
  #flux table.cmpt th, #flux table.cmpt td { overflow-wrap: anywhere; }
  #flux table.cmpt th[scope=row] { color: var(--ink); font-weight: 600; }
  #flux .cmp-narrow { display: none; }
  #flux .cmpcard { border: 1px solid var(--line); border-radius: 10px; padding: 8px 10px; margin: 0 0 8px; }
  #flux .cmpcard h5 { margin: 0; font-size: 1rem; }
  #flux .cmpcard dl { display: grid; grid-template-columns: minmax(7em, 40%) 1fr; gap: 4px 10px; margin: 6px 0 0; font-size: .88rem; }
  #flux .cmpcard dt { font-weight: 600; } #flux .cmpcard dd { margin: 0; overflow-wrap: anywhere; }
  @media (max-width: 720px) { #flux .cmp-wide { display: none; } #flux .cmp-narrow { display: block; } }
  #flux .av { margin-top: 6px; font-size: .8rem; }
  #flux .av-row { display: grid; grid-template-columns: minmax(6em, 11em) 1fr 4.5em; gap: 8px; align-items: center; margin: 3px 0; }
  #flux .av-n { color: var(--ink); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  #flux .av-p { color: var(--muted); text-align: right; font-variant-numeric: tabular-nums; }
  #flux .av-bar { position: relative; height: 12px; border-radius: 3px; background: var(--line); }
  #flux .av-bar i { position: absolute; top: 0; bottom: 0; border-radius: 3px; }
  #flux .av-on { background: color-mix(in srgb, var(--ok) 55%, transparent); }
  #flux .av-gap { background: var(--err); top: -2px !important; bottom: -2px !important; }
  #flux .av-t { display: flex; justify-content: space-between; color: var(--muted); }
  #flux table.cmpt td b { font-size: 1.02rem; }
  #flux .ch g:hover > rect[rx="3"], #flux .ch g:hover > circle[r="5"] { filter: brightness(1.15); }
  #flux .tables { display: grid; grid-template-columns: repeat(auto-fit, minmax(300px, 1fr)); gap: 12px; margin-top: 6px; }
  `;
  let MIN = 60, LAST = null, HIST = null, TIMER = null, REP = null, REP_AT = 0, PIL = null;
  const fmtT = (ms) => new Date(ms).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
  // Nombres affichés : jamais de flottant brut (9.300000190734863). Virgule décimale en français.
  const dec = (v, n) => { const x = Number(v); if (v === null || v === undefined || !isFinite(x)) return "—"; const t = x.toFixed(n); return window.RtkcI18n && window.RtkcI18n.lang() === "en" ? t : t.replace(".", ","); };
  const int = (v) => dec(v, 0);
  // Nom court d'un port : « série /dev/serial/by-id/usb-Septentrio_…-if00 à 115200 bauds » → « Septentrio_… » ; le libellé complet reste au survol.
  const shortPort = (label) => { const m = String(label || "").match(/\/dev\/(?:serial\/by-id\/)?(\S+)/); if (!m) return String(label || ""); return m[1].replace(/^usb-/, "").replace(/-if\d+(-port\d+)?$/, "").replace(/_/g, " "); };
  const nice = (v) => Math.abs(v) >= 100 ? Math.round(v) : Math.abs(v) >= 10 ? v.toFixed(1) : v.toFixed(2);

  /** Graphique de lignes (plusieurs séries, même unité) ; survol : valeurs à l'instant pointé. */
  function chart(title, unit, t, series, opt) {
    opt = opt || {};
    const W = 560, H = 150, L = 38, R = 8, T = 8, B = 18;
    const vals = series.flatMap((s) => s.v.filter((x) => x !== null && x !== undefined));
    if (!t || t.length < 2 || !vals.length) return `<div class="ch"><b>${esc(title)}</b> <small>${esc(unit)}</small><p class="sub">pas encore de données</p></div>`;
    let lo = opt.min !== undefined ? opt.min : Math.min(...vals), hi = Math.max(...vals);
    if (opt.min === undefined) lo = Math.min(lo, hi - 1);
    if (hi - lo < 1e-6) hi = lo + 1;
    const pad = (hi - lo) * 0.08; hi += pad; if (opt.min === undefined) lo -= pad;
    const x = (i) => L + (W - L - R) * i / (t.length - 1);
    const y = (v) => T + (H - T - B) * (1 - (v - lo) / (hi - lo));
    let g = "";
    for (let k = 0; k <= 3; k++) { const v = lo + (hi - lo) * k / 3, yy = y(v); g += `<line class="grid" x1="${L}" x2="${W - R}" y1="${yy.toFixed(1)}" y2="${yy.toFixed(1)}"/><text x="${L - 4}" y="${(yy + 3).toFixed(1)}" text-anchor="end">${nice(v)}</text>`; }
    g += `<text x="${L}" y="${H - 4}">${fmtT(t[0])}</text><text x="${W - R}" y="${H - 4}" text-anchor="end">${fmtT(t[t.length - 1])}</text>`;
    for (const s of series) {
      let d = "", pen = false;
      s.v.forEach((v, i) => { if (v === null || v === undefined) { pen = false; return; } d += `${pen ? "L" : "M"}${x(i).toFixed(1)},${y(v).toFixed(1)}`; pen = true; });
      g += `<path d="${d}" fill="none" stroke="${s.c}" stroke-width="1.6" stroke-linejoin="round"/>`;
    }
    const data = encodeURIComponent(JSON.stringify({ t, s: series.map((s) => ({ n: s.n, c: s.c, v: s.v })), unit, L, R, W }));
    return `<div class="ch" data-chart="${data}"><b>${esc(title)}</b> <small>${esc(unit)}</small>
      <svg viewBox="0 0 ${W} ${H}">${g}<line class="cross" x1="0" x2="0" y1="${T}" y2="${H - B}" stroke="var(--muted)" stroke-dasharray="3 3" visibility="hidden"/></svg>
      <div class="lg">${series.map((s) => `<span><i style="background:${s.c}"></i>${esc(s.n)}</span>`).join("")}</div></div>`;
  }
  function wireCharts(el) {
    el.querySelectorAll(".ch[data-chart]").forEach((box) => {
      const d = JSON.parse(decodeURIComponent(box.dataset.chart)), svg = box.querySelector("svg"), cross = svg.querySelector(".cross");
      let tip = null;
      svg.onmousemove = (ev) => {
        const r = svg.getBoundingClientRect(), px = (ev.clientX - r.left) / r.width * d.W;
        const i = Math.max(0, Math.min(d.t.length - 1, Math.round((px - d.L) / (d.W - d.L - d.R) * (d.t.length - 1))));
        const xx = d.L + (d.W - d.L - d.R) * i / (d.t.length - 1);
        cross.setAttribute("x1", xx); cross.setAttribute("x2", xx); cross.setAttribute("visibility", "visible");
        if (!tip) { tip = document.createElement("div"); tip.className = "tip"; box.appendChild(tip); }
        tip.innerHTML = `<b>${fmtT(d.t[i])}</b><br>` + d.s.filter((s) => s.v[i] !== null && s.v[i] !== undefined).map((s) => `<span style="color:${s.c}">●</span> ${esc(s.n)} : ${nice(s.v[i])} ${esc(d.unit)}`).join("<br>");
        const bx = box.getBoundingClientRect();
        tip.style.left = Math.min(Math.max(0, ev.clientX - bx.left + 12), bx.width - tip.offsetWidth - 4) + "px"; tip.style.top = "26px";
      };
      svg.onmouseleave = () => { cross.setAttribute("visibility", "hidden"); if (tip) { tip.remove(); tip = null; } };
    });
  }
  /** C/N0 de chaque signal selon l'élévation (instant présent), couleur par bande. */
  function scatter(p) {
    const pts = [];
    for (const s of p.sky || []) {
      if (s.el === null || s.el === undefined) continue;
      for (const [sig, c] of Object.entries(s.cnr || {})) pts.push({ el: s.el, c, b: sig[0], sat: s.sat, sig });
    }
    if (!pts.length) return `<div class="ch"><b>C/N0 selon l'élévation</b> <small>dB-Hz</small><p class="sub">en attente des éphémérides et de la position</p></div>`;
    const W = 560, H = 150, L = 38, R = 8, T = 8, B = 18, lo = 15, hi = 60;
    const x = (e) => L + (W - L - R) * Math.max(0, Math.min(90, e)) / 90, y = (c) => T + (H - T - B) * (1 - (Math.max(lo, Math.min(hi, c)) - lo) / (hi - lo));
    let g = "";
    for (const v of [20, 30, 40, 50]) g += `<line class="grid" x1="${L}" x2="${W - R}" y1="${y(v)}" y2="${y(v)}"/><text x="${L - 4}" y="${y(v) + 3}" text-anchor="end">${v}</text>`;
    for (const e of [0, 30, 60, 90]) g += `<text x="${x(e)}" y="${H - 4}" text-anchor="middle">${e}°</text>`;
    for (const q of pts) g += `<circle cx="${x(q.el).toFixed(1)}" cy="${y(q.c).toFixed(1)}" r="2.6" fill="${BANDCOL[q.b] || "#888"}" fill-opacity=".8"><title>${esc(q.sat)} ${esc(q.sig)} : ${dec(q.c, 1)} dB-Hz à ${int(q.el)}°</title></circle>`;
    const bands = [...new Set(pts.map((q) => q.b))].sort();
    return `<div class="ch"><b>C/N0 selon l'élévation</b> <small>dB-Hz · un point par signal</small><svg viewBox="0 0 ${W} ${H}">${g}</svg>
      <div class="lg">${bands.map((b) => `<span><i style="background:${BANDCOL[b] || "#888"}"></i>${esc(BAND[b] || b)}</span>`).join("")}</div></div>`;
  }
  /** Vue du ciel (7/11) : carte polaire, nord en haut, zénith au centre ; un point par satellite,
   *  couleur de la constellation, plus clair quand son meilleur C/N0 est faible. Un secteur vide
   *  montre une obstruction. */
  function polar(p) {
    const sats = (p.sky || []).filter((s) => s.az !== null && s.az !== undefined && s.el !== null && s.el !== undefined && s.el >= 0);
    if (!sats.length) return `<div class="ch"><b>Vue du ciel</b><p class="sub">en attente des éphémérides et de la position</p></div>`;
    const S = 240, c = S / 2, R = c - 18;
    const xy = (az, el) => { const r = R * (90 - el) / 90, a = az * Math.PI / 180; return [c + r * Math.sin(a), c - r * Math.cos(a)]; };
    let g = "";
    for (const e of [0, 30, 60]) g += `<circle class="grid" cx="${c}" cy="${c}" r="${(R * (90 - e) / 90).toFixed(1)}" fill="none"/>`;
    for (const az of [0, 45, 90, 135]) { const [x1, y1] = xy(az, 0), [x2, y2] = xy(az + 180, 0); g += `<line class="grid" x1="${x1.toFixed(1)}" y1="${y1.toFixed(1)}" x2="${x2.toFixed(1)}" y2="${y2.toFixed(1)}"/>`; }
    for (const [t, az] of [["N", 0], ["E", 90], ["S", 180], ["O", 270]]) { const [x, y] = xy(az, -9); g += `<text x="${x.toFixed(1)}" y="${(y + 3.5).toFixed(1)}" text-anchor="middle">${t}</text>`; }
    for (const e of [30, 60]) g += `<text x="${(c + 2).toFixed(1)}" y="${(c - R * (90 - e) / 90 + 9).toFixed(1)}">${e}°</text>`;
    for (const s of sats) {
      const best = Math.max(0, ...Object.values(s.cnr || {}));
      const op = best ? Math.max(0.3, Math.min(1, (best - 20) / 25)) : 0.3;
      const [x, y] = xy(s.az, s.el);
      g += `<g><circle cx="${x.toFixed(1)}" cy="${y.toFixed(1)}" r="6" fill="${SYSCOL[s.sys] || "#888"}" fill-opacity="${op.toFixed(2)}"/><text x="${x.toFixed(1)}" y="${(y - 8).toFixed(1)}" text-anchor="middle" style="font-size:8px">${esc(s.sat)}</text><title>${esc(s.sat)} : azimut ${Math.round(s.az)}°, élévation ${Math.round(s.el)}°${best ? `, ${dec(best, 1)} dB-Hz` : ""}</title></g>`;
    }
    const sys = [...new Set(sats.map((s) => s.sys))].sort();
    return `<div class="ch"><b>Vue du ciel</b> <small>${sats.length} satellites · nord en haut · pâle = signal faible</small><svg viewBox="0 0 ${S} ${S}" style="max-width:320px;margin:4px auto 0">${g}</svg>
      <div class="lg">${sys.map((k) => `<span><i style="background:${SYSCOL[k] || "#888"}"></i>${esc(SYS[k] || k)}</span>`).join("")}</div></div>`;
  }
  function chainCard(s, p, h) {
    const sats = Object.entries(p.obs.satellites || {}).map(([k, v]) => `${SYS[k] || k} ${int(v)}`).join(" · ") || "aucun satellite";
    const ai = p.inputs[p.active_input ?? 0];
    let charts = "";
    if (h) {
      const tt = Object.entries(h.types || {}).map(([k, v]) => ({ k, v, m: Math.max(0, ...v.filter((z) => z !== null)) })).sort((a, b) => b.m - a.m).slice(0, 10);
      charts += chart("Messages RTCM par seconde", "msg/s", h.t, tt.map((x, i) => ({ n: `${x.k}${typeName(x.k) ? " " + typeName(x.k) : ""}`, c: PAL[i % PAL.length], v: x.v })), { min: 0 });
      charts += chart("Satellites par constellation", "satellites", h.t, Object.entries(h.sats || {}).map(([k, v]) => ({ n: SYS[k] || k, c: SYSCOL[k] || "#888", v })), { min: 0 });
      charts += chart("C/N0 moyen par bande", "dB-Hz (au-dessus de 15°)", h.t, Object.entries(h.cn0 || {}).map(([k, v]) => ({ n: BAND[k] || k, c: BANDCOL[k] || "#888", v })));
      charts += chart("Débit reçu du récepteur", "o/s", h.t, [{ n: "débit", c: "#2a78d6", v: h.in_bps }], { min: 0 });
      charts += chart("Latence", "ms", h.t, [{ n: "latence", c: "#eb6834", v: h.latency_ms }]);
    }
    charts += scatter(p);
    charts += polar(p);
    const av = p.autonomous_position;
    charts += `<div class="sub"><b>Contrôle autonome</b> · ${av && Array.isArray(av.median_enu_m) && av.median_enu_m.every(Number.isFinite) ? `E/N/H : ${av.median_enu_m.map((v) => dec(v, 2)).join(" / ")} m · ${int(av.n_solutions)} solutions` : "En attente de solutions récentes"}<br>Contrôle grossier, au mètre près : la station calcule seule sa position avec les mesures de code du récepteur et la compare à la position déclarée, pour repérer une erreur de saisie ou de repère. Ce n'est pas une mesure précise et rien n'est corrigé automatiquement.</div>`;
    const rate = (t) => { const v = h && h.types && h.types[t]; if (!v) return null; for (let i = v.length - 1; i >= 0; i--) if (v[i] !== null) return v[i]; return null; };
    const ins = p.inputs.map((i, k) => `<tr><td>${k === p.active_input ? "●" : "○"} <span class="st ${LV[i.state] || ""}">${esc(NAME[i.state] || i.state)}</span><div class="sub">${esc(i.label)}${k > 0 ? " · secours " + k : ""}</div>${i.last_error && i.state !== "receiving" ? `<div class="sub">${esc(i.last_error)}</div>` : ""}</td><td class="r">${(i.frames || 0).toLocaleString()}<div class="sub">${i.crc_errors} corrompue(s)</div></td><td class="r">${i.last_frame_ms ? ((s.now_ms - i.last_frame_ms) / 1000).toFixed(1) + " s" : "—"}</td></tr>`).join("");
    const outs = p.outputs.map((o) => `<tr><td><span class="st ${LV[o.state] || ""}">${esc(NAME[o.state] || o.state)}</span><div class="sub">${esc(o.name ? o.name + " · " : "")}${esc(o.label)}${o.antenna === "null" ? " · ADVNULLANTENNA" : ""}</div>${o.last_error && o.state !== "connected" ? `<div class="sub">${esc(o.last_error)}</div>` : ""}</td><td class="r">${(o.frames_sent || 0).toLocaleString()}<div class="sub">${o.clients ? o.clients + " client(s)" : (o.sessions || 0) + " session(s)"}</div></td></tr>`).join("");
    const types = Object.entries(p.types || {}).sort((a, b) => +a[0] - +b[0]).map(([t, v]) => { const r = rate(t); return `<tr><td>${esc(t)}<div class="sub">${esc(typeName(t))}</div></td><td class="r">${r === null ? "—" : nice(r) + "/s"}</td><td class="r">${v.count.toLocaleString()}</td><td class="r">${((s.now_ms - v.last_ms) / 1000).toFixed(0)} s</td></tr>`; }).join("");
    return `<div class="chain" data-sub="detail"><h4>${esc(p.id)} <span class="pill">${esc(sats)}</span><span class="pill">latence ${int(p.obs.latency_ms)} ms</span><span class="pill">station ${esc(p.obs.station_id ?? "—")}</span><span class="pill">position ${esc({ declared: "déclarée", injected: "émise par la station", receiver: "du récepteur" }[p.obs.position_source] || "absente")}</span>${p.switches ? `<span class="pill">${p.switches} bascule(s)</span>` : ""}${p.complete ? `<span class="pill">complétée par ${esc(p.complete.from.join(", "))}${(p.complete.missing || []).length ? ` : ${esc(p.complete.missing.map((c) => SYS[c] || c).join(", "))} pris` : " (rien à prendre)"} · ${esc(p.complete.added)} messages ajoutés</span>` : ""}</h4>
      <div class="sub">${ai ? esc(ai.label) : ""} · ${p.frames_out.toLocaleString()} trames émises · ${p.rewritten} réécrites · ${p.injected} injectées · ${p.filtered} filtrées${p.standby_frames ? ` · ${p.standby_frames} de secours écartées` : ""}</div>
      <div class="charts">${charts}</div>
      <div class="tables">
        <div><b>Entrées</b><table><tr><th>État</th><th class="r">Trames</th><th class="r">Dernière</th></tr>${ins}</table></div>
        <div><b>Sorties</b><table><tr><th>État</th><th class="r">Trames</th></tr>${outs || '<tr><td colspan="2" class="sub">aucune</td></tr>'}</table></div>
        <div><b>Messages</b><table><tr><th>Type</th><th class="r">Débit</th><th class="r">Nombre</th><th class="r">Âge</th></tr>${types || '<tr><td colspan="4" class="sub">aucun</td></tr>'}</table></div>
      </div></div>`;
  }

  // ---------- Comparaison des récepteurs (affichée seulement s'il y en a plusieurs) ----------
  // Une couleur par récepteur, la même partout (tableau, barres, courbes) ; valeurs en clair dans le
  // tableau, donc jamais la couleur seule. Palette vérifiée en clair et en sombre (daltonisme compris).
  const RCOL = ["var(--r1)", "var(--r2)", "var(--r3)", "var(--r4)"];
  const SYSORDER = ["G", "R", "E", "C", "J", "I", "S"];
  const sum = (o) => Object.values(o || {}).reduce((a, v) => a + (Number(v) || 0), 0);
  const mean = (xs) => { const v = xs.filter((x) => typeof x === "number" && isFinite(x)); return v.length ? v.reduce((a, b) => a + b, 0) / v.length : null; };
  const cm = (v) => v === null || v === undefined ? "—" : (v >= 0 ? "+" : "−") + Math.abs(v * 100).toFixed(1).replace(".", ",");
  /** Barres groupées : une famille de barres par constellation, une barre par récepteur. */
  function bars(title, unit, groups, names, values) {
    const W = 560, H = 150, L = 30, R = 8, T = 14, B = 20;
    const hi = Math.max(1, ...values.flat().filter((v) => v !== null));
    const gw = (W - L - R) / groups.length, bw = Math.min(26, (gw - 16) / names.length - 2);
    const y = (v) => T + (H - T - B) * (1 - v / hi);
    let g = "";
    for (let k = 0; k <= 2; k++) { const v = hi * k / 2, yy = y(v); g += `<line class="grid" x1="${L}" x2="${W - R}" y1="${yy.toFixed(1)}" y2="${yy.toFixed(1)}"/><text x="${L - 4}" y="${(yy + 3).toFixed(1)}" text-anchor="end">${Math.round(v)}</text>`; }
    groups.forEach((gn, i) => {
      const x0 = L + gw * i + (gw - names.length * (bw + 2)) / 2;
      g += `<text x="${(L + gw * (i + 0.5)).toFixed(1)}" y="${H - 5}" text-anchor="middle">${esc(gn)}</text>`;
      names.forEach((n, j) => {
        const v = values[j][i]; if (v === null) return;
        const x = x0 + j * (bw + 2), yy = y(v), h = Math.max(1, H - B - yy);
        g += `<g><rect x="${x.toFixed(1)}" y="${yy.toFixed(1)}" width="${bw.toFixed(1)}" height="${h.toFixed(1)}" rx="3" fill="${RCOL[j % 4]}"/><rect x="${x.toFixed(1)}" y="${T}" width="${bw.toFixed(1)}" height="${H - B - T}" fill="transparent"/><text x="${(x + bw / 2).toFixed(1)}" y="${(yy - 3).toFixed(1)}" text-anchor="middle">${int(v)}</text><title>${esc(n)} · ${esc(gn)} : ${int(v)} ${esc(unit)}</title></g>`;
      });
    });
    return `<div class="ch"><b>${esc(title)}</b> <small>${esc(unit)} · en ce moment</small><svg viewBox="0 0 ${W} ${H}" role="img" aria-label="${esc(title)}">${g}</svg>
      <div class="lg">${names.map((n, j) => `<span><i class="sw" style="background:${RCOL[j % 4]}"></i>${esc(n)}</span>`).join("")}</div></div>`;
  }
  /** Cible des écarts de position : est à droite, nord en haut, cercles de tolérance en centimètres. */
  function target(points, rings, note) {
    const S = 220, c = S / 2, far = Math.max(rings[rings.length - 1] * 1.25, ...points.map((p) => Math.hypot(p.e, p.n) * 1.15)), k = (c - 16) / far;
    let g = `<line class="grid" x1="${c}" y1="12" x2="${c}" y2="${S - 12}"/><line class="grid" x1="12" y1="${c}" x2="${S - 12}" y2="${c}"/>`;
    for (const r of rings) g += `<circle class="grid" cx="${c}" cy="${c}" r="${(r * k).toFixed(1)}" fill="none" stroke-dasharray="3 3"/><text x="${(c + r * k * 0.71 + 2).toFixed(1)}" y="${(c - r * k * 0.71 - 2).toFixed(1)}">${String(r).replace(".", ",")} cm</text>`;
    g += `<text x="${S - 12}" y="${c - 4}" text-anchor="end">est</text><text x="${c + 4}" y="20">nord</text>`;
    points.forEach((p) => { const x = c + p.e * k, y = c - p.n * k; g += `<g><circle cx="${x.toFixed(1)}" cy="${y.toFixed(1)}" r="12" fill="transparent"/><circle cx="${x.toFixed(1)}" cy="${y.toFixed(1)}" r="5" fill="${p.c}" stroke="var(--panel, var(--card))" stroke-width="2"/><title>${esc(p.name)} : est ${cm(p.e / 100)} · nord ${cm(p.n / 100)}${p.h === null ? "" : " · haut " + cm(p.h / 100)} cm</title></g>`; });
    return `<div class="ch"><b>Écart de position</b> <small>cm · vu de dessus</small><svg viewBox="0 0 ${S} ${S}" style="max-width:260px;margin:4px auto 0" role="img" aria-label="Écart de position, vu de dessus">${g}</svg>
      <div class="lg">${points.map((p) => `<span><i class="sw" style="background:${p.c}"></i>${esc(p.name)} : est ${cm(p.e / 100)} · nord ${cm(p.n / 100)}${p.h === null ? "" : " · haut " + cm(p.h / 100)} cm</span>`).join("")}</div>${note ? `<div class="sub">${esc(note)}</div>` : ""}</div>`;
  }
  // Récepteurs débranchés : hors comparaison, totaux et disponibilité, sauf « afficher les récepteurs
  // débranchés » (même choix que l'onglet État).
  const shown = (s) => window.RtkcUI.shownPipelines((s && s.pipelines) || []);
  const shownIds = () => new Set(shown(LAST).map((p) => p.id));
  function hiddenNote(s) {
    const off = ((s && s.pipelines) || []).filter(window.RtkcUI.unplugged);
    if (!off.length || (s.pipelines || []).length < 2) return "";
    const on = window.RtkcUI.showUnplugged();
    return `<p class="sub unplugnote">${on ? "Récepteurs débranchés affichés" : `${off.length === 1 ? "1 récepteur débranché masqué" : `${off.length} récepteurs débranchés masqués`} : ${esc(off.map((p) => p.id).join(", "))}`} · <label><input type="checkbox" class="unplugshow" ${on ? "checked" : ""}> afficher les récepteurs débranchés</label></p>`;
  }
  function compare(s, byId) {
    const ps = shown(s).filter((p) => p.obs);
    if (ps.length < 2) return "";
    const rep = {}, pil = {};
    for (const c of (REP && REP.chains) || []) rep[c.id] = c;
    for (const c of (PIL && PIL.chains) || []) pil[c.id] = c;
    const sw = (j) => `<i class="sw" style="background:${RCOL[j % 4]}"></i>`;
    const cn0 = (p) => mean((p.sky || []).flatMap((q) => Object.values(q.cnr || {})));
    // Large écran : un tableau à colonnes égales qui tient dans la page (libellés renvoyés à la ligne,
    // nom court du port, chemin complet au survol). Écran étroit : une fiche par récepteur (transposé).
    const ROWS = [];
    const row = (label, help, cell) => { ROWS.push({ label, help, cell }); return `<tr><th scope="row">${label}${help ? `<div class="sub">${help}</div>` : ""}</th>${ps.map((p, j) => `<td>${cell(p, j)}</td>`).join("")}</tr>`; };
    const port = (p) => { const ai = p.inputs[p.active_input ?? 0] || p.inputs[0]; return ai ? `<div class="sub" title="${esc(ai.label)}">${esc(shortPort(ai.label))}</div>` : ""; };
    const head = `<colgroup><col class="lab">${ps.map(() => "<col>").join("")}</colgroup><tr><th></th>${ps.map((p, j) => `<th scope="col">${sw(j)}<b style="color:var(--ink)">${esc(p.id)}</b>${port(p)}</th>`).join("")}</tr>`;
    const rows = [
      row("Flux", "entrée du récepteur, sorties", (p) => {
        const ai = p.inputs[p.active_input ?? 0], st = ai ? ai.state : "";
        const outs = (p.outputs || []).filter((o) => o.state !== "disabled"), up = outs.filter((o) => ["connected", "listening", "writing"].includes(o.state)).length;
        return `<span class="st ${LV[st] || ""}">${esc(NAME[st] || st || "—")}</span><div class="sub">${outs.length ? `${up} sortie(s) en service sur ${outs.length}` : "aucune sortie"}</div>`;
      }),
      row("Satellites suivis", "", (p) => { const o = p.obs.satellites || {}; return `<b>${int(sum(o))}</b><div class="sub">${SYSORDER.filter((k) => o[k] !== undefined).map((k) => `${SYS[k] || k} ${int(o[k])}`).join(" · ") || "aucun"}</div>`; }),
      row("C/N0 moyen", "force du signal, dB-Hz", (p) => { const v = cn0(p); return v === null ? "—" : `<b>${dec(v, 1)}</b> dB-Hz`; }),
      row("Sauts de cycle", "pour 1 000 mesures, sur 15 min", (p) => { const sg = rep[p.id] && rep[p.id].signal && rep[p.id].signal.last; return sg && typeof sg.slips_per_1000 === "number" ? `<b>${dec(sg.slips_per_1000, 1)}</b>` : `— <div class="sub">première mesure après 15 min</div>`; }),
      row("Latence", "retard du flux, ms", (p) => { const r = rep[p.id] && rep[p.id].latency_ms; return `${p.obs.latency_ms === null || p.obs.latency_ms === undefined ? "—" : `<b>${int(p.obs.latency_ms)}</b> ms`}${r && r.p50 !== null && r.p50 !== undefined ? `<div class="sub">médiane ${int(r.p50)} · 95 % sous ${int(r.p95)}</div>` : ""}`; }),
      row("Disponibilité", "depuis 24 h au plus", (p) => { const r = rep[p.id]; return r ? `<span class="st ${r.availability_pct >= 99.5 ? "ok" : r.availability_pct >= 95 ? "warn" : "error"}">${dec(r.availability_pct, 1)} %</span><div class="sub">${(r.gaps || []).length ? `${r.gaps.length} coupure(s)` : "aucune coupure"}</div>` : "—"; }),
      row("Position", "", (p) => esc({ declared: "déclarée", injected: "émise par la station", receiver: "du récepteur" }[p.obs.position_source] || "absente")),
      row("Écart de position", "par rapport à la position déclarée", (p) => {
        const c = pil[p.id], av = p.autonomous_position;
        if (c && c.median_enu_m) return `est ${cm(c.median_enu_m[0])} · nord ${cm(c.median_enu_m[1])} · haut ${cm(c.median_enu_m[2])} cm<div class="sub">mesuré depuis ${esc(c.reference)} (RTK)</div>`;
        if (av && Array.isArray(av.median_enu_m) && av.median_enu_m.every(Number.isFinite)) return `est ${dec(av.median_enu_m[0], 2)} · nord ${dec(av.median_enu_m[1], 2)} · haut ${dec(av.median_enu_m[2], 2)} m<div class="sub" title="La station calcule seule sa position avec les mesures de code du récepteur (précision de l'ordre du mètre) et la compare à la position déclarée : cela repère une grosse erreur de saisie ou de repère, pas un déplacement de quelques centimètres.">contrôle grossier, au mètre près (pas une mesure précise)</div>`;
        return `— <div class="sub">réglez « Contrôle de position » (Réglages)</div>`;
      }),
    ].join("");
    const keys = SYSORDER.filter((k) => ps.some((p) => (p.obs.satellites || {})[k] !== undefined));
    const names = ps.map((p) => p.id);
    let charts = bars("Satellites par constellation", "satellites", keys.map((k) => SYS[k] || k), names, ps.map((p) => keys.map((k) => (p.obs.satellites || {})[k] ?? null)));
    const h0 = byId[ps[0].id];
    if (h0 && h0.t && h0.t.length > 1) {
      // Même axe de temps pour tous : les relevés sont pris ensemble, toutes les 10 s.
      const at = (h, f) => { if (!h) return h0.t.map(() => null); const v = f(h); if (h.t.length === h0.t.length) return v; const m = new Map(h.t.map((t, i) => [Math.round(t / 10000), v[i]])); return h0.t.map((t) => m.has(Math.round(t / 10000)) ? m.get(Math.round(t / 10000)) : null); };
      const total = (h) => h.t.map((_, i) => { const v = Object.values(h.sats || {}).map((a) => a[i]).filter((x) => x !== null && x !== undefined); return v.length ? v.reduce((a, b) => a + b, 0) : null; });
      const cn = (h) => h.t.map((_, i) => mean(Object.values(h.cn0 || {}).map((a) => a[i])));
      const ser = (f) => ps.map((p, j) => ({ n: p.id, c: RCOL[j % 4], v: at(byId[p.id], f) }));
      charts += chart("Satellites suivis", "satellites, toutes constellations", h0.t, ser(total), { min: 0 });
      charts += chart("C/N0 moyen", "dB-Hz (au-dessus de 15°)", h0.t, ser(cn));
      charts += chart("Latence", "ms", h0.t, ser((h) => h.latency_ms));
    }
    return `<div class="chain cmp" data-sub="comparaison"><h4>Comparaison des récepteurs <span class="pill">${ps.length} récepteurs</span></h4>
      <div class="tbl cmp-wide"><table class="cmpt">${head}${rows}</table></div>
      <div class="cmp-narrow">${ps.map((p, j) => `<div class="cmpcard"><h5>${sw(j)}${esc(p.id)}</h5>${port(p)}<dl>${ROWS.map((r) => `<dt>${r.label}</dt><dd>${r.cell(p, j)}</dd>`).join("")}</dl></div>`).join("")}</div>
      <div class="charts">${charts}</div>
      <div class="sub">Côte à côte : ce que chaque récepteur reçoit en ce moment, et son comportement sur la période choisie en haut. Deux récepteurs sur la même antenne doivent voir à peu près les mêmes satellites, avec un signal et une latence proches ; un écart durable désigne le récepteur, son câble ou son réglage.</div></div>`;
  }
  /** Disponibilité du flux : une bande par récepteur, les coupures en rouge (survol : début et durée). */
  function strips() {
    const ids = shownIds(), cs = ((REP && REP.chains) || []).filter((c) => ids.has(c.id));
    if (!cs.length) return "";
    const from = Math.min(...cs.map((c) => c.from_ms)), to = Math.max(...cs.map((c) => c.to_ms));
    if (!(to > from)) return "";
    // En HTML (pas en SVG agrandi avec la page) : les noms gardent la taille du texte des autres graphiques.
    const pct = (t) => (100 * (t - from) / (to - from)).toFixed(2);
    const dur = (v) => v >= 3600 ? `${Math.floor(v / 3600)} h ${Math.round(v % 3600 / 60)} min` : v >= 60 ? `${Math.round(v / 60)} min` : `${v} s`;
    const rows = cs.map((c) => `<div class="av-row"><span class="av-n" title="${esc(c.id)}">${esc(c.id)}</span><div class="av-bar"><i class="av-on" style="left:${pct(c.from_ms)}%;width:${Math.max(0.3, pct(c.to_ms) - pct(c.from_ms))}%" title="${esc(c.id)} : flux reçu ${dec(c.availability_pct, 1)} % du temps"></i>${(c.gaps || []).map((q) => `<i class="av-gap" style="left:${pct(q.from_ms)}%;width:max(3px, ${(pct(q.from_ms + q.s * 1000) - pct(q.from_ms)).toFixed(2)}%)" title="${esc(c.id)} : coupure de ${esc(dur(q.s))}, le ${esc(new Date(q.from_ms).toLocaleString())}"></i>`).join("")}</div><span class="av-p">${dec(c.availability_pct, 1)} %</span></div>`).join("");
    return `<div class="chain" data-sub="disponibilite"><div class="ch"><b>Disponibilité du flux</b> <small>une bande par récepteur</small><div class="av" role="img" aria-label="Disponibilité du flux dans le temps">${rows}<div class="av-row av-axis"><span class="av-n"></span><div class="av-t"><span>${esc(new Date(from).toLocaleString([], { day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit" }))}</span><span>${esc(fmtT(to))}</span></div><span class="av-p"></span></div></div>
      <div class="lg"><span><i class="sw" style="background:var(--ok);opacity:.55"></i>flux reçu</span><span><i class="sw" style="background:var(--err)"></i>coupure de plus de 30 s (survol : début et durée)</span></div></div></div>`;
  }
  // Contrôle de position de l'antenne (ligne de base RTK depuis un autre récepteur, chaque seconde).
  function pilier() {
    if (!PIL || !(PIL.chains || []).length) return "";
    const ST = { waiting: ["", "en attente des flux"], converging: ["warn", "convergence"], ok: ["ok", "à sa place"], drift: ["warn", "écart durable"], moved: ["error", "mouvement brusque"] };
    const cm = (v) => v === null || v === undefined ? "—" : (v >= 0 ? "+" : "−") + Math.abs(v * 100).toFixed(1).replace(".", ",");
    const enu = (e) => e ? `est ${cm(e[0])} · nord ${cm(e[1])} · haut ${cm(e[2])} cm` : "—";
    const rows = PIL.chains.map((c) => {
      const [lvl, txt] = ST[c.state] || ["", c.state];
      const l = c.last || {};
      return `<tr><td><b>${esc(c.id)}</b><div class="sub">depuis ${esc(c.reference)}</div></td><td><span class="st ${lvl}">${esc(txt)}</span>${c.note ? `<div class="sub">${esc(c.note)}</div>` : ""}</td><td class="r">${dec(c.fixed_pct, 1)} %</td><td>${esc(enu(c.median_enu_m))}</td><td>${l.at_ms ? `${l.fixed ? "fixée" : "flottante"} · ${int(l.n_sat)} sat · ${esc(enu(l.enu_m))}` : "—"}</td><td>${c.jump_enu_m ? `${esc(enu(c.jump_enu_m))}<div class="sub">${esc(new Date(c.jump_at_ms).toLocaleString())}</div>` : "aucun"}</td></tr>`;
    }).join("");
    return `<div class="chain" data-sub="comparaison"><h4>Contrôle de position de l'antenne</h4>
      <table><tr><th>Récepteur</th><th>État</th><th class="r">Fixées</th><th>Écart médian à la position déclarée</th><th>Dernière solution</th><th>Mouvement brusque</th></tr>${rows}</table>
      ${(() => { const ids = shown(LAST).map((p) => p.id); const pts = PIL.chains.filter((c) => c.median_enu_m && c.median_enu_m[0] !== null && c.median_enu_m[1] !== null).map((c) => ({ name: c.id, c: RCOL[Math.max(0, ids.indexOf(c.id)) % 4], e: c.median_enu_m[0] * 100, n: c.median_enu_m[1] * 100, h: c.median_enu_m[2] === null || c.median_enu_m[2] === undefined ? null : c.median_enu_m[2] * 100 })); return pts.length ? `<div class="charts">${target(pts, [1.5, 3], "Écart médian de chaque récepteur à sa position déclarée. Cercles : 1,5 cm (écart durable) et 3 cm (mouvement brusque).")}</div>` : ""; })()}
      <div class="sub">Ligne de base RTK calculée par la station chaque seconde ; médiane sur ${esc(Math.round((PIL.chains[0].window_s || 600) / 60))} min. Mouvement brusque : plus de 3 cm d'un coup ; écart durable : plus de 1,5 cm en plan ou 2,5 cm en hauteur.</div></div>`;
  }
  // Qualité sur 24 h (ou depuis le démarrage) : disponibilité, coupures, latence, satellites, C/N0.
  function quality() {
    const ids = shownIds(), chains = ((REP && REP.chains) || []).filter((c) => ids.has(c.id));
    if (!chains.length) return "";
    const dur = (x) => x >= 3600 ? `${Math.floor(x / 3600)} h ${Math.round(x % 3600 / 60)} min` : x >= 60 ? `${Math.round(x / 60)} min` : `${x} s`;
    const rows = chains.map((c) => {
      const lvl = c.availability_pct >= 99.5 ? "ok" : c.availability_pct >= 95 ? "warn" : "error";
      const sats = Object.entries(c.sats || {}).map(([k, v]) => `${SYS[k] || k} ${dec(v, 1)}`).join(" · ") || "—";
      const cn = Object.entries(c.cn0 || {}).map(([k, v]) => `${BAND[k] || k} ${dec(v, 1)}`).join(" · ") || "—";
      const g = c.gaps || [];
      const sg = c.signal && c.signal.last;
      const mp = sg ? Object.entries(sg.mp_rms_m || {}).filter(([, v]) => typeof v === "number").map(([k, v]) => `${k} ${dec(v, 2)}`).join(" · ") : "";
      const sig = sg ? `<span class="st ${sg.igs_ok === true ? "ok" : sg.igs_ok === false ? "warn" : ""}">${sg.igs_ok === true ? "conforme IGS" : sg.igs_ok === false ? "hors seuils IGS" : "—"}</span><div class="sub">multitrajet ${esc(mp || "—")} m · ${sg.slips_per_1000 === null ? "—" : dec(sg.slips_per_1000, 1)} saut(s) / 1 000 · complétude ${sg.completeness === null ? "—" : dec(sg.completeness * 100, 1) + " %"}</div>` : `<span class="sub">première fenêtre de 15 min en cours</span>`;
      return `<tr><td><b>${esc(c.id)}</b></td><td class="r"><span class="st ${lvl}">${dec(c.availability_pct, 1)} %</span></td><td>${g.length ? `${g.length} · ${esc(dur(c.down_s))}<div class="sub">dernière ${esc(new Date(g[g.length - 1].from_ms).toLocaleString())}, ${esc(dur(g[g.length - 1].s))}</div>` : "aucune"}</td><td class="r">${c.latency_ms.p50 === null ? "—" : `${int(c.latency_ms.p50)} / ${int(c.latency_ms.p95)} ms`}</td><td>${esc(sats)}</td><td>${esc(cn)}</td><td>${sig}</td></tr>`;
    }).join("");
    const since = Math.min(...chains.map((c) => c.from_ms));
    return `<div class="chain" data-sub="qualite"><h4>Qualité <span class="pill">depuis ${esc(new Date(since).toLocaleString())}</span></h4>
      <table><tr><th>Récepteur</th><th class="r">Disponibilité</th><th>Coupures de plus de 30 s</th><th class="r">Latence médiane / 95 %</th><th>Satellites moyens</th><th>C/N0 moyen (dB-Hz)</th><th>Signal (dernière fenêtre de 15 min)</th></tr>${rows}</table>
      <div class="sub">Comme le contrôle qualité d'un logiciel de réseau : ce que la station a reçu de chaque récepteur, relevé toutes les 10 s, 24 h au plus. Signal : multitrajet de code par bande (m), sauts de cycle, complétude au-dessus de 10°, seuils IGS (0,30 m, 1 pour 1 000, 95 %).</div></div>`;
  }
  // Détail par récepteur : un récepteur à la fois (celui choisi dans l'onglet État au départ).
  let DET = null;
  function detailPicker(s) {
    const ps = shown(s);
    if (!ps.some((p) => p.id === DET)) {
      let i = 0; try { i = Number(localStorage.getItem("rtkc.station.rcv")) || 0; } catch (e) { /* ignoré */ }
      const want = (s.pipelines || [])[i];
      DET = want && ps.includes(want) ? want.id : (ps[0] || {}).id;
    }
    if (ps.length < 2) return "";
    return `<div class="rtabs" data-sub="detail" role="tablist" aria-label="Récepteur" style="margin:0 0 12px">${ps.map((p) => `<button type="button" role="tab" data-det="${esc(p.id)}" aria-selected="${p.id === DET}">${esc(p.id)}</button>`).join("")}</div>`;
  }
  function render() {
    const el = root(); if (!el || !LAST) return;
    const s = LAST, byId = {};
    for (const c of (HIST && HIST.chains) || []) byId[c.id] = c;
    const cc = (s.crosscheck || []).length ? `<div class="chain" data-sub="detail"><h4>Contrôle croisé des récepteurs <span class="pill">${s.crosscheck.length}</span></h4><ul>${s.crosscheck.map((f) => `<li>${esc(f.message)}</li>`).join("")}</ul><div class="sub">Constats seulement : la station ne coupe ni ne bascule rien.</div></div>` : "";
    window.RtkcUI.morph(el.querySelector(".body"), hiddenNote(s) + (compare(s, byId) || `<div class="chain" data-sub="comparaison"><p class="sub">Un seul récepteur : rien à comparer. Voir « Détail par récepteur ».</p></div>`) + pilier() + quality() + strips() + cc + detailPicker(s) + shown(s).filter((p) => p.id === DET).map((p) => chainCard(s, p, byId[p.id])).join(""));
    wireCharts(el);
    el.querySelectorAll("[data-det]").forEach((b) => b.onclick = () => { DET = b.dataset.det; render(); });
    el.querySelectorAll(".unplugshow").forEach((c) => c.onchange = () => { window.RtkcUI.showUnplugged(c.checked); render(); });
  }
  async function load() {
    const el = root(); if (!el || el.classList.contains("tab-off")) return;
    try {
      const [a, b] = await Promise.all([fetch("api/status", { cache: "no-store" }), fetch(`api/flux/history?minutes=${MIN}&points=240`, { cache: "no-store" })]);
      if (a.ok) LAST = await a.json();
      if (b.ok) HIST = await b.json();
      const pl = await fetch("api/pilier", { cache: "no-store" });
      if (pl.ok) PIL = await pl.json();
      if (Date.now() - REP_AT > 60000) {
        const c = await fetch("api/flux/report?hours=24", { cache: "no-store" });
        if (c.ok) { REP = await c.json(); REP_AT = Date.now(); }
      }
      render();
    } catch (e) { /* la page d'état signale déjà l'injoignabilité */ }
  }
  function init() {
    const el = root(); if (!el) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    el.innerHTML = `<h3>Flux RTCM</h3><div class="ctl"><span class="sub">Période</span>${[[60, "1 h"], [360, "6 h"], [1440, "24 h"]].map(([m, l]) => `<button type="button" data-m="${m}" class="${m === MIN ? "on" : ""}">${l}</button>`).join("")}<span class="sub">relevé toutes les 10 s, 24 h gardées</span></div><div class="body">${window.RtkcUI.skeleton("graphique")}${window.RtkcUI.skeleton("graphique")}</div>`;
    el.querySelectorAll(".ctl button").forEach((b) => b.onclick = () => { MIN = +b.dataset.m; el.querySelectorAll(".ctl button").forEach((x) => x.classList.toggle("on", x === b)); load(); });
    load(); TIMER = setInterval(load, 10000);
    // Onglet ouvert : relecture immédiate.
    new MutationObserver(() => { if (!el.classList.contains("tab-off")) load(); }).observe(el, { attributes: true, attributeFilter: ["class"] });
  }
  if (window.RtkcI18n) window.RtkcI18n.add("en", {
    "Flux RTCM": "RTCM streams", "Contrôle de position de l'antenne": "Antenna position check", "Fixées": "Fixed", "Écart médian à la position déclarée": "Median offset from the declared position", "Dernière solution": "Last solution", "Mouvement brusque": "Sudden movement", "à sa place": "in place", "écart durable": "lasting offset", "mouvement brusque": "sudden movement", "convergence": "converging", "en attente des flux": "waiting for streams", "Qualité": "Quality", "Chaîne": "Chain", "Récepteur": "Receiver", "Disponibilité": "Availability", "Coupures de plus de 30 s": "Outages over 30 s", "Latence médiane / 95 %": "Latency median / 95 %", "Satellites moyens": "Mean satellites", "C/N0 moyen (dB-Hz)": "Mean C/N0 (dB-Hz)",
    "Comme le contrôle qualité d'un logiciel de réseau : ce que la station a reçu de chaque récepteur, relevé toutes les 10 s, 24 h au plus. Signal : multitrajet de code par bande (m), sauts de cycle, complétude au-dessus de 10°, seuils IGS (0,30 m, 1 pour 1 000, 95 %).": "Like the quality control of network software: what the station received from each receiver, sampled every 10 s, 24 h at most.", "Période": "Period", "relevé toutes les 10 s, 24 h gardées": "sampled every 10 s, 24 h kept",
    "Messages RTCM par seconde": "RTCM messages per second", "Satellites par constellation": "Satellites per constellation",
    "C/N0 moyen par bande": "Mean C/N0 per band", "Débit reçu du récepteur": "Data rate from the receiver", "Latence": "Latency",
    "C/N0 selon l'élévation": "C/N0 versus elevation", "pas encore de données": "no data yet", "en attente des éphémérides et de la position": "waiting for ephemerides and position",
    "Entrées": "Inputs", "Sorties": "Outputs", "Messages": "Messages", "État": "State", "Trames": "Frames", "Dernière": "Last", "Débit": "Rate", "Nombre": "Count", "Âge": "Age", "Type": "Type",
    "aucune": "none", "aucun": "none", "Contrôle croisé des récepteurs": "Receiver cross-check", "Constats seulement : la station ne coupe ni ne bascule rien.": "Findings only: the station cuts nothing and switches nothing.",
    "reçoit": "receiving",  "relié": "connected", "à l'écoute": "listening", "en écriture": "writing", "connexion": "connecting", "nouvel essai": "retrying", "attend des données": "waiting for data", "muet": "silent", "erreur": "error", "mot de passe refusé": "password refused", "point de montage inconnu": "unknown mountpoint", "point de montage occupé": "mountpoint busy", "suspendu": "suspended", "débranché": "unplugged",
    "dB-Hz (au-dessus de 15°)": "dB-Hz (above 15°)", "débit": "rate", "latence": "latency", "fichier": "file", "dB-Hz · un point par signal": "dB-Hz · one dot per signal",
  }, [
    [/^latence (.+) ms$/, "latency $1 ms"], [/^depuis (.+)$/, "since $1"], [/^(.*?)(\d[\d\s ,.]*) trames émises · (\d+) réécrites · (\d+) injectées · (\d+) filtrées(?: · (\d+) de secours écartées)?$/, "$1$2 frames sent · $3 rewritten · $4 injected · $5 filtered"], [/^(.*) · secours (\d+)$/, "$1 · backup $2"], [/^station (.+)$/, "station $1"], [/^position déclarée$/, "position declared"], [/^position émise par la station$/, "position sent by the station"], [/^position du récepteur$/, "receiver position"], [/^position absente$/, "no position"],
    [/^(\d+) bascule\(s\)$/, "$1 switch(es)"], [/^complétée par (.+?)( : (.+) pris| \(rien à prendre\)) · (\d+) messages ajoutés$/, "completed by $1 · $4 messages added"], [/^(\d+) corrompue\(s\)$/, "$1 corrupted"], [/^(\d+) session\(s\)$/, "$1 session(s)"], [/^(\d+) client\(s\)$/, "$1 client(s)"],
  ]);
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
