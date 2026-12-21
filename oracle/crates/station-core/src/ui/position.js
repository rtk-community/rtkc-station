/*
 * Station de RTK Community : position déclarée de la base (11/11/2026, points 5 et 11).
 *  - RtkcPosition.detail(el, id) : vue « Position » de l'onglet État — position déclarée
 *    (coordonnées précises pour un utilisateur connecté), repère, origine, convention d'antenne,
 *    ce que le hub en dit (PPP, réseau, lignes de base) avec l'écart en mm, et le contrôle autonome
 *    expliqué en clair.
 *  - RtkcPosition.editor(el, opts) : saisie de la position — coller le rapport de calcul (IGN
 *    « Calcul GNSS en ligne », OPUS, RTKLIB .pos, ou tout texte avec X/Y/Z ou lat/lon/h), voir ce
 *    que la Station a compris, confirmer ; ou saisie à la main ; ou reprise de la position du hub.
 *    Réglages (opts.pipeline) et assistant de mise en route (opts.onPick).
 */
(function () {
  'use strict';
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const fr = () => !(window.RtkcI18n && window.RtkcI18n.lang() === "en");
  const dec = (v, n) => { const t = Number(v).toFixed(n); return fr() ? t.replace(".", ",") : t; };
  const signed = (v, n) => (v >= 0 ? "+" : "−") + dec(Math.abs(v), n);
  const deg = (v) => `${dec(v, 9)}°`;
  const CSS = `
  .pos-box dl { display: grid; grid-template-columns: minmax(10em, max-content) 1fr; gap: 4px 14px; margin: 6px 0; font-size: .92rem; }
  .pos-box dt { color: var(--muted); } .pos-box dd { margin: 0; font-variant-numeric: tabular-nums; overflow-wrap: anywhere; }
  .pos-box .warn { border-left: 3px solid var(--warn); padding: 4px 10px; margin: 6px 0; background: color-mix(in srgb, var(--warn) 8%, transparent); border-radius: 0 8px 8px 0; font-size: .9rem; }
  .pos-box .note { color: var(--muted); font-size: .88rem; margin: 6px 0; }
  .pos-box textarea { width: 100%; min-height: 8em; font: .85rem/1.35 ui-monospace, monospace; border-radius: 8px; border: 1px solid var(--muted); background: var(--bg); color: var(--ink); padding: 8px; }
  .pos-box input, .pos-box select { font: inherit; padding: 5px 8px; border-radius: 8px; border: 1px solid var(--muted); background: var(--card); color: var(--ink); }
  .pos-box .row { display: flex; flex-wrap: wrap; gap: 8px 12px; align-items: end; margin: 6px 0; }
  .pos-box .row label { display: flex; flex-direction: column; font-size: .85rem; color: var(--muted); gap: 2px; }
  .pos-box button { font: inherit; padding: 6px 12px; border-radius: 10px; border: 1px solid var(--accent, #2c6e8f); background: none; color: var(--ink); cursor: pointer; }
  .pos-box button.main { background: var(--accent, #2c6e8f); color: #fff; font-weight: 600; }
  .pos-box h4 { margin: 12px 0 4px; font-size: .98rem; }
  .pos-box .err { color: var(--crit-ink); } .pos-box .ok { color: var(--good-ink); }
  `;
  function css() { if (!document.getElementById("pos-css")) { const s = document.createElement("style"); s.id = "pos-css"; s.textContent = CSS; document.head.appendChild(s); } }
  async function get() { const r = await fetch("api/position", { cache: "no-store" }); if (!r.ok) throw new Error("lecture impossible"); return r.json(); }
  const enuTxt = (d) => `est ${signed(d[0], 1)} · nord ${signed(d[1], 1)} · haut ${signed(d[2], 1)} mm`;
  const llhTxt = (l) => `${deg(l[0])} · ${deg(l[1])} · h ${dec(l[2], 4)} m`;
  const ecefTxt = (e) => `X ${dec(e[0], 4)} · Y ${dec(e[1], 4)} · Z ${dec(e[2], 4)} m`;

  /** Vue « Position » (onglet État). */
  async function detail(el, id) {
    css();
    let v;
    try { v = await get(); } catch (e) { el.innerHTML = `<p class="note">Position indisponible.</p>`; return; }
    const p = (v.pipelines || []).find((x) => x.id === id) || (v.pipelines || [])[0];
    if (!p) { el.innerHTML = ""; return; }
    let h = `<div class="pos-box"><h4>Position déclarée${v.pipelines.length > 1 ? ` · ${esc(p.id)}` : ""}</h4>`;
    if (!p.declared) h += `<p class="note">Aucune position déclarée : la position que le récepteur émet est relayée telle quelle. Déclarez celle de votre rapport de calcul dans Réglages, « Position et antenne ».</p>`;
    else {
      h += `<dl>`;
      if (v.precise) h += `<dt>Latitude · longitude · hauteur ellipsoïdale</dt><dd>${esc(llhTxt(p.llh))}</dd><dt>Cartésiennes (ECEF)</dt><dd>${esc(ecefTxt(p.ecef))}</dd>`;
      else h += `<dt>Coordonnées</dt><dd>affichées une fois connecté <button type="button" data-login>Se connecter</button></dd>`;
      h += `<dt>Repère</dt><dd>${esc(p.frame || "non précisé (à indiquer dans Réglages)")}</dd><dt>Origine</dt><dd>${esc(p.origin || "non précisée")}</dd>
        <dt>Antenne</dt><dd>${esc(p.antenna || "non déclarée")}${p.antenna_height_m ? ` · hauteur ${dec(p.antenna_height_m, 4)} m` : ""}</dd>
        <dt>Point déclaré</dt><dd>${esc(p.convention)}</dd></dl>`;
    }
    h += `<h4>Ce qu'en dit le hub</h4>`;
    const hub = p.hub;
    if (!hub) h += `<p class="note">La Station n'est pas reliée au hub (ou le hub n'a pas encore contrôlé la position) : pas de position calculée par le hub.</p>`;
    else if (!(hub.methods || []).length) h += `<p class="note">Contrôle du hub sans résultat pour l'instant (verdict : ${esc(hub.verdict || "inconnu")}).</p>`;
    else {
      h += `<dl>${hub.methods.map((m) => `<dt>${esc(m.label)}${m.status ? ` (${esc(m.status)})` : ""}</dt><dd>écart à la position déclarée : ${esc(enuTxt(m.offset_enu_mm))}${m.sigma_u_mm !== null && m.sigma_u_mm !== undefined ? ` · incertitude verticale ${dec(m.sigma_u_mm, 1)} mm` : ""}${v.precise && m.llh ? `<br>soit ${esc(llhTxt(m.llh))}` : ""}</dd>`).join("")}</dl>`;
      if (hub.suggested_delta_enu_mm) h += `<p class="warn">Le hub suggère de corriger la position déclarée de ${esc(enuTxt(hub.suggested_delta_enu_mm))} : voir Réglages › Station › Hub.</p>`;
    }
    const a = p.autonomous;
    h += `<h4>Contrôle autonome</h4><p class="note">${a && Array.isArray(a.median_enu_m) ? `Écart ${esc(`est ${signed(a.median_enu_m[0], 2)} · nord ${signed(a.median_enu_m[1], 2)} · haut ${signed(a.median_enu_m[2], 2)} m`)}. ` : ""}La station calcule seule sa position avec les mesures de code du récepteur, sans correction : précision de l'ordre du mètre. Elle la compare à la position déclarée pour repérer une grosse erreur (saisie, repère, mauvais récepteur). Ce n'est pas une mesure précise : seul le hub (PPP, réseau) mesure au centimètre.</p></div>`;
    el.innerHTML = h;
    const b = el.querySelector("[data-login]");
    if (b) b.onclick = () => window.RtkcLogin && window.RtkcLogin.ask("login").then((ok) => { if (ok) detail(el, id); });
  }

  /** Saisie de la position (Réglages, assistant). */
  function editor(el, opts) {
    css();
    const S = { parsed: null, msg: null, hub: null };
    const pick = async (pos) => {
      if (opts.onPick) { opts.onPick(pos); S.msg = { ok: true, text: "Position retenue." }; draw(); return; }
      if (!confirm(`Déclarer cette position pour le récepteur ${opts.pipeline} ? Une copie de station.toml est gardée et la station redémarre quelques secondes.`)) return;
      const change = Object.assign({ op: "position_set", pipeline: opts.pipeline }, pos);
      try {
        const r = await fetch("api/settings/apply", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ change }) });
        const j = await r.json().catch(() => ({}));
        S.msg = r.ok ? { ok: true, text: (j.what || "Position enregistrée") + " — la station redémarre." } : { text: j.error || `refus (${r.status})` };
        if (r.ok && opts.onSaved) opts.onSaved();
      } catch (e) { S.msg = { text: "station injoignable" }; }
      draw();
    };
    const understood = (p) => `<div class="pos-box"><h4>Ce que la Station a compris</h4><dl>
      <dt>Service</dt><dd>${esc(p.service_name)}${p.software ? ` · ${esc(p.software)}` : ""}${p.computed_on ? ` · calcul du ${esc(p.computed_on)}` : ""}</dd>
      <dt>Repère · époque</dt><dd>${esc(p.frame || "non indiqué")} · ${esc(p.epoch || "non indiquée")}</dd>
      ${p.llh ? `<dt>Latitude · longitude · hauteur</dt><dd>${esc(llhTxt(p.llh))}</dd>` : ""}
      ${p.ecef ? `<dt>Cartésiennes (ECEF)</dt><dd>${esc(ecefTxt(p.ecef))}</dd>` : ""}
      ${p.sigma_neu_m ? `<dt>Exactitude (N · E · H)</dt><dd>${p.sigma_neu_m.map((s) => dec(s * 1000, 1)).join(" · ")} mm</dd>` : ""}
      ${p.solutions ? `<dt>Solutions moyennées</dt><dd>${esc(p.solutions)}</dd>` : ""}
      <dt>Antenne du calcul</dt><dd>${esc(p.antenna || "non indiquée")}${p.arp_height_m !== null && p.arp_height_m !== undefined ? ` · hauteur ARP ${dec(p.arp_height_m, 4)} m` : ""}</dd>
      <dt>Convention d'antenne</dt><dd>${esc(p.convention)}</dd>
      ${p.arp_llh && p.point === "marker" ? `<dt>ARP déclarée</dt><dd>${esc(llhTxt(p.arp_llh))}</dd>` : ""}
      </dl>${(p.warnings || []).map((w) => `<p class="warn">${esc(w)}</p>`).join("")}
      <div class="row"><label>Repère<input id="pf-frame" value="${esc(p.frame || "")}" maxlength="32"></label><label style="flex:1 1 20em">Origine<input id="pf-origin" value="${esc(p.origin)}" maxlength="160"></label></div>
      <div class="row"><button type="button" class="main" id="pf-use">Utiliser cette position</button><button type="button" id="pf-cancel">Annuler</button></div></div>`;
    function draw() {
      const p = S.parsed;
      el.innerHTML = `<div class="pos-box">
        <p class="note">Le rapport de calcul arrive par mail : pour l'IGN, « Rapport de calcul en ligne » envoyé par rgpadmin@ign.fr (service « Calcul GNSS en ligne »). Copiez tout le texte du mail et collez-le ici. Autres services reconnus : OPUS (NGS), fichier .pos de RTKLIB ; pour CSRS-PPP, AUSPOS ou un autre, la Station repère X/Y/Z ou latitude/longitude/hauteur et vous demande de confirmer le repère.</p>
        <textarea id="pf-text" placeholder="Collez ici le texte du rapport…" spellcheck="false"></textarea>
        <div class="row"><button type="button" id="pf-read">Lire le rapport</button>${S.hub ? `<button type="button" id="pf-hub">Reprendre la position calculée par le hub (${esc(S.hub.label)})</button>` : ""}</div>
        ${p ? understood(p) : ""}
        <details id="pf-man"><summary>Saisir la position à la main</summary>
          <div class="row"><label>Forme<select id="pf-form"><option value="llh">latitude, longitude, hauteur</option><option value="ecef">X, Y, Z (ECEF)</option></select></label>
            <label>Repère<select id="pf-mframe"><option>RGF93</option><option>ETRS89</option><option>WGS84</option><option>ITRF2020</option><option value="">autre (préciser dans l'origine)</option></select></label></div>
          <div class="row"><label><span id="pf-l1">Latitude (°)</span><input id="pf-a" inputmode="decimal"></label><label><span id="pf-l2">Longitude (°)</span><input id="pf-b" inputmode="decimal"></label><label><span id="pf-l3">Hauteur ellipsoïdale (m)</span><input id="pf-c" inputmode="decimal"></label></div>
          <div class="row"><label style="flex:1 1 20em">Origine (facultatif)<input id="pf-morigin" maxlength="160" placeholder="calcul IGN du 01/11/2025"></label><button type="button" class="main" id="pf-save">Utiliser cette position</button></div>
          <p class="note">Hauteur ellipsoïdale, pas l'altitude. Si la position est celle d'un repère au sol, ajoutez la hauteur d'antenne pour obtenir l'ARP ; si elle a été calculée avec une antenne inconnue (NONE) et une hauteur nulle, c'est un centre de phase moyen : déclarez-la telle quelle.</p>
        </details>
        ${S.msg ? `<p class="${S.msg.ok ? "ok" : "err"}" role="status">${esc(S.msg.text)}</p>` : ""}
      </div>`;
      const $ = (i) => el.querySelector("#" + i);
      $("pf-read").onclick = async () => {
        const text = $("pf-text").value;
        if (!text.trim()) return;
        try {
          const r = await fetch("api/position/parse", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ text }) });
          const j = await r.json().catch(() => ({}));
          if (r.ok) { S.parsed = j; S.msg = null; } else { S.parsed = null; S.msg = { text: j.error || "rapport illisible" }; }
        } catch (e) { S.msg = { text: "station injoignable" }; }
        draw();
      };
      if ($("pf-use")) $("pf-use").onclick = () => { const p = S.parsed, l = p.arp_llh || p.llh; pick({ lat: l[0], lon: l[1], h: l[2], frame: $("pf-frame").value.trim(), origin: $("pf-origin").value.trim() }); };
      if ($("pf-cancel")) $("pf-cancel").onclick = () => { S.parsed = null; draw(); };
      if ($("pf-hub")) $("pf-hub").onclick = () => { const l = S.hub.llh; pick({ lat: l[0], lon: l[1], h: l[2], origin: `position calculée par le hub (${S.hub.label}) le ${new Date().toLocaleDateString("fr")}` }); };
      $("pf-form").onchange = () => { const x = $("pf-form").value === "ecef"; $("pf-l1").textContent = x ? "X (m)" : "Latitude (°)"; $("pf-l2").textContent = x ? "Y (m)" : "Longitude (°)"; $("pf-l3").textContent = x ? "Z (m)" : "Hauteur ellipsoïdale (m)"; };
      $("pf-save").onclick = () => {
        const n = ["pf-a", "pf-b", "pf-c"].map((i) => parseFloat($(i).value.replace(",", ".")));
        if (!n.every(Number.isFinite)) { S.msg = { text: "Trois nombres sont nécessaires." }; draw(); return; }
        const base = { frame: $("pf-mframe").value, origin: $("pf-morigin").value.trim() };
        pick($("pf-form").value === "ecef" ? Object.assign(base, { ecef: n }) : Object.assign(base, { lat: n[0], lon: n[1], h: n[2] }));
      };
    }
    draw();
    // Position du hub (PPP de préférence) : seulement pour un utilisateur connecté, Station reliée.
    if (opts.pipeline) get().then((v) => {
      const p = (v.pipelines || []).find((x) => x.id === opts.pipeline);
      const m = p && p.hub && (p.hub.methods || []).find((x) => x.method === "ppp" && x.llh) || (p && p.hub && (p.hub.methods || []).find((x) => x.llh));
      if (m) { S.hub = m; draw(); }
    }).catch(() => { /* pas de hub */ });
  }
  window.RtkcPosition = { detail, editor };
})();
