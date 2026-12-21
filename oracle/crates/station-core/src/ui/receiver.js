/*
 * Station de RTK Community : « Maintenance du récepteur » (lot S2) — depuis la station en service.
 * Ouverture par un utilisateur connecté : la lecture du récepteur est suspendue, son port
 * libéré ; un jeton (en mémoire de la page seulement) autorise ensuite, sur ce seul port :
 * écoute, « Configurer mon récepteur » (aperçu, case de confirmation, envoi, retour arrière),
 * mise à jour du firmware, moyenne de position. « Terminer » relance la lecture ; sans
 * prolongation, la station la relance d'elle-même au bout de 20 min.
 */
(function () {
  'use strict';
  const root = () => document.getElementById("rcvmaint");
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const M = { token: null, open: null, pipes: [], rx: null, survey: null, timer: null, stTimer: null, msg: {} };

  const CSS = `
  #rcvmaint [hidden] { display: none !important; }
  #rcvmaint .row { display: flex; gap: 10px; flex-wrap: wrap; align-items: end; margin: 6px 0; }
  #rcvmaint label { display: flex; flex-direction: column; font-size: .85rem; color: var(--muted); gap: 2px; }
  #rcvmaint label.row1 { flex-direction: row; align-items: center; gap: 6px; color: var(--ink); }
  #rcvmaint input, #rcvmaint select { font: inherit; padding: 5px 8px; border-radius: 8px; border: 1px solid var(--muted); background: var(--card, var(--panel)); color: var(--ink); }
  #rcvmaint button { font: inherit; padding: 5px 12px; border-radius: 6px; border: 1px solid color-mix(in srgb, var(--accent) 45%, transparent); background: color-mix(in srgb, var(--accent) 14%, var(--surface)); color: var(--link); font-weight: 600; cursor: pointer; }
  #rcvmaint button.main { font-weight: 600; }
  #rcvmaint button.danger { border-color: var(--crit-ink); }
  #rcvmaint button:disabled { opacity: .5; cursor: default; }
  #rcvmaint .panel { border: 1px solid var(--line); border-radius: 10px; padding: 10px 12px; margin: 10px 0; }
  #rcvmaint .panel h4 { margin: 0 0 6px; font-size: .95rem; }
  #rcvmaint .note { margin: 6px 0; padding: 6px 10px; border-radius: 8px; border-left: 3px solid var(--accent); background: color-mix(in srgb, var(--accent) 7%, transparent); font-size: .9rem; }
  #rcvmaint .note.ok { border-left-color: var(--good-ink); background: color-mix(in srgb, var(--ok) 8%, transparent); }
  #rcvmaint .note.warn { border-left-color: var(--warn-ink); background: color-mix(in srgb, var(--warn) 9%, transparent); }
  #rcvmaint .note.err { border-left-color: var(--crit-ink); background: color-mix(in srgb, var(--err) 8%, transparent); }
  #rcvmaint .note:empty { display: none; }
  #rcvmaint table { width: 100%; border-collapse: collapse; font-size: .85rem; margin-top: 6px; }
  #rcvmaint td, #rcvmaint th { text-align: left; padding: 3px 6px; border-bottom: 1px solid var(--line); }
  #rcvmaint tr.ch td { font-weight: 600; }
  #rcvmaint .cmds { font-family: ui-monospace, monospace; font-size: .78rem; white-space: pre-wrap; max-height: 160px; overflow: auto; background: color-mix(in srgb, var(--ink) 5%, transparent); padding: 6px 8px; border-radius: 8px; margin-top: 4px; }
  #rcvmaint .head { display: flex; gap: 10px; align-items: center; flex-wrap: wrap; }
  #rcvmaint .muted { color: var(--muted); }
  #rcvmaint ul.steps { margin: 6px 0 0; padding-left: 18px; font-size: .82rem; }
  #rcvmaint dl { display: grid; grid-template-columns: auto 1fr; gap: 2px 12px; margin: 6px 0; font-size: .9rem; }
  #rcvmaint dt { color: var(--muted); } #rcvmaint dd { margin: 0; font-variant-numeric: tabular-nums; }
  `;

  async function api(path, opt = {}) {
    const h = { "content-type": "application/json" };
    if (M.token) h["x-setup-code"] = M.token;
    const r = await fetch(path, { method: opt.method || "GET", headers: { ...h, ...(opt.headers || {}) }, body: opt.raw !== undefined ? opt.raw : opt.body ? JSON.stringify(opt.body) : undefined });
    const b = await r.json().catch(() => ({}));
    if (!r.ok) { const e = new Error(b.error || `refus (${r.status})`); e.status = r.status; e.code = b.code; throw e; }
    return b;
  }
  function note(id, cls, html) { const n = root().querySelector(`#${id}`); if (n) { n.className = "note " + (cls || ""); n.innerHTML = html; } }
  const fmtv = (v) => v === null || v === undefined ? "—" : String(v);

  function renderClosed() {
    const opts = M.pipes.map((p) => `<option value="${esc(p.id)}">${esc(p.id)} — ${esc(p.inputs.filter((i) => i.kind === "serial" || i.kind === "tcp").map((i) => i.label).join(", ") || "pas de récepteur raccordé")}</option>`).join("");
    root().innerHTML = `<h3>Maintenance du récepteur</h3>
      <p class="muted" style="margin:0 0 6px">Configurer le récepteur, mettre à jour son firmware ou mesurer sa position, sans arrêter la station : la lecture du récepteur choisi est suspendue le temps de la maintenance (ses casters n'ont plus de données), les autres récepteurs continuent.</p>
      <div class="row"><label>Récepteur<select id="mpipe">${opts}</select></label><button class="main" id="mopen">Ouvrir la maintenance</button></div>
      <div id="mnote" class="note"></div>`;
    root().querySelector("#mopen").onclick = async () => {
      try {
        note("mnote", "", "Suspension de la lecture…");
        const r = await api("api/maintenance/open", { method: "POST", body: { pipeline: root().querySelector("#mpipe").value } });
        M.token = r.token; M.open = r; M.rx = { input: r.input };
        renderOpen(); poll();
      } catch (e) { note("mnote", "err", esc(e.message)); }
    };
  }

  function renderOpen() {
    const o = M.open, input = o.input || {};
    const serial = input.kind === "serial";
    root().innerHTML = `<h3>Maintenance du récepteur</h3>
      <div class="head"><b>Récepteur ${esc(o.pipeline)}</b><span class="muted">${esc(o.label)}</span><span class="muted" id="mleft"></span>
        <span style="margin-left:auto;display:flex;gap:6px"><button id="mext">Prolonger</button><button class="main" id="mclose">Terminer la maintenance</button></span></div>
      <div id="mnote" class="note warn">Lecture suspendue : ce récepteur n'envoie rien aux casters pendant la maintenance.</div>

      <div class="panel"><h4>1 · Écouter le récepteur</h4>
        <div class="row"><button id="mdetect">Écouter (15 s au plus)</button></div><div id="ndet" class="note"></div></div>

      <div class="panel"><h4>2 · Configurer mon récepteur</h4>
        <div class="row">
          <label>Modèle et sortie<select id="rxmodel"><option value="ublox_brut">u-blox F9P / X20P — données brutes (conseillé)</option><option value="ublox_x20p">u-blox F9P / X20P — RTCM 3 natif</option><option value="unicore_um980">Unicore UM980 / UM982 — RTCM 3 natif</option><option value="septentrio_mosaic">Septentrio mosaic-X5 / G5 — RTCM 3 natif</option></select></label>
          <label>Port du récepteur<select id="rxport"><option value="usb">USB</option><option value="uart1">UART1 / COM1</option><option value="uart2">UART2 / COM2</option><option value="usb2">USB2 (mosaic)</option></select></label>
          <label class="row1"><input type="checkbox" id="rxpersist"> Graver (sinon perdu à la coupure)</label>
          ${serial ? `<label class="row1"><input type="checkbox" id="rxbaud"> Passer le port à 115 200 bauds</label>` : ""}
        </div>
        <div class="row" id="rxloginrow" hidden><label>Utilisateur du récepteur<input id="rxuser" autocomplete="off"></label><label>Mot de passe<input id="rxpw" type="password" autocomplete="new-password"></label><label class="row1"><input type="checkbox" id="rxsave"> le garder pour la station</label></div>
        <div class="row"><button id="rxpreview">Aperçu (rien n'est envoyé)</button></div>
        <div id="rxout"></div>
        <div class="row" id="rxconfirm" hidden><label class="row1"><input type="checkbox" id="rxok"> J'ai relu : envoyer ces commandes au récepteur</label><button class="main" id="rxapply" disabled>Envoyer</button></div>
        <div id="nrx" class="note"></div>
        <div class="row" id="rxafter" hidden><button id="rxrestore" hidden>Revenir aux réglages d'avant</button><button id="rxsavebaud" hidden>Enregistrer la nouvelle vitesse dans station.toml</button></div>
      </div>

      <div class="panel"><h4>3 · Mettre à jour le firmware</h4>
        <p class="muted" style="margin:0 0 6px">Septentrio (.suf) ou Unicore (.pkg). Le fichier est vérifié (produit, taille, empreinte) avant tout envoi ; la version est relue après. Plusieurs minutes : ne coupez pas l'alimentation.</p>
        <div class="row"><label>Fichier<input type="file" id="fwfile" accept=".suf,.pkg"></label><label>Version attendue (facultatif)<input id="fwver" placeholder="4.15.1 ou R4.10Build20739"></label><label class="row1"><input type="checkbox" id="fwok"> Je confirme la mise à jour</label><button class="main" id="fwgo" disabled>Mettre à jour</button></div>
        <div id="nfw" class="note"></div></div>

      <div class="panel"><h4>4 · Mesurer la position</h4>
        <p class="muted" style="margin:0 0 6px">Moyenne de la position que le récepteur annonce (1005, NAV-PVT, SBF ou GGA) : quelques mètres de justesse, utile pour démarrer. Le contrôle du hub la précise ensuite.</p>
        <div class="row"><label>Durée<select id="sdur"><option value="300">5 minutes</option><option value="1800" selected>30 minutes</option><option value="7200">2 heures</option><option value="86400">24 heures</option></select></label><button id="sgo">Démarrer la mesure</button><button id="sstop" hidden>Arrêter</button></div>
        <div id="sres"></div>
        <div class="row" id="ssave" hidden><label>Hauteur d'antenne (m, facultatif)<input id="sant" type="number" step="0.001" min="0" max="20"></label><button class="main" id="ssavebtn">Enregistrer comme position du récepteur</button></div>
        <div id="nsv" class="note"></div></div>`;
    const $ = (id) => root().querySelector("#" + id);
    $("mclose").onclick = async () => { try { await api("api/maintenance/close", { method: "POST", body: { token: M.token } }); stop(); note("mnote", "ok", "Maintenance terminée : lecture reprise."); setTimeout(load, 1500); } catch (e) { note("mnote", "err", esc(e.message)); } };
    $("mext").onclick = async () => { try { await api("api/maintenance/extend", { method: "POST", body: { token: M.token } }); poll(); } catch (e) { note("mnote", "err", esc(e.message)); } };
    $("mdetect").onclick = async () => {
      $("mdetect").disabled = true; note("ndet", "", "Écoute du récepteur…");
      try {
        const r = await api("api/setup/detect", { method: "POST", body: M.rx.input });
        if (!r.found) note("ndet", "warn", esc(r.advice || "Rien de reconnu."));
        else note("ndet", "ok", `<b>${esc(r.protocol)}</b>${r.baud ? ` à ${esc(r.baud)} bauds` : ""} · ${esc((r.rtcm_types || []).join(" "))}<br>${esc(r.advice || "")}${r.position ? `<br><span class="muted">Position annoncée (${esc(r.position_from)}) disponible pour la mesure.</span>` : ""}`);
      } catch (e) { note("ndet", "err", esc(e.message)); }
      $("mdetect").disabled = false;
    };
    const rxReset = () => { $("rxout").innerHTML = ""; $("rxconfirm").hidden = true; $("rxok").checked = false; $("rxapply").disabled = true; };
    $("rxmodel").onchange = () => { $("rxloginrow").hidden = $("rxmodel").value !== "septentrio_mosaic"; rxReset(); };
    $("rxport").onchange = rxReset; $("rxpersist").onchange = rxReset; if ($("rxbaud")) $("rxbaud").onchange = rxReset;
    $("rxok").onchange = () => { $("rxapply").disabled = !$("rxok").checked; };
    const rxReq = (confirm) => {
      const b = { input: M.rx.input, model: $("rxmodel").value, port: $("rxport").value, rate_hz: 1, persist: $("rxpersist").checked, confirm };
      if ($("rxbaud") && $("rxbaud").checked) b.uart_baud = 115200;
      const u = $("rxuser").value.trim();
      if (b.model === "septentrio_mosaic" && u) b.login = { user: u, password: $("rxpw").value, save: $("rxsave").checked };
      return b;
    };
    $("rxpreview").onclick = async () => {
      $("rxpreview").disabled = true; rxReset(); note("nrx", "", "Préparation de l'aperçu…");
      try {
        const r = await api("api/setup/receiver/preview", { method: "POST", body: rxReq(false) });
        let h = (r.notes || []).map((n) => `<p style="margin:6px 0">${esc(n)}</p>`).join("") + (r.warnings || []).map((w) => `<div class="note warn">${esc(w)}</div>`).join("");
        if (r.diff) {
          h += `<p style="margin:8px 0 0"><b>Réglages du récepteur</b> <span>(relus, rien n'est modifié) : ${r.diff.changed} valeur(s) à changer.</span></p><table><tr><th>Clé</th><th>Actuelle</th><th>Voulue</th></tr>` + r.diff.lines.map((l) => `<tr class="${l.changes ? "ch" : ""}"><td>${esc(l.name)}</td><td>${esc(fmtv(l.current))}</td><td>${esc(fmtv(l.wanted))}</td></tr>`).join("") + "</table>";
          if (r.diff.unknown.length) h += `<div class="note warn">Clés inconnues de ce récepteur : ${esc(r.diff.unknown.join(", "))}. L'envoi serait refusé : vérifiez le modèle choisi.</div>`;
        }
        if (r.diff_error) h += `<div class="note err">Lecture des réglages impossible : ${esc(r.diff_error)}</div>`;
        h += `<p style="margin:8px 0 0"><b>${r.commands.length} commande(s)</b>, envoyées dans cet ordre :</p><div class="cmds" data-no-i18n>${r.commands.map(esc).join("\n")}</div>`;
        $("rxout").innerHTML = h;
        const already = r.diff && r.diff.changed === 0 && !r.diff.unknown.length && !r.persist;
        if (already) note("nrx", "ok", "Le récepteur porte déjà ces réglages : rien à envoyer.");
        else if (r.diff_error) note("nrx", "err", "Sans lecture des réglages, l'envoi est refusé (vitesse du port, ou récepteur d'un autre modèle).");
        else { note("nrx", "", ""); $("rxconfirm").hidden = false; }
      } catch (e) { note("nrx", "err", esc(e.message)); }
      $("rxpreview").disabled = false;
    };
    $("rxapply").onclick = async () => {
      if (!$("rxok").checked) return;
      $("rxapply").disabled = true; $("rxpreview").disabled = true;
      note("nrx", "", "Envoi au récepteur, commande par commande, puis lecture de sa sortie (environ 15 s)…");
      try {
        const r = await api("api/setup/receiver/apply", { method: "POST", body: rxReq(true) });
        $("rxconfirm").hidden = true; $("rxok").checked = false;
        if (r.already) note("nrx", "ok", "Le récepteur porte déjà ces réglages : rien n'a été envoyé.");
        else {
          const li = (r.steps || []).map((s) => { const k = s.reply.kind; return `<li>${k === "ack" ? "✓" : "✗"} <span data-no-i18n>${esc(s.command.length > 90 ? s.command.slice(0, 90) + "…" : s.command)}</span> ${k === "refused" ? "— refusée : " + esc(s.reply.detail) : k === "timeout" ? "— pas d'accusé" : ""}</li>`; }).join("");
          const v = r.verification;
          let cls, msg;
          if (!r.completed) { cls = "err"; msg = `<b>Envoi arrêté</b> ${r.not_sent} commande(s) non envoyée(s).` + (r.unauthorized ? " Le récepteur exige un utilisateur : donnez-le ci-dessus puis recommencez." : "") + (r.persist ? "" : " Rien n'a été gravé : couper l'alimentation du récepteur rétablit sa configuration."); }
          else if (v && v.ok) { cls = "ok"; msg = `<b>Récepteur configuré et vérifié</b> ` + (v.ubx_rawx ? `${v.ubx_rawx} mesures brutes RXM-RAWX et ${v.ubx_sfrbx} trames de navigation lues en ${Math.round(v.seconds)} s.` : `${v.frames} trames RTCM 3 lues en ${Math.round(v.seconds)} s (${esc(Object.keys(v.types || {}).join(" "))}).`) + (r.persist ? " Configuration gravée." : " Rien n'est gravé : une fois concluant, recommencez en cochant « Graver »."); }
          else { cls = "warn"; msg = `<b>Commandes accusées, sortie incomplète</b> ` + (v && v.missing && v.missing.length ? "messages absents " + esc(v.missing.join(" ")) + "." : "aucune mesure lue."); }
          if (r.new_baud) { msg += ` Port du récepteur passé à ${r.new_baud} bauds : enregistrez cette vitesse dans station.toml avant de terminer.`; M.rx.input.baud = r.new_baud; M.rx.newBaud = r.new_baud; }
          note("nrx", cls, msg + `<ul class="steps">${li}</ul>`);
          M.rx.backup = r.backup || null; M.rx.persisted = r.persist;
        }
        $("rxafter").hidden = false; $("rxrestore").hidden = !M.rx.backup; $("rxsavebaud").hidden = !M.rx.newBaud;
      } catch (e) { note("nrx", "err", esc(e.message)); }
      $("rxpreview").disabled = false;
    };
    $("rxrestore").onclick = async () => {
      if (!M.rx.backup || !confirm("Renvoyer au récepteur les valeurs relues avant l'envoi ?")) return;
      try {
        const r = await api("api/setup/receiver/restore", { method: "POST", body: { input: M.rx.input, backup: M.rx.backup, persist: !!M.rx.persisted, confirm: true } });
        note("nrx", r.already || r.conform ? "ok" : "err", r.already ? "Le récepteur porte déjà les réglages d'avant." : r.conform ? "Réglages d'avant rétablis et relus conformes." : "Retour arrière incomplet : relisez les réglages (aperçu).");
      } catch (e) { note("nrx", "err", esc(e.message)); }
    };
    $("rxsavebaud").onclick = async () => {
      try {
        const r = await api("api/settings/apply", { method: "POST", body: { change: { op: "input_baud", pipeline: M.open.pipeline, index: M.open.input_index, baud: M.rx.newBaud } } });
        note("nrx", "ok", esc(r.what) + " — la station redémarre (la maintenance se termine).");
        stop(); setTimeout(load, 6000);
      } catch (e) { note("nrx", "err", esc(e.message)); }
    };
    $("fwok").onchange = () => { $("fwgo").disabled = !$("fwok").checked || !$("fwfile").files.length; };
    $("fwfile").onchange = $("fwok").onchange;
    $("fwgo").onclick = async () => {
      const f = $("fwfile").files[0]; if (!f || !$("fwok").checked) return;
      $("fwgo").disabled = true; note("nfw", "", `Envoi de ${esc(f.name)} (${Math.round(f.size / 1024)} ko) à la station…`);
      try {
        const q = new URLSearchParams({ name: f.name, version: $("fwver").value.trim(), confirm: "true" });
        const r = await api("api/maintenance/firmware?" + q, { method: "POST", raw: await f.arrayBuffer(), headers: { "content-type": "application/octet-stream" } });
        note("nfw", "", `Mise à jour ${esc(r.brand)}${r.product ? " " + esc(r.product) : ""} en cours sur le récepteur : ne coupez pas l'alimentation…`);
      } catch (e) { note("nfw", "err", esc(e.message)); $("fwgo").disabled = false; }
    };
    $("sgo").onclick = async () => {
      try { await api("api/setup/survey", { method: "POST", body: { input: M.rx.input, seconds: Number($("sdur").value) } }); $("sgo").disabled = true; $("sstop").hidden = false; clearInterval(M.timer); M.timer = setInterval(pollSurvey, 2000); pollSurvey(); }
      catch (e) { note("nsv", "err", esc(e.message)); }
    };
    $("sstop").onclick = async () => { try { await api("api/setup/survey", { method: "DELETE" }); } catch (e) { /* ignoré */ } };
    $("ssavebtn").onclick = async () => {
      const s = M.survey; if (!s || !s.mean) return;
      const ant = $("sant").value.trim();
      try {
        const r = await api("api/settings/apply", { method: "POST", body: { change: { op: "position_set", pipeline: M.open.pipeline, lat: s.mean.lat, lon: s.mean.lon, h: s.mean.h, antenna_height_m: ant === "" ? null : Number(ant) } } });
        note("nsv", "ok", esc(r.what) + " — la station redémarre (la maintenance se termine).");
        stop(); setTimeout(load, 6000);
      } catch (e) { note("nsv", "err", esc(e.message)); }
    };
  }

  async function pollSurvey() {
    try {
      const s = await api("api/setup/survey"); M.survey = s;
      const $ = (id) => root().querySelector("#" + id); if (!$("sres")) return;
      const sd = s.std_enu_m ? Math.hypot(...s.std_enu_m) : null;
      const from = { "1005": "messages 1005", sbf: "positions SBF", ubx: "positions NAV-PVT", gga: "phrases GGA" }[s.from] || "positions";
      $("sres").innerHTML = s.mean ? `<dl><dt>Échantillons</dt><dd>${s.samples} (${from})</dd><dt>Dispersion</dt><dd>${sd.toFixed(2)} m</dd><dt>Temps écoulé</dt><dd>${Math.round(s.elapsed_s / 60)} min sur ${Math.round(s.seconds / 60)}</dd><dt>Latitude, longitude</dt><dd>${s.mean.lat.toFixed(8)}°, ${s.mean.lon.toFixed(8)}°</dd><dt>Hauteur ellipsoïdale</dt><dd>${s.mean.h.toFixed(3)} m</dd></dl>` : `<p class="muted">${s.error ? esc(s.error) : "En attente des premières positions…"}</p>`;
      $("ssave").hidden = !s.mean;
      if (!s.running) { clearInterval(M.timer); $("sgo").disabled = false; $("sstop").hidden = true; }
    } catch (e) { clearInterval(M.timer); }
  }

  function stop() { M.token = null; M.open = null; clearInterval(M.timer); clearInterval(M.stTimer); M.stTimer = null; }

  async function poll() {
    clearInterval(M.stTimer);
    const tick = async () => {
      try {
        const s = await api("api/maintenance");
        if (!s.open) { stop(); renderClosed(); note("mnote", "warn", "La maintenance s'est terminée (délai écoulé ou redémarrage) : lecture reprise."); return; }
        const left = root().querySelector("#mleft"); if (left) left.textContent = `fermeture automatique dans ${Math.floor(s.remaining_s / 60)} min ${String(s.remaining_s % 60).padStart(2, "0")} s`;
        const f = s.flash;
        if (f) {
          const r = f.result || {};
          if (f.state === "running") note("nfw", "", `Mise à jour en cours (${esc(f.file)}, ${Math.round(f.size / 1024)} ko, SHA-256 ${esc(String(f.sha256).slice(0, 12))}…) : ne coupez pas l'alimentation…`);
          else note("nfw", f.state === "installed" ? "ok" : f.state === "refused" ? "warn" : "err", `<b>${f.state === "installed" ? "Firmware installé" : f.state === "refused" ? "Rien n'a été envoyé" : "Mise à jour incomplète"}</b> ${esc(r.reason || "")}${r.before_version || r.after_version ? `<br>Version avant : ${esc(r.before_version || "—")} · après : ${esc(r.after_version || "—")}` : ""}`);
        }
      } catch (e) { /* station en redémarrage */ }
    };
    tick(); M.stTimer = setInterval(tick, 3000);
  }

  async function load() {
    try {
      const cfg = await fetch("api/settings", { cache: "no-store" }).then((r) => r.json()); M.pipes = cfg.pipelines || [];
    } catch (e) { /* injoignable */ }
    // Une maintenance ouverte par une autre page (ou avant un rechargement) : son jeton n'est pas
    // connu ici ; elle se termine d'elle-même, ou depuis la page qui l'a ouverte.
    try { const s = await fetch("api/maintenance", { cache: "no-store" }).then((r) => r.json()); if (s.open && !M.token) { renderClosed(); note("mnote", "warn", `Le récepteur ${esc(s.pipeline)} est en maintenance depuis une autre page ; elle se termine d'elle-même dans ${Math.ceil(s.remaining_s / 60)} min.`); return; } } catch (e) { /* idem */ }
    if (!M.token) renderClosed();
  }
  function init() {
    if (!root()) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    load();
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
