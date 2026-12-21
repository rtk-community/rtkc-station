/*
 * Station de RTK Community : page « Réglages » (lot S1), commune aux éditions Station et Master.
 * Se dessine dans l'élément #settings. Lit GET api/settings (aucun secret), écrit par
 * POST api/settings/apply, connecté (mot de passe de la station donné une fois) ; un changement à la fois, la
 * station redémarre ensuite et la page revient d'elle-même.
 */
(function () {
  'use strict';
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const root = () => document.getElementById("settings");
  let DATA = null, OPEN = null, MSG = null, RESTARTING = false, CAP = null, ST = null, POS = null;
  // Nom court d'un port série (chemin complet au survol).
  const shortPort = (label) => { const m = String(label || "").match(/\/dev\/(?:serial\/by-id\/)?(\S+)/); return m ? m[1].replace(/^usb-/, "").replace(/-if\d+(-port\d+)?$/, "").replace(/_/g, " ") : String(label || ""); };
  // Mode base SSR : pas sur une machine sous 2 Go (api/status → capacity, point 13).
  const ssrBlocked = () => `Machine trop juste pour le mode base SSR : ${CAP && CAP.machine && CAP.machine.mem_total_mb ? CAP.machine.mem_total_mb + " Mo" : "mémoire insuffisante"}, il faut 2 Go au moins (Orange Pi Zero 3 ou Raspberry Pi 4 conseillé).`;

  const CSS = `
  #settings .chain { border: 1px solid var(--border); border-radius: var(--radius); padding: 12px 14px; margin: 10px 0; background: var(--surface); }
  #settings .chain h4 { margin: 0 0 8px; font-size: 15px; font-weight: 650; display: flex; gap: 10px; align-items: center; flex-wrap: wrap; }
  #settings .chain h4 small { color: var(--muted); font-weight: 400; }
  #settings table { width: 100%; border-collapse: collapse; font-size: .92rem; }
  #settings td, #settings th { text-align: left; padding: 4px 6px; border-bottom: 1px solid var(--line); vertical-align: top; }
  #settings th { color: var(--ink-2); font-weight: 600; font-size: 13px; }
  #settings .acts { white-space: nowrap; text-align: right; }
  #settings a.btn { text-decoration: none; display: inline-block; }
  #settings button, #settings a.btn { font: inherit; padding: 4px 10px; border-radius: 6px; border: 1px solid color-mix(in srgb, var(--accent) 45%, transparent); background: color-mix(in srgb, var(--accent) 14%, var(--surface)); color: var(--link); font-weight: 600; cursor: pointer; }
  #settings button.danger { color: var(--crit-ink); border-color: color-mix(in srgb, var(--crit) 55%, transparent); background: color-mix(in srgb, var(--crit) 12%, var(--surface)); }
  #settings button.main { background: var(--tab-on); border-color: var(--tab-on); color: #fff; }
  #settings button:hover:not(:disabled) { filter: brightness(1.06); }
  #settings button:disabled { opacity: .5; cursor: default; }
  #settings form.edit { display: grid; grid-template-columns: repeat(auto-fill, minmax(190px, 1fr)); gap: 8px 12px; margin: 8px 0 4px; padding: 10px; border: 1px dashed var(--line); border-radius: 10px; }
  #settings form.edit label { display: flex; flex-direction: column; font-size: .85rem; color: var(--muted); gap: 2px; }
  #settings form.edit label.row { flex-direction: row; align-items: center; gap: 6px; }
  #settings form.edit input, #settings form.edit select { font: inherit; padding: 5px 8px; border-radius: 8px; border: 1px solid var(--muted); background: var(--card, var(--panel)); color: var(--ink); min-width: 0; }
  #settings form.edit input.code { text-transform: uppercase; }
  #settings form.edit .foot { grid-column: 1 / -1; display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }
  #settings form.edit .foot small { color: var(--muted); }
  #settings .msg { margin: 8px 0; padding: 8px 10px; border-radius: 8px; border-left: 3px solid var(--accent); background: color-mix(in srgb, var(--accent) 8%, transparent); }
  #settings .msg.err { border-left-color: var(--crit-ink); background: color-mix(in srgb, var(--err) 8%, transparent); }
  #settings .msg.ok { border-left-color: var(--good-ink); background: color-mix(in srgb, var(--ok) 8%, transparent); }
  #settings .journal { color: var(--muted); font-size: .85rem; }
  #settings .journal li { margin: 2px 0; }
  #settings table.outs td:nth-child(2) { overflow-wrap: anywhere; }
  #settings .lv.ok { color: var(--good-ink); } #settings .lv.warn { color: var(--warn-ink); } #settings .lv.err { color: var(--crit-ink); }
  #settings details.more { position: relative; display: inline-block; }
  #settings details.more > summary { list-style: none; cursor: pointer; font-size: 1.2rem; line-height: 1; padding: 2px 10px; border: 1px solid var(--line); border-radius: 8px; }
  #settings details.more > summary::-webkit-details-marker { display: none; }
  #settings details.more .menu { position: absolute; right: 0; z-index: 10; display: flex; flex-direction: column; gap: 4px; padding: 6px; background: var(--card); border: 1px solid var(--line); border-radius: 10px; box-shadow: 0 4px 14px rgba(0,0,0,.15); min-width: 10em; }
  /* Système › Récepteurs : actions rares dans un menu neutre ; le rouge seulement à la confirmation. */
  #rcvlist table { width: 100%; border-collapse: collapse; font-size: 14px; } #rcvlist td, #rcvlist th { text-align: left; padding: 6px; border-bottom: 1px solid var(--line); vertical-align: top; }
  #rcvlist th { color: var(--ink-2); font-weight: 600; font-size: 13px; } #rcvlist .acts { text-align: right; white-space: nowrap; }
  #settings .intro, #rcvlist .intro, #savelist .intro { margin: 2px 0 10px; color: var(--ink-2); }
  #savelist table { width: 100%; border-collapse: collapse; font-size: 14px; } #savelist td { padding: 6px; border-bottom: 1px solid var(--line); vertical-align: top; } #savelist .acts { text-align: right; }
  #savelist .sub, #rcvlist .sub { color: var(--muted); font-size: 13px; }
  #savelist details.more2 > summary { cursor: pointer; color: var(--ink-2); font-size: 13px; list-style: none; padding: 3px 8px; border: 1px solid var(--border); border-radius: 6px; display: inline-block; }
  #savelist .menu2 { display: flex; flex-direction: column; gap: 4px; margin-top: 4px; align-items: flex-end; }
  #savelist button { font: inherit; font-size: 13px; padding: 4px 10px; border-radius: 6px; border: 1px solid var(--border); background: var(--surface-2); color: var(--ink); cursor: pointer; }
  #savelist button.danger { color: #fff; background: var(--crit); border-color: var(--crit); }
  #savelist .danger-confirm { border-left: 3px solid var(--crit); padding: 6px 10px; background: color-mix(in srgb, var(--crit) 6%, transparent); border-radius: 0 8px 8px 0; }
  #savelist form.edit .foot { display: flex; gap: 8px; flex-wrap: wrap; align-items: center; }
  #savelist pre.diff { font-size: 12.5px; max-height: 260px; overflow: auto; background: var(--surface-2); padding: 6px 8px; border-radius: 6px; } #savelist pre.diff .add { color: var(--good-ink); } #savelist pre.diff .del { color: var(--crit-ink); }
  #savelist .msg { margin: 8px 0; padding: 8px 10px; border-radius: 8px; border-left: 3px solid var(--ok); background: color-mix(in srgb, var(--ok) 8%, transparent); }
  #savelist details > summary, #rcvlist details > summary { cursor: pointer; }
  #rcvlist .actions { display: flex; gap: 8px; flex-wrap: wrap; align-items: center; margin: 10px 0; }
  #rcvlist details.more2 > summary { cursor: pointer; color: var(--ink-2); font-size: 13px; list-style: none; padding: 3px 8px; border: 1px solid var(--border); border-radius: 6px; display: inline-block; }
  #rcvlist .menu2 { display: flex; flex-direction: column; gap: 4px; margin-top: 4px; align-items: flex-end; }
  #rcvlist button { font: inherit; font-size: 13px; padding: 4px 10px; border-radius: 6px; border: 1px solid var(--border); background: var(--surface-2); color: var(--ink); cursor: pointer; }
  #rcvlist button.danger { color: #fff; background: var(--crit); border-color: var(--crit); }
  #rcvlist .danger-confirm { border-left: 3px solid var(--crit); padding: 6px 10px; background: color-mix(in srgb, var(--crit) 6%, transparent); border-radius: 0 8px 8px 0; }
  #rcvlist form.edit { display: grid; gap: 8px; } #rcvlist form.edit .foot { display: flex; gap: 8px; flex-wrap: wrap; align-items: center; }
  #rcvlist .msg { margin: 8px 0; padding: 8px 10px; border-radius: 8px; border-left: 3px solid var(--ok); background: color-mix(in srgb, var(--ok) 8%, transparent); }
  #settings .muted { color: var(--muted); }
  #settings details.chain > summary { cursor: pointer; }
  #settings .pairbtn { display: flex; gap: 12px; align-items: center; flex-wrap: wrap; padding: 12px 14px; border-radius: 12px; border: 2px solid var(--accent); margin: 6px 0 10px; }
  #settings .pairbtn > div { flex: 1 1 18em; } #settings .pairbtn b, #settings .pairbtn small { display: block; } #settings .pairbtn small { color: var(--muted); }
  #settings .pairbtn .ico { font-size: 1.5rem; } #settings .pairbtn .code { display: inline-block; margin: 6px 0; padding: 4px 12px; border-radius: 8px; background: var(--bg); font: 600 1.4rem ui-monospace, monospace; letter-spacing: .15rem; user-select: all; }
  #settings .pairbtn.halo { animation: pair-breathe 2.4s ease-in-out infinite; }
  #settings .pairbtn.ok { border-color: var(--good-ink); background: color-mix(in srgb, var(--ok) 10%, var(--card)); } #settings .pairbtn.ok .ico { color: var(--good-ink); }
  #settings .pairbtn.err { border-color: var(--crit-ink); background: color-mix(in srgb, var(--err) 8%, var(--card)); } #settings .pairbtn.err .ico { color: var(--crit-ink); }
  @keyframes pair-breathe { 0%, 100% { box-shadow: 0 0 0 3px color-mix(in srgb, var(--accent) 18%, transparent); } 50% { box-shadow: 0 0 0 12px color-mix(in srgb, var(--accent) 6%, transparent); } }
  @media (prefers-reduced-motion: reduce) { #settings .pairbtn.halo { animation: none; } }
  #settings .pairbtn .tech { margin-top: 4px; font-size: .8rem; color: var(--muted); } #settings .pairbtn .tech code { display: block; white-space: pre-wrap; word-break: break-word; }
  #settings form.pair .help { color: var(--muted); font-size: .85rem; margin-top: -4px; }
  #settings form.pair .fielderr { color: var(--crit-ink); font-size: .9rem; display: flex; gap: 8px; align-items: center; flex-wrap: wrap; } #settings form.pair .fielderr[hidden] { display: none; }
  #settings form.pair input[aria-invalid="true"] { border-color: var(--crit-ink); }
  #settings form.pair .sugg { display: flex; gap: 6px; align-items: center; flex-wrap: wrap; }
  #settings form.pair .found { display: flex; gap: 10px; align-items: center; margin: 0; }
  #settings form.pair .found.hit { padding: 8px 10px; border: 1px solid var(--ok); border-radius: 10px; background: color-mix(in srgb, var(--ok) 8%, transparent); }
  #settings form.pair .found.hit > div { flex: 1; } #settings form.pair .found.hit b, #settings form.pair .found.hit small { display: block; }
  #settings form.pair .found .dot { width: 10px; height: 10px; border-radius: 50%; background: var(--ok); flex: none; }
  #settings form.pair .spin { display: inline-block; width: 12px; height: 12px; margin-right: 8px; border: 2px solid var(--line); border-top-color: var(--accent); border-radius: 50%; animation: pair-spin 1s linear infinite; vertical-align: -2px; }
  @keyframes pair-spin { to { transform: rotate(360deg); } }
  @media (prefers-reduced-motion: reduce) { #settings form.pair .spin { animation: none; } }
  #settings details.modelfold { border: 1px solid var(--border); border-radius: var(--radius); padding: 8px 12px; } #settings details.modelfold > summary { font-weight: 650; display: flex; gap: 8px; align-items: center; justify-content: space-between; }
  #settings details.modelfold[open] > summary { margin-bottom: 6px; } #settings details.modelfold .model { border: 0; padding: 0; }
  #settings .model .mh { display: flex; gap: 8px; align-items: center; justify-content: space-between; flex-wrap: wrap; }
  #settings .model.now { border-color: var(--good); box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--good) 40%, transparent); }
  #settings .model details.plus { margin: 4px 0; font-size: 13px; } #settings .model details.plus summary { color: var(--link); font-weight: 600; }
  #settings ul.changes { margin: 0; padding-left: 18px; font-size: 14px; } #settings ul.changes li { margin: 2px 0; }
  #settings .ssr h4 { font-size: 15px; } #settings .ssrphrase { margin: 2px 0 6px; } #settings .ssrtodo { margin: 0 0 6px; } #settings .ssrtodo.warn { color: var(--warn-ink); } #settings .ssrtodo.crit { color: var(--crit-ink); }
  #settings details.ssrdetail { margin-top: 6px; } #settings details.ssrdetail > summary { color: var(--link); font-weight: 600; }
  #settings .ssrwhy { color: var(--crit-ink); font-weight: 600; margin: 4px 0; }
  #settings .ssrlist li.warn .mk { color: var(--warn-ink); } #settings .ssrlist li.err .mk { color: var(--crit-ink); }
  #settings .ssrlist li.warn .why { color: var(--warn-ink); } #settings .ssrlist li.err .why { color: var(--crit-ink); }
  #settings dl.posdl { display: grid; grid-template-columns: max-content 1fr; gap: 3px 14px; margin: 4px 0 8px; font-size: 14px; }
  #settings dl.posdl dt { color: var(--ink-2); font-weight: 600; } #settings dl.posdl dd { margin: 0; font-variant-numeric: tabular-nums; }
  #settings .warnt { color: var(--warn-ink); font-weight: 600; } #settings .lv.ok { color: var(--good-ink); } #settings .lv.warn { color: var(--warn-ink); } #settings .lv.err { color: var(--crit-ink); }
  @media (max-width: 520px) { #settings dl.posdl { grid-template-columns: 1fr; } #settings dl.posdl dd { margin-bottom: 4px; } }
  #settings button.chip { padding: 2px 10px; border-radius: 999px; font-size: .85rem; }
  #settings .hubline { margin: 4px 0; } #settings .hubline .lv.ok { color: var(--good-ink); }
  #settings .linkstate { display: flex; gap: 12px; align-items: center; padding: 12px 14px; border-radius: 12px; border: 2px solid var(--warn); background: color-mix(in srgb, var(--warn) 8%, var(--card, var(--panel))); margin: 6px 0 8px; }
  #settings .linkstate.ok { border-color: var(--good-ink); background: color-mix(in srgb, var(--ok) 9%, var(--card, var(--panel))); }
  #settings .linkstate.err { border-color: var(--crit-ink); background: color-mix(in srgb, var(--err) 8%, var(--card, var(--panel))); }
  #settings .linkstate b, #settings .linkstate small { display: block; } #settings .linkstate small { color: var(--muted); }
  #settings .linkstate .badge { flex: none; width: 38px; height: 38px; border-radius: 50%; display: grid; place-items: center; color: #fff; font-weight: 700; background: var(--warn); }
  #settings .linkstate.ok .badge { background: var(--ok); } #settings .linkstate.err .badge { background: var(--err); }
  #settings .linkstate .tick { stroke-dasharray: 24; stroke-dashoffset: 24; animation: hub-tick .6s ease-out .1s forwards; }
  #settings .linkstate.live .badge { animation: hub-breathe 3.2s ease-in-out infinite; }
  @keyframes hub-tick { to { stroke-dashoffset: 0; } }
  @keyframes hub-breathe { 0%, 100% { box-shadow: 0 0 0 0 color-mix(in srgb, var(--ok) 45%, transparent); } 50% { box-shadow: 0 0 0 8px color-mix(in srgb, var(--ok) 0%, transparent); } }
  @media (prefers-reduced-motion: reduce) { #settings .linkstate .tick { animation: none; stroke-dashoffset: 0; } #settings .linkstate.live .badge { animation: none; } }
  #settings ul.brings { list-style: none; padding: 0; margin: 0 0 8px; display: grid; gap: 4px; }
  #settings ul.brings li { display: grid; grid-template-columns: 22px 1fr; gap: 0 6px; align-items: baseline; }
  #settings ul.brings li small { grid-column: 2; color: var(--muted); }
  #settings ul.brings li.warn small { color: var(--warn-ink); } #settings ul.brings li.err small { color: var(--crit-ink); }
  #settings ul.brings .lv { font-weight: 700; } #settings ul.brings .lv.ok { color: var(--good-ink); } #settings ul.brings .lv.warn { color: var(--warn-ink); } #settings ul.brings .lv.err { color: var(--crit-ink); }
  #settings .unplugnote { font-size: .85rem; margin: 6px 0 0; } #settings .unplugnote label { white-space: nowrap; }
  .pairtoast { position: fixed; bottom: 16px; right: 16px; z-index: 60; padding: 10px 14px; border-radius: 10px; background: var(--ok); color: #fff; font-weight: 600; box-shadow: 0 4px 14px rgba(0,0,0,.2); }
  #settings .actions { display: flex; gap: 8px; flex-wrap: wrap; align-items: center; margin-top: 8px; }
  #settings .warnbox { color: var(--muted); font-size: .88rem; margin: 4px 0 8px; }
  #settings .ssrhead { display: flex; gap: 12px; align-items: flex-start; } #settings .ssrhead h4 { margin: 0 0 4px; } #settings .ssrhead p { margin: 0; font-size: .92rem; }
  #settings .ssrico { flex: none; color: var(--ink); }
  #settings .ssrst { font-size: .78rem; font-weight: 600; padding: 1px 9px; border-radius: 99px; border: 1px solid var(--line); color: var(--muted); margin-left: 6px; white-space: nowrap; }
  #settings .ssrst.ok { color: var(--good-ink); border-color: var(--good-ink); } #settings .ssrst.warn { color: var(--warn-ink); border-color: var(--warn-ink); }
  #settings .ssrsub { margin: 10px 0 2px; font-size: .92rem; }
  #settings .ssrlist { list-style: none; margin: 0 0 8px; padding: 0; }
  #settings .ssrlist li { display: flex; gap: 10px; align-items: flex-start; padding: 6px 0; border-bottom: 1px solid var(--line); }
  #settings .ssrlist .mk { flex: none; width: 22px; height: 22px; border-radius: 50%; display: grid; place-items: center; font-size: .8rem; font-weight: 700; border: 1.5px solid var(--muted); color: var(--muted); }
  #settings .ssrlist li.ok .mk { background: var(--ok); border-color: var(--good-ink); color: #fff; }
  #settings .ssrlist li > div:nth-child(2) { flex: 1; min-width: 0; } #settings .ssrlist .why { color: var(--muted); font-size: .86rem; }
  #settings .ssrlist .act { flex: none; } #settings .ssrlist .sr { position: absolute; width: 1px; height: 1px; overflow: hidden; clip-path: inset(50%); }
  #settings .models { display: grid; grid-template-columns: repeat(auto-fit, minmax(300px, 1fr)); gap: 10px; align-items: start; }
  #settings .model { border: 1px solid var(--line); border-radius: 10px; padding: 10px 12px; }
  #settings .model p { margin: 6px 0; font-size: .92rem; } #settings .model p.rcvs { color: var(--muted); font-size: .86rem; }
  #settings .model svg text { fill: currentColor; font-family: inherit; }
  `;

  const foot = (label, danger) => `<div class="foot"><button type="submit" class="main ${danger ? "danger" : ""}">${label}</button><button type="button" data-cancel>Annuler</button><small>Une copie de station.toml est gardée ; la station redémarre quelques secondes.</small></div>`;

  function casterForm(p, o) {
    const edit = !!o;
    return `<form class="edit" data-op="caster_set" data-pipeline="${esc(p.id)}" ${edit ? `data-index="${o.index}"` : ""}>
      <label>Adresse du caster<input name="host" required placeholder="caster.centipede.fr" value="${esc(edit ? o.host : "")}"></label>
      <label>Port<input name="port" type="number" min="1" max="65535" value="${esc(edit ? o.port : 2101)}" required></label>
      <label>Point de montage<input name="mountpoint" required placeholder="MABASE" value="${esc(edit ? o.mountpoint : "")}"></label>
      <label>Utilisateur<input name="user" placeholder="(facultatif)" value="${esc(edit ? o.user || "" : "")}"></label>
      <label>Mot de passe de la source<input name="password" type="password" autocomplete="new-password" placeholder="${edit && o.has_password ? "inchangé si vide" : "requis"}" ${edit ? "" : "required"}></label>
      <label>Version NTRIP<select name="version"><option value="2" ${!edit || o.version === 2 ? "selected" : ""}>2</option><option value="1" ${edit && o.version === 1 ? "selected" : ""}>1</option></select></label>
      <label>Nom court<input name="name" placeholder="centipede, hub…" value="${esc(edit ? o.name || "" : "")}"></label>
      <label class="row"><input type="checkbox" name="tls" ${edit && o.tls ? "checked" : ""}> TLS (port 443 en général)</label>
      <label>Types RTCM retirés pour ce caster<input name="drop_types" placeholder="ex. 1230, 1033" value="${esc(edit ? (o.drop_types || []).join(", ") : "")}"></label>
      <label>Seulement ces types (vide : tous)<input name="keep_types" placeholder="ex. 1005, 1077, 1087, 1097, 1127, 1230" value="${esc(edit ? (o.keep_types || []).join(", ") : "")}"></label>
      <label>Antenne présentée à ce caster<select name="antenna"><option value="declared" ${!edit || o.antenna !== "null" ? "selected" : ""}>antenne déclarée dans Position et antenne${p.station && p.station.antenna ? ` (${esc(p.station.antenna)})` : ""}</option><option value="null" ${edit && o.antenna === "null" ? "selected" : ""}>ADVNULLANTENNA (Centipède)</option></select></label>
      <div class="foot" style="grid-column:1/-1"><small>ADVNULLANTENNA : la 1033 annonce ADVNULLANTENNA et la 1005 est placée au centre de phase L1 ; il faut alors le décalage du centre de phase de l'antenne (bouton « Antenne » du récepteur).</small></div>
      ${foot(edit ? "Enregistrer le caster" : "Ajouter le caster")}
    </form>`;
  }

  // Liste des antennes de l'IGS : choix avec recherche, et centre de phase L1 (G01, nord, est,
  // haut) rempli d'après la liste (retours du propriétaire du 30/11/2026, point 8). La liste vient
  // du fichier d'antennes de l'IGS téléchargé par la Station C (/api/antennes, réglage éteint par
  // défaut) ; la Station n'embarque plus d'extrait. Sans liste, la saisie libre reste possible.
  // ANT : état du téléchargement (null : la station ne sait pas télécharger) ; ANTLIST : liste.
  let ANT = null, ANTLIST = null, ANTMSG = null;
  const IGS = () => ANTLIST || {};
  const ANT_DEFAUT = "https://files.igs.org/pub/station/general/igs20.atx";
  function antLink() {
    const u = (ANT && ANT.adresse) || ANT_DEFAUT;
    return `<a href="${esc(u)}" target="_blank" rel="noopener noreferrer">${esc(u)}</a>`;
  }
  // Ligne sous le champ « Type d'antenne » : d'où vient la liste, ou le lien pour la télécharger.
  function antSource() {
    const f = ANT && ANT.fichier;
    if (ANTLIST && f) return `Liste des antennes de l'IGS (International GNSS Service) ${esc(f.edition || "")}, téléchargée le ${esc(new Date(f.telecharge_le).toLocaleString("fr"))} depuis ${antLink()}.`;
    if (Object.keys(IGS()).length) return "";
    return `Liste des antennes de l'IGS non téléchargée : lien ${antLink()} (source : IGS, International GNSS Service). Saisissez le nom de l'antenne à la main${ANT ? ", ou allumez le téléchargement dans Réglages › Station › Liste des antennes de l'IGS" : ""}.`;
  }
  const igsKey = (v) => String(v || "").trim().toUpperCase().replace(/\s+/g, " ");
  function igsFind(v) {
    const k = igsKey(v);
    if (!k) return null;
    for (const [name, pco] of Object.entries(IGS())) if (igsKey(name) === k) return { name, pco };
    return null;
  }
  function antennaList() {
    const names = Object.keys(IGS());
    return names.length ? `<datalist id="antennes-igs">${names.map((n) => `<option value="${esc(n)}"></option>`).join("")}</datalist>` : "";
  }
  function antennaWire(f) {
    const note = f.querySelector("[data-antenne-igs]");
    const sync = (fill) => {
      const hit = igsFind(f.elements.antenna.value);
      // Jamais par-dessus une saisie à la main (calibration individuelle) : seulement si les trois
      // champs sont vides ou portent encore les valeurs remplies automatiquement.
      const cur = [f.elements.pco_n.value, f.elements.pco_e.value, f.elements.pco_u.value];
      const libre = cur.every((x) => x === "") || cur.join("|") === (f.dataset.pcoAuto || "");
      if (hit && fill && libre) {
        f.elements.pco_n.value = hit.pco[0]; f.elements.pco_e.value = hit.pco[1]; f.elements.pco_u.value = hit.pco[2];
        f.dataset.pcoAuto = hit.pco.map(String).join("|");
      }
      if (note) note.textContent = hit ? `Antenne de la liste IGS : centre de phase L1 ${hit.pco.join(" / ")} mm (nord / est / haut).`
        : f.elements.antenna.value.trim() && Object.keys(IGS()).length ? "Antenne absente de la liste IGS : vérifiez le nom, ou saisissez son centre de phase à la main." : "";
    };
    f.elements.antenna.oninput = () => sync(true);
    // En quittant le champ : le nom exact de l'IGS (20 caractères, radôme aux colonnes 17 à 20),
    // celui que le hub cherche dans igs20.atx, même si les espaces tapés diffèrent.
    f.elements.antenna.onchange = () => { const hit = igsFind(f.elements.antenna.value); if (hit) f.elements.antenna.value = hit.name; sync(false); };
    sync(false);
  }
  function antennaForm(p) {
    const st = p.station || {}, pco = st.pco_l1_neu_mm || [];
    return `<form class="edit" data-op="antenna_set" data-pipeline="${esc(p.id)}">
      <label>Type d'antenne IGS et radôme<input name="antenna" maxlength="31" list="antennes-igs" autocomplete="off" placeholder="tapez quelques lettres : VSP, NOV, LEI…" value="${esc(st.antenna || "")}"></label>
      ${antennaList()}
      <label>Numéro de série<input name="antenna_serial" maxlength="31" value="${esc(st.antenna_serial || "")}"></label>
      <label>Hauteur de l'ARP (m)<input name="antenna_height_m" type="number" step="0.0001" min="0" max="100" value="${esc(st.antenna_height_m ?? "")}"></label>
      <label>Groupe d'antenne<input name="antenna_group" maxlength="32" placeholder="toit (même nom = même antenne)" value="${esc(st.antenna_group || "")}"></label>
      <label>Centre de phase L1 : nord (mm)<input name="pco_n" type="number" step="0.01" value="${esc(pco[0] ?? "")}"></label>
      <label>est (mm)<input name="pco_e" type="number" step="0.01" value="${esc(pco[1] ?? "")}"></label>
      <label>haut (mm)<input name="pco_u" type="number" step="0.01" value="${esc(pco[2] ?? "")}"></label>
      <p class="msg" data-antenne-igs style="grid-column:1/-1;margin:0"></p>
      ${antSource() ? `<p class="muted" data-antenne-source style="grid-column:1/-1;margin:0"><small>${antSource()}</small></p>` : ""}
      <div class="foot" style="grid-column:1/-1"><small>Choisissez l'antenne dans la liste de l'IGS (igs20.atx) quand elle est là : le centre de phase L1 se remplit tout seul, modifiable pour une calibration individuelle. Type et radôme tels que dans igs20.atx (le hub y lit PCO et PCV) ; le centre de phase L1 (fréquence G01 de l'ANTEX, nord, est, haut) sert aux casters en ADVNULLANTENNA. Groupe : les récepteurs branchés sur une même antenne (séparateur) portent le même nom ; ils sont comparés entre eux et peuvent se compléter.</small></div>
      ${foot("Enregistrer l'antenne")}
    </form>`;
  }
  function moveForm(d, p, o) {
    const others = d.pipelines.filter((q) => q.id !== p.id);
    return `<form class="edit" data-op="output_move" data-pipeline="${esc(p.id)}" data-index="${o.index}">
      <label>Vers le récepteur<select name="to">${others.map((q) => `<option value="${esc(q.id)}">${esc(q.id)} — ${esc(q.inputs.map((i) => i.label).join(", "))}</option>`).join("")}</select></label>
      <div class="foot" style="grid-column:1/-1"><small>La sortie ${esc(o.label)} est alors alimentée par l'autre récepteur ; ses réglages et son mot de passe restent.</small></div>
      ${foot("Déplacer")}
    </form>`;
  }
  function chainsForm(op, d, p, cur, what) {
    const others = d.pipelines.filter((q) => q.id !== p.id && !q.derived && (op !== "complete_set" || (q.station || {}).antenna_group));
    return `<form class="edit" data-op="${op}" data-pipeline="${esc(p.id)}">
      ${others.map((q) => `<label class="row"><input type="checkbox" name="from" value="${esc(q.id)}" ${cur.includes(q.id) ? "checked" : ""}> ${esc(q.id)} <small>${esc(q.inputs.map((i) => i.label).join(", "))}${(q.station || {}).antenna_group ? ` · groupe ${esc(q.station.antenna_group)}` : ""}</small></label>`).join("") || '<div class="foot" style="grid-column:1/-1"><small>Aucun autre récepteur ne convient.</small></div>'}
      <div class="foot" style="grid-column:1/-1"><small>${what}</small></div>
      ${foot("Enregistrer")}
    </form>`;
  }
  function experimentalForm(d) {
    return `<form class="edit" data-op="experimental_add">
      <label>Récepteur repris<select name="source">${d.pipelines.filter((q) => !q.derived).map((q) => `<option value="${esc(q.id)}">${esc(q.id)}</option>`).join("")}</select></label>
      <label>Identifiant du nouveau montage<input name="id" maxlength="32" placeholder="exp" required></label>
      <div class="foot" style="grid-column:1/-1"><small>Le nouveau montage lit le même récepteur, avec la même déclaration de station, pour un point de montage à part : ajoutez-y ensuite le complément de constellations et un caster. Les casters du récepteur repris ne changent pas.</small></div>
      ${foot("Créer le montage expérimental")}
    </form>`;
  }
  function monitorForm(d, p) {
    const refs = d.pipelines.filter((q) => q.id !== p.id && !q.derived);
    const st = p.station || {};
    return `<form class="edit" data-op="monitor_set" data-pipeline="${esc(p.id)}">
      <label>Contrôler la position de l'antenne depuis<select name="reference"><option value="">— pas de contrôle —</option>${refs.map((q) => `<option value="${esc(q.id)}" ${p.monitor === q.id ? "selected" : ""}>${esc(q.id)} — ${esc(q.inputs.map((i) => i.label).join(", "))}</option>`).join("")}</select></label>
      <div class="foot" style="grid-column:1/-1"><small>${st.has_position ? "" : "<b>Déclarez d'abord la position de ce récepteur.</b> "}Chaque seconde, la station calcule la ligne de base RTK depuis le récepteur choisi (une base voisine reçue en NTRIP : « Ajouter une base voisine » ; ou un second récepteur sur une autre antenne du site) et la compare à la position déclarée : mouvement brusque (plus de 3 cm d'un coup) en alerte critique, écart durable (plus de 1,5 cm en plan ou 2,5 cm en hauteur sur 10 min) en avertissement. Résultats dans l'onglet Flux.</small></div>
      ${foot("Enregistrer")}
    </form>`;
  }
  function neighborForm() {
    return `<form class="edit" data-op="neighbor_add">
      <label>Identifiant de la base voisine<input name="id" maxlength="32" placeholder="voisine" required></label>
      <label>Caster<input name="host" required placeholder="caster.centipede.fr"></label>
      <label>Port<input name="port" type="number" min="1" max="65535" value="2101"></label>
      <label>Point de montage de la base voisine<input name="mountpoint" required></label>
      <label>Utilisateur<input name="user" placeholder="(selon le caster)"></label>
      <label>Mot de passe<input name="password" type="password" autocomplete="new-password" placeholder="(selon le caster)"></label>
      <label class="row"><input type="checkbox" name="tls"> TLS</label>
      <div class="foot" style="grid-column:1/-1"><small>La base voisine est lue comme un récepteur (sans sortie) : elle sert de référence au contrôle de position de vos récepteurs. Choisissez une base proche (moins de 20 km) dont la position est connue (sa 1005).</small></div>
      ${foot("Ajouter la base voisine")}
    </form>`;
  }
  // Liaison au hub : elle se crée par appairage (page « Relier au hub ») ; ici, seulement les options
  // d'une liaison existante. L'adresse, le jeton et l'AC ne se saisissent plus à la main.
  function hubForm(p) {
    const h = p.hub_link || {};
    return `<form class="edit" data-op="hub_set" data-pipeline="${esc(p.id)}" data-url="${esc(h.url || "")}">
      <div class="foot" style="grid-column:1/-1"><span>Reliée au hub</span> <b>${esc(h.url || "")}</b></div>
      <label class="row"><input type="checkbox" name="telemetry" ${h.telemetry ? "checked" : ""}> envoyer la télémétrie (état, diagnostics)</label>
      <label class="row"><input type="checkbox" name="receiver_updates" ${h.receiver_updates ? "checked" : ""}> mises à jour du récepteur sur ordre du hub</label>
      <div class="foot" style="grid-column:1/-1"><small>Pour changer de hub ou refaire la liaison : Réglages › Station › Hub, « Relier la station au hub ».</small></div>
      ${foot("Enregistrer la liaison")}
    </form>`;
  }

  function removeForm(op, p, o) {
    const what = op === "caster_remove" ? `Retirer la sortie ${esc(o.label)} du récepteur ${esc(p.id)} ?` : `Retirer le récepteur ${esc(p.id)} (${esc(p.inputs.map((i) => i.label).join(", "))}) ?`;
    const extra = op === "receiver_remove" && p.hub ? " Sa liaison avec le Hub de RTK Community est retirée avec elle." : "";
    return `<form class="edit" data-op="${op}" data-pipeline="${esc(p.id)}" ${o ? `data-index="${o.index}"` : ""}><div class="foot" style="grid-column:1/-1">${what}${extra} Les fichiers de mots de passe sont gardés.</div>${foot("Retirer", true)}</form>`;
  }

  function toggleForm(op, p, o) {
    const on = o ? o.enabled === false : p.enabled === false;
    const what = o ? `${on ? "Reprendre" : "Suspendre"} la sortie ${esc(o.label)} du récepteur ${esc(p.id)} ?` : `${on ? "Reprendre" : "Suspendre"} le récepteur ${esc(p.id)} ?`;
    const why = on ? "" : o ? " Elle reste dans la configuration ; rien ne lui est plus envoyé jusqu'à la reprise." : " Le récepteur n'est plus lu et aucune sortie n'est alimentée ; tout reste dans la configuration.";
    return `<form class="edit" data-op="${op}" data-pipeline="${esc(p.id)}" ${o ? `data-index="${o.index}"` : ""} data-enabled="${on}"><div class="foot" style="grid-column:1/-1">${what}${why}</div>${foot(on ? "Reprendre" : "Suspendre", !on)}</form>`;
  }

  function receiverForm(d) {
    const free = d.ports.filter((p) => !p.used);
    const opts = free.map((p) => `<option value="${esc(p.path)}">${esc(p.label)}${p.device ? ` → ${esc(p.device)}` : ""}</option>`).join("");
    return `<form class="edit" data-op="receiver_add">
      <label>Port série<select name="device">${opts}<option value="">— adresse TCP ci-contre —</option></select></label>
      <label>Vitesse (bauds)<select name="baud">${[115200, 460800, 230400, 921600, 38400, 57600, 9600].map((b) => `<option ${b === 115200 ? "selected" : ""}>${b}</option>`).join("")}</select></label>
      <label>Ou adresse TCP<input name="address" placeholder="192.168.1.20:5015"></label>
      <label>Identifiant du récepteur<input name="id" placeholder="base2 (libre)" maxlength="32"></label>
      <label>Identifiant de station RTCM<input name="station_id" type="number" min="0" max="4095" placeholder="0–4095"></label>
      <label>Antenne (code IGS)<input name="antenna" placeholder="ANN-MB-00"></label>
      <div class="foot" style="grid-column:1/-1"><small>${free.length ? "Ports libres détectés sur cette machine." : "Aucun port série libre détecté : branchez le récepteur ou donnez une adresse TCP."} Les casters de ce récepteur s'ajoutent ensuite ; le récepteur est lu tel quel (rien ne lui est envoyé).</small></div>
      ${foot("Ajouter le récepteur")}
    </form>`;
  }

  function recordingForm(p, o) {
    const edit = !!o, rinex = !edit || o.kind === "rinex";
    const sel = (name, opts, cur) => `<select name="${name}">${opts.map(([v, l]) => `<option value="${v}" ${String(cur) === String(v) ? "selected" : ""}>${l}</option>`).join("")}</select>`;
    return `<form class="edit" data-op="recording_set" data-pipeline="${esc(p.id)}" ${edit ? `data-index="${o.index}"` : ""}>
      <label>Format${sel("kind", [["rinex", "RINEX natif (observations + navigation)"], ["rtcm", "RTCM brut (fichiers horaires)"]], rinex ? "rinex" : "rtcm")}</label>
      <label>Version RINEX${sel("version", [["4.02", "4.02"], ["3.05", "3.05"], ["3.04", "3.04"]], edit && o.version || "4.02")}</label>
      <label>Découpage${sel("period", [["hourly", "horaire"], ["daily", "quotidien"]], edit && o.period || "hourly")}</label>
      <label>Pas (s)${sel("interval_s", [["1", "1 s"], ["5", "5 s"], ["15", "15 s"], ["30", "30 s"], ["0", "tout"]], edit && o.interval_s !== undefined ? o.interval_s : 1)}</label>
      <label>Jours gardés<input name="keep_days" type="number" min="1" max="3650" value="${esc(edit ? o.keep_days : 30)}"></label>
      <label>Marqueur IGS (9 caractères)<input name="marker" maxlength="9" placeholder="MABA00FRA" value="${esc(edit && o.marker || "")}"></label>
      <label>Dossier<input name="dir" placeholder="enregistrements/${esc(p.id)}" value="${esc(edit ? o.dir : "")}"></label>
      <label class="row"><input type="checkbox" name="gzip" ${!edit || o.gzip !== false ? "checked" : ""}> gzip</label>
      <label class="row" data-k="rinex"><input type="checkbox" name="hatanaka" ${edit && o.hatanaka ? "checked" : ""}> Hatanaka (.crx, format de l'IGS, 2 à 3 fois plus petit)</label>
      <label data-k="rinex">Envoi de chaque fichier (dépôt rclone)<input name="push" placeholder="rgp:depot/MABA (facultatif)" value="${esc(edit && o.push || "")}"></label>
      <div class="foot" style="grid-column:1/-1"><small>RINEX écrit par la station elle-même, depuis le flux RTCM (MSM et éphémérides), nom long IGS, sans convertisseur extérieur. Le 4.02 est lu par les outils récents (gfzrnx, RTKLIB ≥ 2.4.3 b34, PRIDE) ; le 3.05 et le 3.04 par tous. Hatanaka : se relit avec CRX2RNX (GSI), comme les fichiers du RGP et de l'IGS.</small></div>
      ${foot(edit ? "Enregistrer" : "Ajouter l'enregistrement")}
    </form>`;
  }

  function localForm(p, o) {
    const edit = !!o, k = edit ? o.kind : "ntrip_caster";
    return `<form class="edit" data-op="local_set" data-pipeline="${esc(p.id)}" ${edit ? `data-index="${o.index}"` : ""}>
      <label>Sortie<select name="kind">${[["ntrip_caster", "caster NTRIP local (rovers du site)"], ["tcp_server", "serveur TCP (RTCM brut)"], ["serial", "port série (radio, câble)"]].map(([v, l]) => `<option value="${v}" ${k === v ? "selected" : ""}>${l}</option>`).join("")}</select></label>
      <label data-k="ntrip_caster tcp_server">Adresse d'écoute<input name="listen" placeholder="${k === "tcp_server" ? "0.0.0.0:5016" : "0.0.0.0:2101"}" value="${esc(edit && o.listen || "")}"></label>
      <label data-k="ntrip_caster">Point de montage<input name="mountpoint" placeholder="LOCAL" value="${esc(edit && o.mountpoint || "")}"></label>
      <label data-k="ntrip_caster">Utilisateur (facultatif)<input name="user" value="${esc(edit && o.user || "")}"></label>
      <label data-k="ntrip_caster">Mot de passe<input name="password" type="password" autocomplete="new-password" placeholder="${edit && o.has_password ? "inchangé si vide" : "avec un utilisateur"}"></label>
      <label data-k="ntrip_caster tcp_server">Clients au plus<input name="max_clients" type="number" min="1" max="64" value="${esc(edit && o.max_clients || 8)}"></label>
      <label data-k="serial">Port série<input name="device" placeholder="/dev/ttyAMA0" value="${esc(edit && o.device || "")}"></label>
      <label data-k="serial">Vitesse (bauds)<select name="baud">${[9600, 19200, 38400, 57600, 115200].map((b) => `<option ${(edit && o.baud || 38400) === b ? "selected" : ""}>${b}</option>`).join("")}</select></label>
      <div class="foot" style="grid-column:1/-1"><small>Pour les rovers du site, sans Internet : caster NTRIP v1 et v2 (table des sources, mot de passe facultatif), RTCM brut en TCP, ou RTCM sur un port série (radio UHF). Le flux est celui du récepteur, position de la station comprise.</small></div>
      ${foot(edit ? "Enregistrer" : "Ajouter la sortie")}
    </form>`;
  }

  function notifyForm(d) {
    const c = (d.notify && d.notify.channels) || {};
    return `<form class="edit" data-op="notify_set">
      <label>ntfy : URL du sujet<input name="ntfy" placeholder="https://ntfy.sh/ma-station-a1b2" value="${esc(c.ntfy || "")}"></label>
      <label>Jeton ntfy (facultatif)<input name="ntfy_token" type="password" autocomplete="off" placeholder="${c.ntfy_token ? "inchangé si vide" : "tk_… si le sujet est protégé"}"></label>
      <label>Webhook (POST JSON)<input name="webhook" placeholder="https://domotique.local/api/webhook/station" value="${esc(c.webhook || "")}"></label>
      <label>Jeton du webhook (facultatif)<input name="webhook_token" type="password" autocomplete="off" placeholder="${c.webhook_token ? "inchangé si vide" : "Authorization: Bearer"}"></label>
      <label>Telegram : identifiant de la conversation<input name="telegram_chat_id" placeholder="123456789 (−100… pour un groupe)" value="${esc(c.telegram_chat_id || "")}"></label>
      <label>Jeton du robot Telegram<input name="telegram_token" type="password" autocomplete="off" placeholder="${c.telegram_token ? "inchangé si vide" : "123456:ABC… (BotFather)"}"></label>
      <label>Courriel : destinataire(s)<input name="email_to" placeholder="moi@exemple.fr (trois au plus, séparés par des virgules)" value="${esc(c.email_to || "")}"></label>
      <label>Serveur SMTP<input name="email_smtp" placeholder="smtps://smtp.exemple.fr:465 ou smtp://smtp.exemple.fr:587" value="${esc(c.email_smtp || "")}"></label>
      <label>Compte SMTP<input name="email_user" autocomplete="off" placeholder="souvent l'adresse elle-même" value="${esc(c.email_user || "")}"></label>
      <label>Mot de passe SMTP<input name="email_password" type="password" autocomplete="new-password" placeholder="${c.email_password ? "inchangé si vide" : "mot de passe d'application"}"></label>
      <label>Expéditeur (facultatif)<input name="email_from" placeholder="par défaut : le compte SMTP" value="${esc(c.email_from || "")}"></label>
      <label>Niveau envoyé<select name="min_level">${[["warning", "attention et critique"], ["critical", "critique seulement"], ["info", "tout, informations comprises"]].map(([v, l]) => `<option value="${v}" ${(c.min_level || "warning") === v ? "selected" : ""}>${l}</option>`).join("")}</select></label>
      <label>Silence entre deux envois d'une même alerte (s)<input name="quiet_s" type="number" min="0" max="86400" value="${esc(c.quiet_s ?? 300)}"></label>
      <label class="row"><input type="checkbox" name="resolved" ${c.resolved !== false ? "checked" : ""}> prévenir aussi quand c'est résolu</label>
      <div class="foot" style="grid-column:1/-1"><small>Au moins un canal. Les jetons et le mot de passe SMTP vont dans secrets/ (0600), jamais dans station.toml ni dans une adresse. Courriel : serveur de votre fournisseur avec un mot de passe d'application (TLS ou STARTTLS exigés), ou relais local smtp://127.0.0.1:25 sans mot de passe. Partent : alertes de surveillance, diagnostics des agents, redémarrages demandés depuis la page.</small></div>
      ${foot("Enregistrer les alertes")}
    </form>`;
  }
  function confirmForm(op, what, label, danger, extra) {
    return `<form class="edit" data-op="${op}" ${extra || ""}><div class="foot" style="grid-column:1/-1">${what}</div>${foot(label, danger)}</form>`;
  }
  function loginForm() {
    return `<form class="edit" data-op="ui_password_set">
      <label>Mot de passe actuel<input name="current" type="password" required autocomplete="current-password"></label>
      <label>Nouveau mot de passe (8 caractères au moins)<input name="password" type="password" required minlength="8" autocomplete="new-password"></label>
      <label>Nouveau mot de passe, encore<input name="password2" type="password" required minlength="8" autocomplete="new-password"></label>
      <div class="foot" style="grid-column:1/-1"><small>Gardé haché (PBKDF2) dans secrets/ui-password. Tous les appareils connectés sont déconnectés ; celui-ci reste connecté avec le nouveau mot de passe. Rien ne redémarre.</small></div>
      <div class="foot"><button type="submit" class="main">Changer le mot de passe</button><button type="button" data-cancel>Annuler</button></div>
    </form>`;
  }
  // Périphériques USB (7/11) : chaque nom stable de /dev/serial/by-id, son port USB physique,
  // la chaîne qui le lit ; et les ports de la configuration qui ne sont plus branchés.
  function usbNow(n) {
    if (!n) return "";
    if (n.suspended) return `<span>suspendue</span>`;
    if (n.unplugged) return `<span>débranché</span>`;
    const age = n.last_frame_age_s;
    const parts = [`<span>${Math.round((n.in_bps || 0) / 100) / 10} ko/s</span>`];
    if (age !== null && age !== undefined && age > 10) parts.push(`<span>rien reçu depuis ${Math.round(age)} s</span>`);
    if (n.satellites) parts.push(`<span>${n.satellites} sat.</span>`);
    return parts.join(" · ");
  }
  // Périphériques USB et récepteurs branchés, en un seul tableau : un appareil par ligne (ses
  // ports regroupés par numéro de série), qui l'utilise, et ce que la détection en dit.
  function usbDevices(d) {
    const v = d.devices || { devices: [], missing: [] };
    const DST = { probing: "écoute en cours…", added: "ajouté", to_configure: "à configurer", not_gnss: "pas un récepteur reconnu", error: "erreur" };
    const groups = [];
    for (const x of v.devices || []) {
      const u = x.usb || {}, key = u.serial ? `${u.vendor_id}:${u.product_id}:${u.serial}` : x.label;
      let g = groups.find((y) => y.key === key);
      if (!g) { g = { key, model: x.model || [u.manufacturer, u.product].filter(Boolean).join(" ") || "périphérique", usb: u, ports: [] }; groups.push(g); }
      g.ports.push(x);
    }
    const rows = groups.map((g) => {
      const u = g.usb;
      const used = g.ports.filter((x) => (x.used_by || []).length), free = g.ports.filter((x) => !(x.used_by || []).length);
      const who = [...new Set(used.flatMap((x) => (x.used_by || []).map((w) => `récepteur ${w.pipeline}${w.enabled === false ? " (suspendu)" : ""}`)))].join(", ");
      const nowx = used.flatMap((x) => (x.used_by || []).map((w) => w.now).filter(Boolean))[0];
      const det = free.map((x) => x.detection).filter((t) => t && t.state !== "same_device")[0];
      const ports = g.ports.length > 1 ? `${g.ports.length} ports : ${used.length ? (used.length === 1 ? "un utilisé" : `${used.length} utilisés`) : "aucun utilisé"}${free.length ? `, ${free.length === 1 ? "un libre" : `${free.length} libres`}` : ""}` : (used.length ? "utilisé" : "libre");
      return `<tr><td>${esc(g.model)}<div class="sub">${u.port ? `port USB ${esc(u.port)}` : ""}${u.serial ? ` · n° ${esc(u.serial)}` : ""}</div></td>
        <td>${esc(ports)}<div class="sub">${esc(g.ports.map((x) => x.tty || x.label).join(", "))}</div></td>
        <td>${who ? esc(who) : '<span class="muted">aucun</span>'}${nowx ? `<div class="sub">${usbNow(nowx)}</div>` : ""}${det ? `<div class="sub">${esc(DST[det.state] || det.state)}${det.message ? ` : ${esc(det.message)}` : ""}</div>` : ""}</td></tr>`;
    }).join("");
    const miss = (v.missing || []).map((m) => `<tr><td>récepteur ${esc(m.pipeline)} (${m.role === "output" ? "sortie" : "entrée"}${m.enabled === false ? ", suspendue" : ""})</td><td><div class="sub">${esc(m.device)}</div></td><td>débranché : il reprend seul dès qu'il est rebranché</td></tr>`).join("");
    return `<div class="chain"><h4>Appareils branchés <small>${groups.length} appareil(s)${(v.missing || []).length ? ` · ${(v.missing || []).length} absent(s)` : ""}${d.auto_receivers === false ? " · ajout automatique désactivé" : " · un récepteur branché est reconnu et ajouté tout seul"}</small></h4>
      ${rows ? `<table><tr><th>Appareil</th><th>Ports</th><th>Utilisé par</th></tr>${rows}${miss}</table>` : `<p class="muted">Aucun appareil série USB branché.</p>`}
      <p class="muted" style="margin:6px 0 0"><small>Lecture seule : rien n'est envoyé aux ports. Le numéro de port USB reste le même tant que le câble est dans la même prise.</small></p></div>`;
  }

  // Réglages › Station : téléchargement de la liste des antennes de l'IGS (Station C seulement ;
  // éteint par défaut, aucun contact extérieur tant qu'il l'est).
  function antBlock() {
    if (!ANT) return "";
    const f = ANT.fichier;
    const etat = f ? `<p style="margin:4px 0">Fichier en service : <b>${esc(f.edition || "édition non nommée")}</b> (ANTEX ${esc(f.version_antex)}), ${esc(String(f.antennes))} antennes, ${esc((f.octets / 1048576).toFixed(1))} Mio, téléchargé le ${esc(new Date(f.telecharge_le).toLocaleString("fr"))}<br><small>SHA-256 <code>${esc(f.sha256)}</code><br>depuis ${esc(f.adresse)}</small></p>`
      : `<p style="margin:4px 0">Liste des antennes de l'IGS non téléchargée : lien ${antLink()}. Le nom de l'antenne se saisit à la main.</p>`;
    const err = ANT.erreur ? `<p class="msg err" style="margin:4px 0">Dernier essai${ANT.essai_le ? ` (${esc(new Date(ANT.essai_le).toLocaleString("fr"))})` : ""} : ${esc(ANT.erreur)}</p>` : "";
    return `<div class="chain" data-sub="station" id="antennes-igs-reglages"><h4>Liste des antennes de l'IGS <small>${ANT.telechargement ? "téléchargement allumé" : "téléchargement éteint"}</small></h4>
      <p class="intro" style="margin:0">La liste des antennes de la page « Position et antenne » vient du fichier d'antennes de l'IGS (International GNSS Service, source des noms et des centres de phase), téléchargé depuis son site et mis à jour à la demande. Éteint par défaut : la station ne contacte alors aucun site.</p>
      ${ANTMSG ? `<div class="msg ${ANTMSG.err ? "err" : "ok"}">${esc(ANTMSG.text)}</div>` : ""}${etat}${ANT.en_cours ? `<p class="msg">Téléchargement en cours…</p>` : err}
      <form class="ant" data-ant-form style="display:grid;gap:6px">
        <label class="row"><input type="checkbox" name="telechargement" ${ANT.telechargement ? "checked" : ""}> télécharger la liste des antennes de l'IGS</label>
        <label>Adresse du fichier d'antennes<input name="adresse" maxlength="512" required value="${esc(ANT.adresse)}" spellcheck="false" autocomplete="off"></label>
        <div class="actions"><button type="submit">Enregistrer</button><button type="button" data-ant-defaut ${ANT.adresse === ANT.adresse_defaut ? "disabled" : ""}>Revenir à l'adresse par défaut</button><button type="button" data-ant-maj ${!ANT.telechargement || ANT.en_cours ? "disabled" : ""}>Mettre à jour maintenant</button></div>
        <small class="muted">Adresse par défaut : ${esc(ANT.adresse_defaut)} (igs20.atx, toujours la dernière édition publiée par l'IGS). http:// ou https:// seulement. Réglage gardé dans antennes.toml, à côté de station.toml.</small>
      </form></div>`;
  }
  async function antPost(path, body) {
    try {
      const r = await fetch("api/antennes/" + path, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body || {}) });
      const b = await r.json().catch(() => ({}));
      if (r.ok) { ANT = b; ANTMSG = { text: path === "mettre-a-jour" ? "Téléchargement lancé." : "Enregistré." }; } else ANTMSG = { text: b.error || `refus (${r.status})`, err: true };
    } catch (e) { ANTMSG = { text: "station injoignable", err: true }; }
    render();
    if (ANT && ANT.en_cours) antWatch();
  }
  // Suivi du téléchargement : relu chaque seconde jusqu'à la fin, puis la liste.
  async function antWatch() {
    for (let i = 0; i < 900; i++) {
      await new Promise((r) => setTimeout(r, 1000));
      try { const r = await fetch("api/antennes", { cache: "no-store" }); if (r.ok) ANT = await r.json(); } catch (e) { /* réessayé */ }
      if (!ANT || !ANT.en_cours) break;
    }
    await antLoadList();
    if (ANT && !ANT.en_cours) ANTMSG = ANT.erreur ? null : { text: "Liste des antennes à jour." };
    render();
  }
  async function antLoadList() {
    ANTLIST = null;
    if (!ANT || !ANT.fichier) return;
    try { const r = await fetch("api/antennes/liste", { cache: "no-store" }); if (r.ok) ANTLIST = (await r.json()).antennes || null; } catch (e) { /* liste absente */ }
  }
  function antWire(el) {
    const f = el.querySelector("[data-ant-form]");
    if (!f) return;
    f.onsubmit = (ev) => { ev.preventDefault(); antPost("reglages", { telechargement: f.elements.telechargement.checked, adresse: f.elements.adresse.value.trim() }); };
    const d = f.querySelector("[data-ant-defaut]"); if (d) d.onclick = () => antPost("reglages", { adresse_defaut: true });
    const m = f.querySelector("[data-ant-maj]"); if (m) m.onclick = () => antPost("mettre-a-jour", {});
  }
  function extras(d) {
    const n = d.notify || {}, c = n.channels || null;
    const chans = c ? [c.ntfy ? `ntfy (${esc(c.ntfy)})` : "", c.webhook ? `webhook (${esc(c.webhook)})` : "", c.telegram_chat_id ? "Telegram" : "", c.email_to ? `courriel (${esc(c.email_to)})` : ""].filter(Boolean).join(", ") : "";
    const last = n.last_sent ? `dernier envoi ${esc(new Date(n.last_sent.at_utc).toLocaleString())} (${n.last_sent.ok ? "parti" : "échec"})` : "aucun envoi depuis le démarrage";
    const LVN = { info: "information", warning: "attention", critical: "critique" };
    return `<div class="chain" data-sub="station"><h4>Alertes envoyées <small>${c ? `<span>${chans}</span> · <span>niveau ${esc(LVN[c.min_level] || c.min_level)} et plus</span> · <span>${esc(n.sent || 0)} envoyée(s), ${esc(n.failed || 0)} en échec</span> · <span>${last}</span>` : "aucune : rien ne part de la station"}</small></h4>
      ${n.last_error ? `<p class="msg err">${esc(n.last_error)}</p>` : ""}
      ${n.journal_error ? `<p class="msg err"><span>Journal des notifications indisponible</span> : ${esc(n.journal_error)}</p>` : ""}
      <div class="actions"><button data-open="notify">${c ? "Modifier" : "Régler les alertes"}</button>${c ? `<button data-open="notify_test">Envoyer un essai</button><button class="danger" data-open="notify_remove">Retirer</button>` : ""}<small style="color:var(--muted)">ntfy (application gratuite sur téléphone), webhook ou Telegram.</small></div>
      ${OPEN === "notify" ? notifyForm(d) : ""}
      ${OPEN === "notify_test" ? confirmForm("notify_test", "Envoyer un message d'essai sur tous les canaux réglés ? Rien ne redémarre.", "Envoyer l'essai") : ""}
      ${OPEN === "notify_remove" ? confirmForm("notify_remove", "Ne plus rien envoyer ? Les fichiers de jetons sont gardés.", "Retirer", true) : ""}
    </div>
    <div class="chain" data-sub="station"><h4>Mot de passe de la station <small>${d.login && d.login.read_protected ? "demandé aussi pour lire les pages" : "demandé pour tout changement ; lecture des pages libre sur le réseau"}</small></h4>
      <p style="color:var(--muted);margin:0 0 6px">Donné une fois par appareil : il n'est plus redemandé jusqu'à « Se déconnecter » (en haut à droite). Même mot de passe par le tunnel du hub. Mot de passe oublié : sur la machine, <code>sudo rtkc-station --reset-password</code> (ou le lien par courriel si celui des alertes est réglé).</p>
      <div class="actions"><button data-open="login">Changer le mot de passe</button><button data-open="read_protect">${d.login && d.login.read_protected ? "Laisser lire les pages sans mot de passe" : "Demander aussi le mot de passe pour lire"}</button></div>
      ${OPEN === "login" ? loginForm() : ""}
      ${OPEN === "read_protect" ? confirmForm("ui_read_protect", d.login && d.login.read_protected ? "Laisser lire les pages sans mot de passe sur le réseau ? Les changements le demandent toujours." : "Demander le mot de passe aussi pour lire les pages ?", d.login && d.login.read_protected ? "Laisser lire" : "Protéger la lecture", false, `data-enabled="${d.login && d.login.read_protected ? 0 : 1}"`) : ""}
    </div>
    `;
  }

  // Récepteurs présents : ceux déjà en chaîne (port série ou adresse TCP ; une base voisine lue en NTRIP n'en est
  // pas un) et ceux que la station vient de reconnaître sur un port sans les avoir encore mis en chaîne.
  function receiversSeen(d) {
    const chained = d.pipelines.filter((q) => !q.derived && (q.inputs || []).some((i) => i.kind === "serial" || i.kind === "tcp")).length;
    const waiting = (d.detected || []).filter((x) => x.state === "to_configure").length;
    return chained + waiting;
  }
  // Modèles multi-récepteurs : l'essentiel, en clair. Montrés seulement quand plusieurs récepteurs sont présents,
  // et après les réglages de la base elle-même.
  function schema(kind) {
    const ant = (x) => `<g transform="translate(${x},14)"><path d="M-14 10 L0 -6 L14 10 Z" fill="none" stroke="currentColor"/><line x1="0" y1="10" x2="0" y2="22" stroke="currentColor"/></g>`;
    const box = (x, y, t, c, w) => `<rect x="${x}" y="${y}" width="${w || 62}" height="22" rx="5" fill="${c || "none"}" fill-opacity=".15" stroke="currentColor"/><text x="${x + (w || 62) / 2}" y="${y + 15}" text-anchor="middle" font-size="11">${t}</text>`;
    const arr = (x1, y1, x2, y2) => `<line x1="${x1}" y1="${y1}" x2="${x2}" y2="${y2}" stroke="currentColor" marker-end="url(#fl)"/>`;
    const txt = (x, y, t, sz, anchor) => `<text x="${x}" y="${y}" font-size="${sz || 11}"${anchor ? ` text-anchor="${anchor}"` : ""}>${t}</text>`;
    const split = (x) => `<rect x="${x - 18}" y="36" width="36" height="12" rx="3" fill="none" stroke="currentColor"/>${txt(x + 24, 46, "séparateur", 11)}`;
    // Le boîtier : Pi 5 avec Station de RTK Community, SSD, alimentation, hub USB alimenté si plusieurs récepteurs.
    // Micro-ordinateur : Raspberry Pi 5, Orange Pi ou autre. Le SSR régional (Ginan) et le PPP
    // tournent sur le serveur du hub, jamais dans la base : 2 à 4 Go suffisent partout.
    const station = (y, usbhub, ssr) => box(9, y, "micro-ordinateur · Station", "#8a5bb5", 170)
      + txt(9, y + 32, ssr ? "Pi 5, Orange Pi… · SSR calculé par le hub" : "Pi 5, Orange Pi… · SSD NVMe ou USB", 11)
      + txt(9, y + 46, `${ssr ? "SSD · " : ""}alim USB-C${usbhub ? " · hub USB alimenté" : ""}`, 11);
    const out = (y0, labels) => labels.map((l, k) => arr(179, y0 + 11, 194, y0 - 12 + k * 20) + txt(197, y0 - 9 + k * 20, l, 11)).join("");
    let g = "";
    if (kind === "un") g = ant(40) + arr(40, 36, 40, 52) + box(9, 54, "récepteur", "#2a78d6") + arr(40, 76, 40, 100) + txt(46, 92, "USB", 11) + station(102) + out(102, ["Centipède", "hub", "autre caster"]);
    if (kind === "ssr") g = ant(90) + txt(112, 14, "antenne IGS calibrée", 11) + split(90) + arr(80, 48, 44, 60) + arr(100, 48, 136, 60) + box(9, 62, "A · UM982", "#2a78d6") + box(110, 62, "B · X5", "#1baf7a")
      + arr(40, 84, 40, 100) + arr(141, 84, 141, 100) + station(102, true, true) + out(102, ["A → Centipède (ADVNULL)", "B → hub (SSR, PPP)", "B → RINEX 24 h"]);
    if (kind === "multi") g = ant(40) + ant(141) + arr(40, 36, 40, 52) + arr(141, 36, 141, 52) + box(9, 54, "récepteur 1", "#2a78d6") + box(110, 54, "récepteur 2", "#1baf7a")
      + arr(40, 76, 40, 100) + arr(141, 76, 141, 100) + station(102, true) + out(102, ["base 1 → ses casters", "base 2 → ses casters"]);
    if (kind === "tr") g = ant(90) + split(90) + arr(80, 48, 44, 60) + arr(100, 48, 136, 60) + box(9, 62, "A · UM982", "#2a78d6") + box(110, 62, "B · X5", "#1baf7a") + arr(110, 73, 73, 73) + txt(91, 94, "complète, relaie", 11, "middle")
      + arr(40, 84, 40, 100) + arr(141, 84, 141, 100) + station(102, true) + out(102, ["Centipède (A complété)", "hub", "autres casters"]);
    if (kind === "ref") g = ant(50) + ant(233) + txt(140, 16, "1 à 5 m", 11, "middle") + box(4, 54, "A · UM982", "#2a78d6") + box(70, 54, "B · X5", "#1baf7a") + box(136, 54, "C · secours") + box(202, 54, "D", "#eb6834")
      + arr(50, 36, 35, 52) + arr(50, 36, 101, 52) + arr(50, 36, 167, 52) + arr(233, 36, 233, 52)
      + `<g font-size="11">${txt(4, 88, "Centipède", 11)}${txt(70, 88, "hub, RINEX", 11)}${txt(136, 88, "relais", 11)}${txt(202, 88, "déplacement", 11)}</g>`
      + [35, 101, 167, 233].map((x) => `<line x1="${x}" y1="92" x2="${x}" y2="100" stroke="currentColor"/>`).join("") + `<line x1="35" y1="100" x2="233" y2="100" stroke="currentColor"/>` + arr(134, 100, 134, 108)
      + box(50, 110, "micro-ordinateur · Station", "#8a5bb5", 170) + txt(4, 146, "Pi 5, Orange Pi… · SSD · alim USB-C · hub USB alimenté", 11);
    return `<svg viewBox="0 0 340 156" width="100%" style="min-width:300px;max-width:520px;color:var(--ink);stroke-width:1.5" role="img"><defs><marker id="fl" viewBox="0 0 8 8" refX="7" refY="4" markerWidth="6" markerHeight="6" orient="auto-start-reverse"><path d="M0 0 L8 4 L0 8 Z" fill="currentColor"/></marker></defs>${g}</svg>`;
  }

  // Mode base SSR : à quoi il sert, où l'on en est, ce qu'il manque. Toujours visible (même avec un seul
  // récepteur : on voit alors ce qu'il faut ajouter). La mise en place elle-même reste dans les modèles.
  function ssrIcon() {
    // Un satellite, ses corrections (arcs) et la base au sol : la base aide à calculer les corrections SSR.
    return `<svg class="ssrico" viewBox="0 0 48 48" width="48" height="48" role="img" aria-label="Base SSR">
      <rect x="1" y="1" width="46" height="46" rx="11" fill="color-mix(in srgb, #1baf7a 14%, transparent)" stroke="color-mix(in srgb, #1baf7a 55%, transparent)"/>
      <g fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <g transform="rotate(-35 14 13)"><rect x="10.5" y="10" width="7" height="6" rx="1.2"/><path d="M4 11h5v4H4zM19 11h5v4h-5z"/></g>
        <path d="M21 22a9 9 0 0 1 4 7M25.5 18.5a14.5 14.5 0 0 1 6 10" stroke="#1baf7a"/>
        <path d="M24 42l7-12 7 12zM31 30v-4"/><path d="M19 42h24"/>
      </g></svg>`;
  }
  // Calcul SSR régional (Ginan, sur le hub) : ce que le hub attend du flux du récepteur B, vérifié
  // tout seul (api/settings/ssr-check, lecture seule) au chargement puis toutes les 5 min.
  let SSRCHK = null;
  async function ssrCheck(id) {
    if (SSRCHK && SSRCHK.id === id && (SSRCHK.loading || Date.now() - SSRCHK.at < 300000)) return;
    SSRCHK = { id, loading: true, at: Date.now() };
    try {
      const r = await fetch(`api/settings/ssr-check?pipeline=${encodeURIComponent(id)}`, { cache: "no-store" });
      const j = await r.json().catch(() => ({}));
      SSRCHK = { id, at: Date.now(), ok: r.ok && !!j.ok, findings: r.ok ? j.findings || [] : [j.error || "vérification indisponible"] };
    } catch (e) { SSRCHK = { id, at: Date.now(), ok: false, findings: ["station injoignable"] }; }
    render();
  }
  // Mode base SSR, version simple (retour du propriétaire, 11/11 : « usine à gaz ») : au repos,
  // un titre, une pastille, une phrase, un bouton. Trois vrais prérequis seulement, ceux que
  // l'utilisateur fournit (récepteur compatible, modèle d'antenne, station reliée au hub) ; le
  // reste (même antenne, RINEX, répartition des flux) est fait par « Activer ». Le détail est
  // replié.
  function ssrState(d) {
    const own = d.pipelines.filter((q) => !q.derived);
    const off = offIds();
    const present = own.filter((q) => !off.has(q.id));
    const roles = ssrRoles(present);
    const a = roles.a, b = roles.b;
    // Configuration existante qui met un UM980 en B : le dire.
    const cfgB = present.find((q) => q.station && q.station.antenna_group && (q.outputs || []).some((o) => o.kind === "rinex") && present.some((r) => r !== q && r.station && r.station.antenna_group === q.station.antenna_group));
    const badB = cfgB && rxKind(cfgB) === "um980" ? cfgB : null;
    const antenna = !!(b && b.station && b.station.antenna) && b.station.antenna !== "ADVNULLANTENNA";
    const linked = !!(b && (b.hub || b.hub_link));
    const hubOk = linked && (((ST && ST.hubs) || []).find((h) => h.pipeline === b.id) || {}).state === "ok";
    const applied = !!(a && b && b.station && b.station.antenna_group && (a.station || {}).antenna_group === b.station.antenna_group && (b.outputs || []).some((o) => o.kind === "rinex"));
    if (linked) ssrCheck(b.id);
    const chk = linked && SSRCHK && SSRCHK.id === b.id && !SSRCHK.loading ? SSRCHK : null;
    const gin = ginanState(b, hubOk);
    const was = !!(d.ssr_state && d.ssr_state.in_service);
    const pre = [
      [!!(a && b) && !badB, "Récepteur compatible", badB ? `${badB.id} est un UM980 : défaut P(Y), il ne peut pas servir le SSR.` : b && a ? `${b.id} (${RXNAME[rxKind(b)]}) pour le hub, ${a.id} (${RXNAME[rxKind(a)]}) pour Centipède.` : "Aucun récepteur compatible : il faut un mosaic-X5 ou un UM982."],
      [antenna, "Modèle de l'antenne réelle", antenna ? `${b.station.antenna} sur ${b.id}.` : `Le hub a besoin du modèle exact de l'antenne${b ? ` de ${b.id}` : ""}.`],
      [linked, "Station reliée au hub", linked ? "Liaison en place." : "Le hub calcule le SSR : la station doit lui être reliée."],
    ];
    let st;
    if (!pre[0][0]) st = { key: "impossible", label: "Pas possible", lv: "crit", phrase: pre[0][2], todo: badB ? "Mettre le mosaic-X5 en B avec « Activer »." : "Brancher un mosaic-X5 (ou un UM982) sur la même antenne.", btn: badB ? `<button class="main" data-open="ssrapply">Changer les récepteurs</button>` : "" };
    else if (!antenna) st = { key: "incomplet", label: "À compléter", lv: "warn", phrase: pre[1][2], btn: `<button class="main" data-open="antenna:${esc(b.id)}">Indiquer le modèle de l'antenne</button>` };
    else if (!linked) st = { key: "incomplet", label: "À compléter", lv: "warn", phrase: pre[2][2], btn: `<a class="btn main" href="#reglages/station" data-pair-open>Relier au hub</a>` };
    else if (!applied) st = { key: "pret", label: "Prêt", lv: "info", phrase: `Tout est prêt : « Activer » range les flux, ${b.id} pour le hub, ${a.id} pour Centipède.`, btn: `<button class="main" data-open="ssrapply" ${CAP && CAP.ssr_allowed === false ? `disabled title="${esc(ssrBlocked())}"` : ""}>Activer</button>` };
    else if (!hubOk) st = { key: "interrompu", label: "Interrompu", lv: "crit", phrase: `Le hub ne reçoit plus rien de ${b.id}.`, todo: "Vérifier la liaison au hub (réseau de la station, hub allumé).", btn: `<a class="btn" href="#reglages/station" data-go-hub>Voir la liaison</a>` };
    else if (chk && !chk.ok) st = { key: was ? "interrompu" : "incomplet", label: was ? "Interrompu" : "À compléter", lv: "warn", phrase: `Le flux de ${b.id} n'est pas encore complet pour le calcul régional.`, todo: (chk.findings || []).join(" ; "), btn: `<button data-open="antenna:${esc(b.id)}">Antenne de ${esc(b.id)}</button>` };
    else if (!gin[0]) st = { key: was ? "interrompu" : "incomplet", label: was ? "Interrompu" : "À compléter", lv: "warn", phrase: gin[1], todo: gin[2], btn: gin[3] || "" };
    else if (!chk) st = { key: "pret", label: "Prêt", lv: "info", phrase: "Vérification du flux reçu par le hub…", btn: "" };
    else st = { key: "service", label: "En service", lv: "good", phrase: `Le hub reçoit le flux de ${b.id} et calcule le SSR régional ; Centipède reste sur ${a.id}.`, btn: "" };
    // Ce que fait la station elle-même (détail seulement).
    const done = [
      [applied, "Même antenne et RINEX quotidien", applied ? `${a ? a.id : "A"} et ${b ? b.id : "B"} groupés, RINEX sur ${b ? b.id : "B"}.` : "Fait par « Activer »."],
      [hubOk && chk && chk.ok, "Flux reçu et complet", !linked ? "Après la liaison au hub." : !hubOk ? "Le hub ne répond pas." : !chk ? "Vérification…" : chk.ok ? "Flux complet pour le calcul régional." : (chk.findings || []).join(" ; ")],
      [gin[0], "Calcul SSR régional du hub (Ginan)", gin[0] ? "En marche pour cette base." : gin[1]],
    ];
    return { a, b, st, pre, done, applied, was };
  }
  // Calcul SSR régional sur le hub : base donnée d'office quand la station déclare le mode SSR ;
  // le hub dit s'il calcule et pourquoi il écarterait la base. Rend [ok, phrase, que faire, bouton].
  function ginanState(b, hubOk) {
    const gn = b && ((((((ST && ST.hubs) || []).find((h) => h.pipeline === b.id) || {}).resources || {}).generations || {}).body || {}).ginan;
    if (!hubOk) return [false, "En attente de la liaison au hub.", "", ""];
    if (!gn) return [false, "Le hub ne dit pas encore s'il utilise ce flux pour le SSR régional.", "Mettre le hub à jour.", ""];
    if (!gn.running) return [false, "Le hub n'a pas encore le calcul SSR régional en marche.", "Demander à l'administrateur du hub de le mettre en marche.", ""];
    if (gn.skipped_reason) return [false, `Le hub écarte cette base du calcul régional : ${gn.skipped_reason}.`, /antenn/i.test(gn.skipped_reason) ? "Indiquer le modèle de l'antenne." : "Voir avec l'administrateur du hub.", /antenn/i.test(gn.skipped_reason) ? `<button data-open="antenna:${esc(b.id)}">Indiquer le modèle de l'antenne</button>` : ""];
    if (!gn.base_enabled) return [false, "La base n'est pas encore donnée au calcul régional.", "Elle le sera dès que le mode SSR est actif : la station le déclare au hub.", ""];
    return [true, "Le hub utilise ce flux pour le SSR régional.", "", ""];
  }
  function ssrPanel(d) {
    const own = d.pipelines.filter((q) => !q.derived);
    if (!own.length) return "";
    const S = ssrState(d), st = S.st;
    // Changements d'état inscrits au journal de la station (Diagnostics › Journaux), seulement
    // si le mode a déjà servi ; « déjà vu en service » est gardé par la station.
    if (S.was || st.key === "service") ssrLog(st);
    const line = ([ok, t, w]) => `<li class="${ok ? "ok" : "todo"}"><span class="mk" aria-hidden="true">${ok ? "✓" : "○"}</span><div><b>${esc(t)}</b><div class="why">${esc(w)}</div></div></li>`;
    const apply = OPEN === "ssrapply" && S.a && S.b ? ssrApplyForm(d, S.a, S.b) : "";
    return `<div class="chain ssr"><h4>SSR régional <span class="etat ${st.key === "service" ? "service live" : st.key}">${st.label}</span></h4>
      <p class="ssrphrase">${esc(st.phrase)}</p>
      ${st.todo ? `<p class="ssrtodo ${st.lv}"><b>Que faire :</b> ${esc(st.todo)}${S.was ? ` · <a href="#agents/journaux" data-evt="ssr">Voir dans Diagnostics</a>` : ""}</p>` : ""}
      ${st.btn && !apply ? `<div class="actions">${st.btn}</div>` : ""}
      ${apply}
      <details class="ssrdetail"><summary>Voir le détail</summary>
        <p class="muted">En mode SSR, la base aide aussi le hub à calculer des corrections valables pour toute une région (SSR) et à connaître sa position au millimètre. Centipède garde son flux.</p>
        <p class="ssrsub"><b>Ce que vous fournissez</b></p><ul class="ssrlist">${S.pre.map(line).join("")}</ul>
        <p class="ssrsub"><b>Ce que la station fait elle-même</b></p><ul class="ssrlist">${S.done.map(line).join("")}</ul></details></div>`;
  }
  // Chaque changement d'état du mode SSR est inscrit au journal de la station, avec la phrase
  // (cause probable) et « Que faire ».
  let SSRLOGGED = null;
  function ssrLog(st) {
    const level = { service: "good", pret: "info", interrompu: "crit", impossible: "crit" }[st.key] || "warn";
    if (SSRLOGGED === level) return;
    SSRLOGGED = level;
    const body = { in_service: level === "good", level, title: st.label, reason: st.phrase || "", cause: st.phrase || "", todo: st.todo || "" };
    fetch("api/settings/ssr-state", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) }).catch(() => {});
  }
  // « Activer » : ce qui va être fait, en quatre puces au plus ; « Changer A et B » replié.
  function ssrApplyForm(d, a, b) {
    const own = d.pipelines.filter((q) => !q.derived && !offIds().has(q.id));
    // B : jamais un UM980 (défaut P(Y)), même à la main.
    const sel = (name, cur, ok) => `<select name="${name}">${own.filter(ok).map((q) => `<option value="${esc(q.id)}" ${q.id === cur ? "selected" : ""}>${esc(q.id)} (${esc(RXNAME[rxKind(q)])})</option>`).join("")}</select>`;
    const hubHost = (q) => { try { return q.hub_link ? new URL(q.hub_link.url).hostname : ""; } catch (e) { return ""; } };
    // Sortie vers le hub : nommée « Hub de RTK Community » (appairage), ou sans nom vers l'hôte du hub.
    const centi = (q) => (q.outputs || []).filter((o) => o.kind === "ntrip" && (o.name ? o.name !== "Hub de RTK Community" : o.host !== hubHost(q)));
    const moving = [...new Set(centi(b).map((o) => o.mountpoint))];
    return `<form class="edit" data-op="model" data-model="ssr"><p style="grid-column:1/-1;margin:0"><b>Ce qui va être fait</b></p>
      <ul class="changes" style="grid-column:1/-1">
        <li><b>${esc(b.id)}</b> (${esc(RXNAME[rxKind(b)])}) → hub et SSR (même antenne que ${esc(a.id)}, RINEX quotidien).</li>
        <li><b>${esc(a.id)}</b> (${esc(RXNAME[rxKind(a)])}) → Centipède${rxKind(a) === "um980" ? ` <span class="warnt">— ${UM980_SHORT}</span>` : ""}</li>
        ${moving.length ? `<li><b>${esc(moving.join(", "))}</b> change de récepteur : du ${esc(b.id)} au ${esc(a.id)}.</li>` : ""}
        <li>Coupure de quelques secondes (la station redémarre une fois).</li></ul>
      <details style="grid-column:1/-1"><summary>Changer A et B</summary><div style="display:flex;gap:12px;flex-wrap:wrap;margin-top:6px"><label>Récepteur pour Centipède (A)${sel("a", a.id, () => true)}</label><label>Récepteur pour le hub et le SSR (B)${sel("b", b.id, (q) => rxKind(q) !== "um980")}</label></div></details>
      <div class="foot" style="grid-column:1/-1"><button type="submit" class="main">Activer</button><button type="button" data-cancel>Annuler</button></div></form>`;
  }
  // Type de récepteur lu dans son nom, son modèle déclaré et son entrée.
  const UM980_MSG = "Centipède refuse l'UM980 dans son VBS : cette base ne servira qu'en RTK direct. Un UM982 est conseillé pour A.";
  const UM980_SHORT = "refusé par le VBS de Centipède (RTK direct seulement)";
  const RXNAME = { x5: "mosaic-X5", um982: "UM982", um980: "UM980", x20p: "X20P", f9p: "ZED-F9P", autre: "récepteur" };
  function rxKind(q) {
    const kind = (t) => /mosaic|septentrio|\bx5\b|sbf/.test(t) ? "x5" : /um982/.test(t) ? "um982" : /um980/.test(t) ? "um980" : /x20p/.test(t) ? "x20p" : /f9p|u-?blox|zed/.test(t) ? "f9p" : "autre";
    // Modèle déclaré et nom d'abord ; l'entrée seulement ensuite, jamais un secours (« récepteur
    // de la chaîne … » nomme un autre récepteur).
    const own = kind([(q.station || {}).receiver, q.id].join(" ").toLowerCase());
    if (own !== "autre") return own;
    return kind((q.inputs || []).filter((i) => i.kind !== "chain" && !/^récepteur de la chaîne/.test(i.label || "")).map((i) => i.label).join(" ").toLowerCase());
  }
  // Rôles du mode base SSR parmi les récepteurs branchés.
  function ssrRoles(present) {
    const by = (order, not) => order.map((k) => present.find((q) => rxKind(q) === k && q !== not)).find(Boolean) || null;
    const b = by(["x5", "um982", "autre", "f9p"], null);
    const a = by(["um982", "um980", "autre", "f9p"], b);
    const why = b ? "" : present.length ? "Aucun récepteur utilisable pour le SSR : un UM980 a le défaut P(Y) et un X20P n'est pas retenu ; il faut un mosaic-X5 (ou un UM982)." : "Aucun récepteur branché.";
    return { a, b, why };
  }
  window.RtkcSSR = { rxKind, ssrRoles };
  function models(d) {
    const own = d.pipelines.filter((q) => !q.derived);
    const first = own[0];
    const master = d.edition === "master";
    const sel = (name, cur) => `<select name="${name}">${own.map((q) => `<option value="${esc(q.id)}" ${q.id === cur ? "selected" : ""}>${esc(q.id)} — ${esc(q.inputs.map((i) => i.label).join(", "))}</option>`).join("")}</select>`;
    const FORM = {
      tr: ["temps_reel", "Récepteur principal (A)", "Second récepteur (B), même antenne", "A et B reçoivent le même groupe d'antenne ; B complète les constellations que A n'émet pas et prend le relais si A se tait. Tous les casters de A reçoivent ce flux. B garde ses propres casters et enregistrements."],
      ssr: ["ssr", "Récepteur pour Centipède (A, UM982)", "Récepteur pour le SSR et le hub (B, mosaic-X5)", "Même groupe d'antenne, RINEX quotidien à 1 s sur B. Centipède passe en premier : pendant la maintenance de A (firmware…), B tient Centipède ; pendant les essais sur B, Centipède ne bouge pas (bouton « Secours » d'un récepteur pour faire autrement). Ensuite : « Déplacer » le caster Centipède sur A (présenté en ADVNULLANTENNA) et le caster du hub sur B (antenne réelle) ; l'antenne et son centre de phase se déclarent sur les deux récepteurs.", true],
    };
    // Modèle appliqué aujourd'hui, lu dans la configuration réelle (retour du propriétaire, 11/11).
    const off = offIds(), present = own.filter((q) => !off.has(q.id)), absent = own.filter((q) => off.has(q.id));
    const grouped = own.filter((q) => q.station && q.station.antenna_group && own.some((r) => r !== q && r.station && r.station.antenna_group === q.station.antenna_group));
    const chained = own.some((q) => (q.complete || []).length || (q.secours || []).length);
    const ssrB = grouped.find((q) => (q.hub || q.hub_link) && (q.outputs || []).some((o) => o.kind === "rinex"));
    // Plusieurs récepteurs sans antenne commune ni secours : des bases indépendantes.
    const current = present.length < 2 ? "un" : ssrB ? "ssr" : chained ? "tr" : grouped.length >= 2 ? "ssr-partiel" : "multi";
    const badge = (key) => current === key ? '<span class="etat relie">Modèle actuel</span>'
      : key === "ssr" && current === "ssr-partiel" ? `<span class="etat incomplet">Appliqué partiellement</span>`
      : key === "un" && current === "ssr-partiel" ? '<span class="etat">Non appliqué</span>' : '<span class="etat">Non appliqué</span>';
    const need2 = (key) => key !== "un" && present.length < 2 ? `disabled title="${esc(`Il faut deux récepteurs branchés${absent.length ? ` (absent : ${absent.map((q) => q.id).join(", ")})` : ""}`)}"` : "";
    const card = (key, title, what, rcv, act) => `<div class="model${current === key ? " now" : ""}"><div class="mh"><b>${title}</b>${badge(key)}</div>${schema(key)}<p>${what.split(/(?<=\.) /)[0]}</p><details class="plus"><summary>En savoir plus</summary><p>${what.split(/(?<=\.) /).slice(1).join(" ")}</p><p class="rcvs"><b>Récepteurs conseillés</b> : ${rcv}</p></details><div class="actions">${act.replace(/data-open="model:(\w+)"/, (m, k) => `${m} ${need2(k)}`)}</div>
      ${OPEN === "model:" + key && FORM[key] ? (own.length < 2 ? `<p class="msg">Branchez le second récepteur sur la même antenne (séparateur) : il est reconnu tout seul, puis revenez ici.</p>` : `<form class="edit" data-op="model" data-model="${FORM[key][0]}">
        <label>${FORM[key][1]}${sel("a", own[0].id)}</label><label>${FORM[key][2]}${sel("b", own[1].id)}</label>

        <div class="foot" style="grid-column:1/-1"><small>${FORM[key][3]}</small></div>
        ${foot("Mettre en place")}</form>`) : ""}
</div>`;
    const cards = [
      card("un", "Un seul récepteur", "La base simple : un récepteur, de un à trois casters (Centipède, hub, autre) en temps réel.",
        "<b>UM982</b> conseillé (pas de P(Y) : convient au VBS Centipède) ; <b>mosaic-X5</b> en référence ; UM980 complet mais défaut P(Y) bloquant pour le VBS ; F9P en RTK direct seulement ; X20P déconseillé pour une nouvelle base.",
        first && present.length < 2 ? `<button data-open="caster:${esc(first.id)}:new">Ajouter un caster</button>` : ""),
      card("multi", "Plusieurs bases indépendantes", "Chaque récepteur est une base à part, avec ses propres casters ; aucun ne complète ni ne relaie un autre. Utile pour comparer des récepteurs ou servir plusieurs antennes.",
        "N'importe quels récepteurs ; une antenne chacun, ou un séparateur s'ils partagent l'antenne.", ""),
      card("ssr", "Base expérimentale SSR", "Une antenne calibrée IGS (VSP6037L…), deux récepteurs : A alimente Centipède (antenne présentée en ADVNULLANTENNA, l'antenne « nulle » que demande Centipède) et n'est jamais touché ; B alimente le hub et le SSR (antenne réelle, PPP, levé absolu, RINEX 24 h) et sert aux essais. Centipède passe en premier : pendant la maintenance de A, B le tient ; pendant les essais sur B, Centipède ne bouge pas.",
        "A <b>UM982</b> (VBS Centipède, pas de P(Y)), B <b>mosaic-X5</b> (SBF, RINEX, L5, biais de code propres pour le hub et Ginan) ; séparateur passif 2 voies.",
        current === "ssr" ? "" : `<a class="btn" href="#reglages/config" data-go-ssr>Voir la carte « SSR régional »</a>`),
      card("tr", "Correction en temps réel, deux récepteurs", "Deux récepteurs sur la même antenne (séparateur) : le second complète les constellations manquantes et prend le relais si le premier se tait ; un ou plusieurs casters reçoivent un seul flux corrigé.",
        "<b>UM982 + mosaic-X5</b> (paire conseillée) ; UM980 + mosaic-X5 hors VBS ; X20P en second avis seulement. Séparateur : passif 2 voies ; le récepteur sur RF1 alimente l'antenne et doit rester en marche.",
        `<button class="main" data-open="model:tr">Mettre en place</button>`),
    ];
    if (master) cards.push(card("ref", "Site de référence, jusqu'à quatre récepteurs", "A vers Centipède, B vers le hub, Ginan et le RINEX, C en secours ou second avis, D sur une seconde antenne à 1–5 m pour voir un déplacement au millimètre.",
      "A <b>UM982</b>, B <b>mosaic-X5</b>, C UM982 ou X20P (second avis), D UM982 ; séparateur 1→4 (ArduSimple) ou TW164/TW165 (alimentation par n'importe quel récepteur).",
      `<small style="color:var(--muted)">Boutons de chaque récepteur : Secours, Compléter les constellations, Déplacer ; enregistrement RINEX sur B.</small>`));
    // UM980 présent : la mise en garde de Centipède, visible sur la carte « Un seul récepteur ».
    if (present.some((q) => rxKind(q) === "um980")) cards[0] = cards[0].replace('</p><details class="plus">', ` <span class="warnt">${UM980_MSG}</span></p><details class="plus">`);
    // Modèle actuel en tête ; la confirmation du modèle SSR est la même que celle de la carte SSR.
    const order = ["un", "multi", "ssr", "tr", "ref"], cur = current === "ssr-partiel" ? "ssr" : current;
    const sorted = cards.map((c, i) => [order[i], c]).sort((x, y) => (y[0] === cur) - (x[0] === cur)).map((x) => x[1]);
    // Le modèle actuel est ouvert ; les autres sont repliés (une ligne chacun).
    const folded = sorted.map((c, i) => i === 0 ? c : `<details class="modelfold"><summary>${(c.match(/<div class="mh"><b>(.*?)<\/b>/) || [])[1] || ""} ${badge("x")}</summary>${c}</details>`);
    return `<div class="chain" data-sub="config"><h4>Configuration du site <small>${present.length} récepteur${present.length > 1 ? "s" : ""} branché${present.length > 1 ? "s" : ""}${absent.length ? ` · absent : ${esc(absent.map((q) => q.id).join(", "))}` : ""}</small></h4><div class="models">${folded.join("")}</div></div>`;
  }

  // Qui alimente quoi : chaque sortie et le récepteur qui l'alimente, secours et complément.
  function feeds(d) {
    if (d.pipelines.length < 2) return "";
    const lbl = (o) => o.kind === "ntrip" ? `${o.name ? o.name + " · " : ""}${o.host}/${o.mountpoint}` : o.label;
    const rows = d.pipelines.flatMap((p) => p.outputs.map((o) => `<tr><td>${esc(lbl(o))}</td><td><b>${esc(p.id)}</b></td><td>${esc((p.secours || []).join(", ") || "—")}</td><td>${esc((p.complete || []).join(", ") || "—")}</td></tr>`)).join("");
    return `<details class="chain" data-sub="station"><summary><b>Vue d'ensemble : qui alimente quoi</b></summary><table><tr><th>Sortie</th><th>Récepteur</th><th>Secours</th><th>Complément</th></tr>${rows || '<tr><td colspan="4" style="color:var(--muted)">Aucune sortie.</td></tr>'}</table></details>`;
  }

  function nameForm(d) {
    return `<form class="edit" data-op="station_name"><label>Nom de la station<input name="name" maxlength="64" value="${esc(d.station.name)}" required></label><label>Sous-titre affiché en haut des pages<input name="tagline" maxlength="80" value="${esc(d.station.tagline || "")}" placeholder="La Source Ntrip de Centipède RTK"></label>${foot("Enregistrer")}</form>`;
  }

  function chain(d, p) {
    const full = d.max_outputs !== null && p.outputs.filter((o) => o.kind === "ntrip").length >= d.max_outputs;
    const kindLabel = (o) => o.kind === "ntrip" ? esc(o.name || "caster") : o.kind === "tcp_server" ? "serveur TCP" : o.kind === "ntrip_caster" ? "caster local" : o.kind === "serial" ? "port série" : o.kind === "rinex" ? `RINEX ${esc(o.version)}` : "RTCM brut";
    const detail = (o) => o.kind === "ntrip" ? `${esc(o.host)}:${esc(o.port)}/${esc(o.mountpoint)}${o.antenna === "null" ? " · annoncée : ADVNULLANTENNA" : ` · annoncée : ${esc((p.station || {}).antenna || "celle du récepteur")}`}${o.tls ? " · TLS" : ""} · v${esc(o.version)}${o.user ? ` · ${esc(o.user)}` : ""}${o.has_password ? "" : ' · <span class="err">sans mot de passe</span>'}${(o.keep_types || []).length ? ` · seulement ${esc(o.keep_types.join(", "))}` : ""}${(o.drop_types || []).length ? ` · sans ${esc(o.drop_types.join(", "))}` : ""}`
      : o.kind === "rinex" ? `${o.period === "daily" ? "quotidien" : "horaire"} · ${o.interval_s > 0 ? esc(o.interval_s) + " s" : "tout"}${o.hatanaka ? " · Hatanaka" : ""}${o.gzip ? " · gzip" : ""} · ${esc(o.marker || "")} ${esc(o.dir)} · ${esc(o.keep_days)} j${o.push ? ` · envoi vers ${esc(o.push)}` : ""}`
      : o.kind === "file" ? `horaire · ${esc(o.dir)} · ${esc(o.keep_days)} j`
      : o.kind === "ntrip_caster" ? `${esc(o.listen)}/${esc(o.mountpoint)}${o.user ? ` · ${esc(o.user)}` : " · sans mot de passe"} · ${esc(o.max_clients)} rovers au plus`
      : o.kind === "tcp_server" ? `${esc(o.listen)} · ${esc(o.max_clients)} clients au plus`
      : o.kind === "serial" ? `${esc(o.device)} · ${esc(o.baud)} bauds` : esc(o.label);
    const editKey = (o) => o.kind === "ntrip" ? `caster:${p.id}:${o.index}` : (o.kind === "rinex" || o.kind === "file") ? `recording:${p.id}:${o.index}` : ["ntrip_caster", "tcp_server", "serial"].includes(o.kind) ? `local:${p.id}:${o.index}` : null;
    // Sorties : liste compacte (nom, destination, état) ; les actions dans le menu « ⋯ » de la ligne.
    const live = (o) => { const sp = ((ST && ST.pipelines) || []).find((q) => q.id === p.id); const so = sp && (sp.outputs || [])[o.index]; return so ? so.state : null; };
    const LIVE = { connected: ["ok", "relié"], listening: ["ok", "à l'écoute"], writing: ["ok", "en écriture"], waiting_data: ["warn", "attend des données"], connecting: ["warn", "connexion"], retry: ["warn", "nouvel essai"], conflict: ["warn", "point de montage occupé"], auth_refused: ["err", "mot de passe refusé"], not_found: ["err", "point de montage inconnu"], error: ["err", "erreur"], disabled: ["", "suspendue"] };
    const rows = p.outputs.map((o) => { const st = o.enabled === false ? "disabled" : live(o); const [lv, lt] = LIVE[st] || ["", st || "—"]; return `<tr>
      <td><b>${kindLabel(o)}</b></td>
      <td>${detail(o)}</td>
      <td>${st === "disabled" || (p.enabled === false && st !== null) ? (o.enabled === false
        ? `<span class="lv warn">suspendue</span> <small class="muted">mise en pause ici</small> <button data-open="out_toggle:${esc(p.id)}:${o.index}">Reprendre</button>`
        : `<span class="lv warn">suspendue</span> <small class="muted">le récepteur est suspendu</small> <button data-open="pipe_toggle:${esc(p.id)}">Reprendre le récepteur</button>`)
        : `<span class="lv ${lv}">${esc(lt)}</span>`}</td>
      <td class="acts"><details class="more"><summary aria-label="Actions sur cette sortie" title="Actions">⋯</summary><div class="menu">${editKey(o) ? `<button data-open="${editKey(o)}">Modifier</button>` : ""}${d.pipelines.length > 1 ? `<button data-open="move:${esc(p.id)}:${o.index}" title="Faire alimenter cette sortie par un autre récepteur">Déplacer</button>` : ""}<button data-open="out_toggle:${esc(p.id)}:${o.index}">${o.enabled === false ? "Reprendre" : "Suspendre"}</button><button class="danger" data-open="caster_remove:${esc(p.id)}:${o.index}">Retirer</button></div></details></td>
    </tr>${OPEN === `move:${p.id}:${o.index}` ? `<tr><td colspan="4">${moveForm(d, p, o)}</td></tr>` : ""}${OPEN === `out_toggle:${p.id}:${o.index}` ? `<tr><td colspan="4">${toggleForm("output_enable", p, o)}</td></tr>` : ""}${OPEN === `caster:${p.id}:${o.index}` ? `<tr><td colspan="4">${casterForm(p, o)}</td></tr>` : ""}${OPEN === `recording:${p.id}:${o.index}` ? `<tr><td colspan="4">${recordingForm(p, o)}</td></tr>` : ""}${OPEN === `local:${p.id}:${o.index}` ? `<tr><td colspan="4">${localForm(p, o)}</td></tr>` : ""}${OPEN === `caster_remove:${p.id}:${o.index}` ? `<tr><td colspan="4">${removeForm("caster_remove", p, o)}</td></tr>` : ""}`; }).join("");
    const st = p.station || {};
    const port = p.inputs.map((i) => `<span title="${esc(i.label)}">${esc(shortPort(i.label))}</span>`).join(" · ");
    // La liaison est celle de la Station (Réglages › Station › Hub) ; ici, ce qu'elle donne à ce récepteur.
    const hb = hubBase(p);
    const hl = hubLive(p);
    const hubLine = p.hub_link ? `<p class="hubline"><span class="lv ${hl.lv}" title="${esc(hl.text)}">●</span> ${hb ? `Base <b data-no-i18n>${esc(hb)}</b> sur le hub` : "Base sur le hub"} · ${esc(hl.text)} · <a href="#reglages/station" data-go-hub>Station › Hub</a></p>` : `<p class="muted">Ce récepteur n'est pas suivi par le hub · <a href="#reglages/station" data-go-hub>Station › Hub</a></p>`;
    return `<div data-sub="${esc(p.id)}">
      <p class="intro">Les réglages de ce récepteur : où ses corrections partent, sa position et son antenne, son port.</p>
      <div class="chain"><h4>Sorties <small>${p.outputs.length} sortie(s)</small></h4>
      <table class="outs"><tr><th>Sortie</th><th>Destination</th><th>État</th><th></th></tr>${rows || '<tr><td colspan="4" style="color:var(--muted)">Aucune sortie : ce récepteur n\'est diffusé nulle part.</td></tr>'}</table>
      <div class="actions"><button class="main" data-open="addout:${esc(p.id)}">Ajouter une sortie</button></div>
      ${OPEN === `addout:${p.id}` ? `<div class="edit addout"><p style="margin:0 0 6px;grid-column:1/-1">Quelle sortie ?</p><div class="actions" style="grid-column:1/-1"><button data-open="caster:${esc(p.id)}:new" ${full ? "disabled" : ""} title="${full ? "Trois casters au plus par récepteur dans cette édition" : ""}">Caster NTRIP (Centipède, hub…)</button><button data-open="recording:${esc(p.id)}:new">Enregistrement RINEX ou RTCM</button><button data-open="local:${esc(p.id)}:new">Sortie locale (caster local, TCP, série)</button><button type="button" data-cancel>Annuler</button></div></div>` : ""}
      ${OPEN === `caster:${p.id}:new` ? casterForm(p, null) : ""}
      ${OPEN === `recording:${p.id}:new` ? recordingForm(p, null) : ""}
      ${OPEN === `local:${p.id}:new` ? localForm(p, null) : ""}</div>
      <div class="chain"><h4>Position et antenne</h4>
      ${rxKind(p) === "um980" ? `<p class="warnt">${UM980_MSG}</p>` : ""}
      ${posBlock(p, st)}
      ${hubLine}
      <div class="actions"><button data-open="position:${esc(p.id)}">${st.has_position ? "Changer la position" : "Déclarer la position"}</button><button data-open="antenna:${esc(p.id)}">Antenne</button>${d.pipelines.length > 1 && !p.derived ? `<button data-open="monitor:${esc(p.id)}">Contrôle de position${p.monitor ? ` (${esc(p.monitor)})` : ""}</button>` : ""}</div>
      ${OPEN === `antenna:${p.id}` ? antennaForm(p) : ""}
      ${OPEN === `position:${p.id}` ? `<div class="posedit" data-pos="${esc(p.id)}"></div>` : ""}
      ${OPEN === `monitor:${p.id}` ? monitorForm(d, p) : ""}</div>
      <div class="chain"><h4>Récepteur${p.enabled === false ? ' <small class="muted">— suspendu</small>' : ""}${p.derived ? ' <small>— point de montage expérimental</small>' : ""}</h4>
      <p>Port : ${port || "—"}${st.antenna_group ? ` · groupe d'antenne ${esc(st.antenna_group)}` : ""}${(p.complete || []).length ? ` · complété par ${esc(p.complete.join(", "))}` : ""}${(p.secours || []).length ? ` · secours ${esc(p.secours.join(", "))}` : ""}</p>
      <p class="muted">Suspendre ou retirer ce récepteur : <a href="#systeme/recepteur" data-go-rcv>Système › Récepteurs</a>.</p></div>
    </div>`;
  }

  // Système › Récepteurs : la gestion du matériel. Une ligne par récepteur, « Autres actions… »
  // neutre et replié ; le rouge seulement dans la confirmation, qui dit ce qui va s'arrêter.
  function rcvList(d) {
    const live = (id) => ((ST && ST.pipelines) || []).find((q) => q.id === id);
    const stops = (p) => {
      const o = p.outputs || [];
      const parts = [];
      const centi = o.filter((x) => x.kind === "ntrip" && x.name !== "Hub de RTK Community").map((x) => x.mountpoint);
      if (centi.length) parts.push(`casters ${[...new Set(centi)].join(", ")}`);
      if (o.some((x) => x.kind === "rinex")) parts.push("enregistrement RINEX");
      if (p.hub_link || o.some((x) => x.name === "Hub de RTK Community")) parts.push("base sur le hub");
      if (o.some((x) => ["ntrip_caster", "tcp_server", "serial"].includes(x.kind))) parts.push("sorties locales");
      return parts.length ? parts.join(", ") : "aucune sortie";
    };
    const rows = d.pipelines.filter((p) => !p.derived).map((p) => {
      const q = live(p.id), off = q && window.RtkcUI.unplugged(q);
      const state = p.enabled === false ? "suspendu" : off ? "débranché" : "en service";
      const conf = OPEN === `pipe_toggle:${p.id}` ? `<div class="danger-confirm">${p.enabled === false ? toggleForm("pipeline_enable", p, null) : toggleForm("pipeline_enable", p, null).replace("</div>", ` S'arrête : ${esc(stops(p))}.</div>`)}</div>`
        : OPEN === `receiver_remove:${p.id}` ? `<div class="danger-confirm">${removeForm("receiver_remove", p, null).replace("</div>", ` S'arrête : ${esc(stops(p))}.</div>`)}</div>` : "";
      return `<tr><td><b>${esc(p.id)}</b></td><td>${esc((p.inputs || []).map((i) => i.label).join(", "))}</td><td>${esc(state)}</td>
        <td class="acts"><details class="more2"><summary>Autres actions…</summary><div class="menu2"><button type="button" class="neutral" data-open="pipe_toggle:${esc(p.id)}">${p.enabled === false ? "Reprendre ce récepteur" : "Suspendre ce récepteur"}</button><button type="button" class="neutral" data-open="receiver_remove:${esc(p.id)}" ${d.pipelines.length < 2 ? "disabled" : ""} title="${d.pipelines.length < 2 ? "Le dernier récepteur ne se retire pas" : ""}">Retirer ce récepteur</button></div></details></td></tr>
        ${conf ? `<tr><td colspan="4">${conf}</td></tr>` : ""}`;
    }).join("");
    return `<h3>Récepteurs de la station</h3><p class="intro">Le matériel : les récepteurs de la station, les appareils branchés, l'ajout d'un récepteur, sa suspension ou son retrait.</p>${RESTARTING ? `<div class="msg ok">${esc(MSG && MSG.text || "Changement enregistré.")} La station redémarre, la page revient toute seule.</div>` : MSG && OPEN === null && RCVACT ? `<div class="msg ${MSG.err ? "err" : "ok"}">${esc(MSG.text)}</div>` : ""}
      <table class="rcvl"><tr><th>Récepteur</th><th>Entrée</th><th>État</th><th></th></tr>${rows}</table>
      <div class="actions"><button data-open="receiver_add">Ajouter un récepteur</button><button data-open="neighbor">Ajouter une base voisine</button><small class="muted">${d.max_outputs !== null ? `Jusqu'à ${esc(d.max_outputs)} casters par récepteur, plus les sorties locales et les enregistrements.` : "Autant de sorties que nécessaire (Master)."}</small></div>
      ${OPEN === "receiver_add" ? receiverForm(d) : ""}${OPEN === "neighbor" ? neighborForm() : ""}
      ${usbDevices(d)}`;
  }
  // Système › Sauvegardes : les copies de station.toml (faites avant chaque changement) et
  // l'historique ; les 3 dernières, libellées par le changement qui les a faites ; « Remettre »
  // dans un menu discret, la confirmation montre les différences.
  let DIFF = {};
  async function loadDiff(name) {
    if (DIFF[name]) return;
    DIFF[name] = { loading: true };
    try { const r = await fetch(`api/settings/copy-diff?name=${encodeURIComponent(name)}`, { cache: "no-store" }); const j = await r.json().catch(() => ({})); DIFF[name] = r.ok ? { lines: j.lines || [] } : { err: j.error || `refus (${r.status})` }; }
    catch (e) { DIFF[name] = { err: "station injoignable" }; }
    drawExt();
  }
  function saveList(d) {
    const journal = d.journal || [];
    const label = (x) => { const j = journal.find((l) => l.backup === x.name); return j ? `avant « ${j.what} »` : "copie de la configuration"; };
    const when = (x) => x.modified_utc ? new Date(x.modified_utc).toLocaleString("fr", { day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit" }) : "";
    const copies = (d.copies || []).slice().sort((a, b) => String(b.modified_utc).localeCompare(String(a.modified_utc)));
    const row = (x) => {
      const open = OPEN === `restore:${x.name}`;
      if (open) loadDiff(x.name);
      const df = DIFF[x.name] || {};
      const diff = open ? (df.loading ? '<p class="muted">Lecture des différences…</p>' : df.err ? `<p class="msg err">${esc(df.err)}</p>` : (df.lines || []).length ? `<pre class="diff">${df.lines.slice(0, 60).map((l) => `<span class="${l.k === "+" ? "add" : "del"}">${esc(l.k)} ${esc(l.l)}</span>`).join("\n")}</pre>` : '<p class="muted">Aucune différence avec la configuration du moment.</p>') : "";
      return `<tr><td>${esc(label(x))}<div class="sub">${esc(when(x))}</div></td><td class="acts"><details class="more2"><summary>Autres actions…</summary><div class="menu2"><button type="button" class="neutral" data-open="restore:${esc(x.name)}">Remettre cette copie</button></div></details></td></tr>
        ${open ? `<tr><td colspan="2"><div class="danger-confirm">${confirmForm("config_restore", `Remettre la configuration ${esc(label(x))} (${esc(when(x))}) ? Ce qui changera (« - » part, « + » revient) :`, "Remettre cette copie", true, `data-name="${esc(x.name)}"`)}${diff}</div></td></tr>` : ""}`;
    };
    const first = copies.slice(0, 3).map(row).join(""), rest = copies.slice(3).map(row).join("");
    const j = journal.slice().reverse().slice(0, 20).map((l) => `<li><time>${esc(new Date(l.at_utc).toLocaleString("fr"))}</time> — ${esc(l.what)}</li>`).join("");
    return `<h3>Sauvegardes</h3><p class="intro">Les copies de la configuration, faites avant chaque changement, et comment revenir en arrière.</p>
      ${MSG && OPEN === null && RCVACT ? `<div class="msg ${MSG.err ? "err" : "ok"}">${esc(MSG.text)}</div>` : ""}
      ${copies.length ? `<table class="rcvl">${first}</table>${rest ? `<details><summary>Voir tout (${copies.length} copies)</summary><table class="rcvl">${rest}</table></details>` : ""}` : window.RtkcUI.vide("Aucune copie pour l'instant : la première sera faite au premier changement.", "fichier")}
      ${j ? `<details><summary>Historique des changements</summary><ul class="journal">${j}</ul></details>` : ""}`;
  }
  function drawExt() {
    for (const [id, f] of [["rcvlist", rcvList], ["savelist", saveList]]) {
      const box = document.getElementById(id);
      if (!box || !DATA) continue;
      box.innerHTML = f(DATA);
      box.querySelectorAll("[data-open]").forEach((b) => b.onclick = () => { OPEN = OPEN === b.dataset.open ? null : b.dataset.open; MSG = null; render(); });
      box.querySelectorAll("[data-cancel]").forEach((b) => b.onclick = () => { OPEN = null; render(); });
      box.querySelectorAll("form.edit").forEach((f2) => f2.onsubmit = (ev) => { RCVACT = true; submit(ev, f2); });
    }
  }
  const drawRcvList = drawExt;
  let RCVACT = false;

  // Position et antenne (retour du propriétaire, 11/11) : coordonnées à l'utilisateur connecté,
  // origine en clair (bouton pour l'indiquer), position calculée par le hub et écart s'ils sont
  // connus ; sans connexion, le dire plutôt que de ne rien montrer.
  function posBlock(p, st) {
    const pos = POS && (POS.pipelines || []).find((x) => x.id === p.id);
    const fmt = (v, n) => Number(v).toLocaleString("fr", { minimumFractionDigits: n, maximumFractionDigits: n });
    const rows = [];
    if (!st.has_position) rows.push(["Position", "aucune position déclarée : celle du récepteur est relayée telle quelle"]);
    else if (POS && POS.precise && pos && pos.llh) rows.push(["Position", `<span data-no-i18n>${fmt(pos.llh[0], 7)}°, ${fmt(pos.llh[1], 7)}°, ${fmt(pos.llh[2], 3)} m</span>${st.frame ? ` <small class="muted">${esc(st.frame)}</small>` : ""}`]);
    else rows.push(["Position", `déclarée${st.frame ? ` (${esc(st.frame)})` : ""} · <small class="muted">connectez-vous pour voir les coordonnées</small>`]);
    if (st.has_position) rows.push(["Origine", st.origin ? esc(st.origin) : `<span class="warnt">à préciser</span> <button data-open="position:${esc(p.id)}">Indiquer l'origine (rapport IGN…)</button>`]);
    const hub = pos && pos.hub, m = hub && (hub.methods || [])[0];
    if (m && m.offset_enu_mm) {
      const [e, n, u] = m.offset_enu_mm, h = Math.hypot(e, n);
      const lv = h < 10 && Math.abs(u) < 20 ? "ok" : h < 30 ? "warn" : "err";
      rows.push(["Calcul du hub", `${esc(m.label)} · écart <span class="lv ${lv}" data-no-i18n>${fmt(h, 0)} mm</span> en plan, <span data-no-i18n>${fmt(u, 0)} mm</span> en hauteur${POS.precise && m.llh ? ` · <small class="muted" data-no-i18n>${fmt(m.llh[0], 7)}°, ${fmt(m.llh[1], 7)}°, ${fmt(m.llh[2], 3)} m</small>` : ""}`]);
    } else if (p.hub_link) rows.push(["Calcul du hub", '<span class="muted">pas encore de position calculée par le hub</span>']);
    rows.push(["Antenne", st.antenna ? `${esc(st.antenna)}${st.antenna_height_m ? `, hauteur ${esc(st.antenna_height_m)} m` : ""}${st.antenna === "ADVNULLANTENNA" ? ' <small class="muted">(antenne « nulle » demandée par Centipède : le modèle réel n\'est pas transmis ; le déclarer pour le hub)</small>' : ""}` : "non déclarée"]);
    if (st.station_id !== null && st.station_id !== undefined) rows.push(["Identifiant de station", `${esc(st.station_id)} <small class="muted">(numéro de la base dans les messages de position envoyés aux rovers, de 0 à 4095)</small>`]);
    return `<dl class="posdl">${rows.map(([k, v]) => `<dt>${k}</dt><dd>${v}</dd>`).join("")}</dl>`;
  }

  // Station › Hub : un seul endroit pour la liaison au Hub de RTK Community (points 12, 12 bis, 12 ter).
  // Chaque récepteur suivi est une base du hub. « Relier la station au hub » fait une seule
  // demande pour tous les récepteurs cochés : un seul code à comparer, le hub crée une base par
  // récepteur (nom repris de la station) et génère ses identifiants de source ; la station se
  // règle seule puis redémarre une fois. Le hub est cherché sur le réseau local ; à défaut,
  // l'utilisateur donne son adresse IP ou son nom, jamais le port.
  const PKEY = "rtkc.pairing.queue";
  const pq = { get() { try { return JSON.parse(localStorage.getItem(PKEY) || "null"); } catch (e) { return null; } }, set(v) { try { if (v) localStorage.setItem(PKEY, JSON.stringify(v)); else localStorage.removeItem(PKEY); } catch (e) { /* ignoré */ } } };
  let PAIR = { q: pq.get(), step: null, running: false, ask: null, disc: null };
  const DECIDED = { admin: "validée par l'administrateur", auto: "validée automatiquement" };
  function pairState() {
    const q = PAIR.q, st = PAIR.step || {};
    if (!q) return "";
    const n = q.ids.length;
    const who = n > 1 ? `${n} récepteurs : ${q.ids.join(", ")}` : `Récepteur ${q.ids[0]}`;
    const hub = q.hub ? `${q.hub} · ${q.url}` : q.url;
    if (q.done) return `<div class="pairbtn ok" role="status"><span class="ico" aria-hidden="true">✓</span><div><b>Relié au hub</b><small>${esc(hub)} · ${esc(who)} · ${esc(new Date(q.done).toLocaleString("fr"))}${q.decided ? ` · ${esc(DECIDED[q.decided] || "")}` : ""}</small></div><button type="button" data-pair-close>Fermer</button></div>`;
    if (st.err) return `<div class="pairbtn err" role="alert"><span class="ico" aria-hidden="true">✕</span><div><b>${esc(st.title || "Appairage refusé")}</b><small>${esc(st.err)}</small><small class="muted">${esc(hub ? `Hub ${hub} · ${who}` : who)}</small>${st.detail ? `<details class="tech"><summary>Détail technique</summary><code data-no-i18n>${esc(st.detail)}</code></details>` : ""}</div><button type="button" data-pair-retry>Réessayer</button><button type="button" data-pair-addr>Changer l'adresse</button><button type="button" data-pair-cancel>Abandonner</button></div>`;
    return `<div class="pairbtn halo" role="status" aria-live="polite"><span class="ico" aria-hidden="true">⟳</span><div><b>${esc(who)}</b><small>${esc(st.text || "recherche du hub et vérification de son adresse…")}</small>${st.code ? `<span class="code" data-no-i18n>${esc(st.code)}</span> <button type="button" data-pair-copy="${esc(st.code)}">Copier le code</button> <small data-pair-copied></small><small>${n > 1 ? "Un seul code pour tous les récepteurs : le comparer avec celui affiché sur le hub." : "Code à comparer avec celui affiché sur le hub."}</small>` : ""}</div><button type="button" data-pair-cancel>Annuler</button></div>`;
  }
  function toast(text) {
    const t = document.createElement("div"); t.className = "pairtoast"; t.setAttribute("role", "status"); t.textContent = text;
    document.body.appendChild(t); setTimeout(() => t.remove(), 6000);
  }
  async function pairPost(path, body) {
    const r = await fetch("api/pairing/" + path, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body || {}) });
    const j = await r.json().catch(() => ({}));
    if (!r.ok) { const e = new Error(j.error || `refus (${r.status})`); e.code = j.code; e.detail = j.detail; throw e; }
    return j;
  }
  // Redessiné seulement si le contenu change : l'interrogation du hub toutes les 3 s effaçait la
  // sélection du code, impossible à copier (retours du propriétaire du 30/11/2026, point 10).
  function pairDraw() {
    const box = root() && root().querySelector("#pairbox"); if (!box) return;
    const h = pairState(); if (box.dataset.drawn === h) return;
    box.innerHTML = h; box.dataset.drawn = h; wirePair(box);
  }
  // Copie du code : presse-papiers en HTTPS ; en HTTP (page de la station sur le réseau local),
  // l'API est refusée par le navigateur : repli par sélection et execCommand, sinon le code reste
  // sélectionné pour Ctrl+C.
  async function copyCode(code, note) {
    try {
      if (window.isSecureContext && navigator.clipboard) { await navigator.clipboard.writeText(code); note.textContent = "Code copié."; return; }
    } catch (e) { /* repli ci-dessous */ }
    const t = document.createElement("textarea");
    t.value = code; t.setAttribute("readonly", ""); t.style.position = "fixed"; t.style.opacity = "0";
    document.body.appendChild(t); t.select();
    let ok = false; try { ok = document.execCommand("copy"); } catch (e) { ok = false; }
    t.remove();
    note.textContent = ok ? "Code copié." : "Copie automatique impossible : sélectionnez le code puis Ctrl+C.";
  }
  async function pairRun() {
    if (PAIR.running || !PAIR.q || PAIR.q.done) return;
    const q = PAIR.q;
    // Adresse inconnue (file ancienne, rien de saisi) : la demander, sans erreur.
    const a = window.RtkcUI.hubAddress(q.url);
    if (!a.url) { askAddress(q.ids, q.url ? a.err : null); return; }
    q.url = a.url;
    PAIR.running = true;
    try {
      // Une file d'avant (un récepteur à la fois) reprend avec ceux qui restent.
      const ids = q.ids.slice(q.i || 0);
      PAIR.step = { text: "recherche du hub et vérification de son adresse…" }; pairDraw();
      let v;
      const body = { url: q.url, pipelines: ids, replace: false };
      try { v = await pairPost("start", body); }
      catch (e) {
        if (e.code === "pairing_exists") { await pairPost("cancel").catch(() => {}); v = await pairPost("start", body); }
        else throw e;
      }
      q.url = v.url || q.url; q.hub = v.hub || q.hub || null; pq.set(q);
      const wait = "demande envoyée — en attente de validation par l'administrateur";
      PAIR.step = { code: v.code, text: wait }; pairDraw();
      for (;;) {
        await new Promise((r) => setTimeout(r, 3000));
        if (!PAIR.q) return;
        let p;
        try { p = await pairPost("poll"); } catch (e) { PAIR.step = Object.assign({}, PAIR.step, { text: e.message }); pairDraw(); continue; }
        const d = p.decision || {};
        if (p.state === "pending") { PAIR.step = { code: p.code || PAIR.step.code, text: d.message || wait }; pairDraw(); continue; }
        if (p.state === "accepted" || p.state === "confirmation_pending") { PAIR.step = { code: PAIR.step.code, text: (d.message || DECIDED[d.decided_by] || "validée") + " — la station se règle (liaisons et sorties vers le hub)…" }; pairDraw(); continue; }
        if (p.state === "done") { q.decided = (p.decision || {}).decided_by || q.decided || null; break; }
        const why = p.state === "expired" ? "demande expirée (code non accepté à temps)" : `refusée${d.reason ? " : " + d.reason : ""}`;
        PAIR.step = { err: d.message && p.state === "refused" ? d.message : why, title: p.state === "expired" ? "Demande expirée" : "Appairage refusé" };
        pairDraw(); return;
      }
      q.i = q.ids.length; pq.set(q);
      PAIR.step = { text: "liaison enregistrée — la station redémarre…" }; pairDraw();
      await new Promise((r) => setTimeout(r, 5000));
      for (let k = 0; k < 40; k++) { try { const r = await fetch("api/status", { cache: "no-store" }); if (r.ok) break; } catch (e) { /* pas encore revenue */ } await new Promise((r) => setTimeout(r, 1500)); }
      q.done = Date.now(); pq.set(q); PAIR.step = null; pairDraw();
      toast(`Station reliée au hub ${q.hub || q.url}.`);
      load();
    } catch (e) {
      if (e.code === "hub_address_missing" || e.code === "hub_address_invalid") { PAIR.running = false; askAddress(q.ids, e.code === "hub_address_invalid" ? e.message : null); return; }
      PAIR.step = { err: e.message, detail: e.detail, title: e.code === "hub_not_found" || e.code === "hub_unreachable" ? "Hub introuvable" : "Appairage impossible" }; pairDraw();
    } finally { PAIR.running = false; }
  }
  // Rouvre le formulaire d'appairage pour ces récepteurs, avec une phrase sur l'adresse à donner.
  function askAddress(ids, why) {
    const url = PAIR.q && PAIR.q.url;
    PAIR.q = null; PAIR.step = null; pq.set(null);
    PAIR.ask = { ids, why, url };
    OPEN = "pair"; render();
    const f = root() && root().querySelector('#pairform input[name="url"]'); if (f) f.focus();
  }
  // Hubs du réseau local : cherchés une fois à l'ouverture du formulaire (quelques secondes).
  async function discover() {
    if (PAIR.disc && PAIR.disc.state !== "error") return;
    PAIR.disc = { state: "loading" };
    try {
      const r = await fetch("api/pairing/discover", { cache: "no-store" });
      const j = await r.json().catch(() => ({}));
      PAIR.disc = r.ok ? { state: "done", found: j.found || [] } : { state: "error" };
    } catch (e) { PAIR.disc = { state: "error" }; }
    if (OPEN === "pair") { const box = root() && root().querySelector("#hubfound"); if (box) { box.innerHTML = foundBlock(); wireFound(box); } }
  }
  function foundBlock() {
    const d = PAIR.disc || { state: "loading" };
    if (d.state === "loading") return `<p class="found muted" role="status"><span class="spin" aria-hidden="true"></span>Recherche du hub sur le réseau local…</p>`;
    if (d.state === "error" || !d.found.length) return `<p class="found muted">Aucun hub trouvé sur le réseau local : indiquer son adresse ci-dessous.</p>`;
    return d.found.map((f) => `<div class="found hit"><span class="dot" aria-hidden="true"></span><div><b>Hub trouvé : ${esc(f.name)}</b><small data-no-i18n>${esc(f.host)}</small></div><button type="button" class="main" data-pair-found="${esc(f.url)}">Relier</button></div>`).join("");
  }
  function wireFound(box) {
    box.querySelectorAll("[data-pair-found]").forEach((x) => x.onclick = () => { const pf = root().querySelector("#pairform"); if (!pf) return; pf.elements.url.value = x.dataset.pairFound; pf.requestSubmit ? pf.requestSubmit() : pf.dispatchEvent(new Event("submit", { cancelable: true })); });
  }
  function wirePair(box) {
    const b = (sel, fn) => { const x = box.querySelector(sel); if (x) x.onclick = fn; };
    b("[data-pair-retry]", () => { PAIR.step = null; pairRun(); });
    b("[data-pair-copy]", (ev) => copyCode(ev.currentTarget.dataset.pairCopy, box.querySelector("[data-pair-copied]") || {}));
    b("[data-pair-cancel]", async () => { await pairPost("cancel").catch(() => {}); PAIR.q = null; PAIR.step = null; pq.set(null); render(); });
    b("[data-pair-close]", () => { PAIR.q = null; pq.set(null); render(); });
    b("[data-pair-addr]", async () => { await pairPost("cancel").catch(() => {}); const q = PAIR.q; askAddress(q.ids, null); });
  }
  function hubBlock(d) {
    const stHub = (id) => ((ST && ST.hubs) || []).find((h) => h.pipeline === id);
    const HS = { ok: ["ok", "relié"], starting: ["warn", "connexion…"], retry: ["warn", "injoignable, nouvel essai"], refused: ["err", "liaison annulée par le hub (jeton révoqué)"], error: ["err", "erreur"] };
    // Récepteurs débranchés : hors de la liste et du choix, sauf « afficher les récepteurs
    // débranchés » (même règle et même choix que les onglets État et Flux).
    const UI = window.RtkcUI;
    const off = d.pipelines.filter((p) => offIds().has(p.id));
    const showOff = UI.showUnplugged();
    const visible = d.pipelines.filter((p) => showOff || !offIds().has(p.id));
    const rows = visible.map((p) => { const h = stHub(p.id), [lv, txt] = h ? HS[h.state] || ["", h.state] : ["", ""]; return `<tr><td><b>${esc(p.id)}</b>${offIds().has(p.id) ? ' <small class="muted">(débranché)</small>' : ""}</td><td>${p.hub_link ? `${esc(p.hub_link.url)}${hubBase(p) ? ` · base ${esc(hubBase(p))}` : ""}${txt ? ` · <span class="lv ${lv}">${esc(txt)}</span>` : ""}` : '<span class="muted">non suivi</span>'}</td>
      <td class="acts">${p.hub_link && !(PAIR.q && !PAIR.q.done) ? `<button data-open="hub:${esc(p.id)}">Options</button> <button class="danger" data-open="hub_remove:${esc(p.id)}">Délier</button>` : ""}</td></tr>
      ${OPEN === `hub:${p.id}` ? `<tr><td colspan="3">${hubForm(p)}</td></tr>` : ""}
      ${OPEN === `hub_remove:${p.id}` ? `<tr><td colspan="3">${confirmForm("hub_remove", `Délier le récepteur ${esc(p.id)} du Hub de RTK Community ? Le jeton reste dans secrets/.`, "Délier", true, `data-pipeline="${esc(p.id)}"`)}</td></tr>` : ""}`; }).join("");
    const unlinked = visible.filter((p) => !p.hub_link);
    const offNote = off.length ? `<p class="unplugnote muted">${showOff ? "Récepteurs débranchés affichés" : `${off.length === 1 ? "1 récepteur débranché masqué" : `${off.length} récepteurs débranchés masqués`} : ${esc(off.map((p) => p.id).join(", "))}`} · <label><input type="checkbox" class="unplugshow" ${showOff ? "checked" : ""}> afficher les récepteurs débranchés</label></p>` : "";
    const sugg = hubSuggestions(d);
    const ask = PAIR.ask || {};
    const pre = ask.ids ? new Set(ask.ids) : null;
    const value = ask.url || sugg[0] || "";
    const form = OPEN === "pair" ? `<form class="edit pair" id="pairform" novalidate>${ask.why ? `<p class="msg err" style="grid-column:1/-1;margin:0">${esc(ask.why)}</p>` : ""}
      <div id="hubfound" style="grid-column:1/-1">${foundBlock()}</div>
      <label style="grid-column:1/-1">Adresse du hub<input name="url" inputmode="url" placeholder="192.0.2.8 ou hub.exemple.fr" value="${esc(value)}" autocomplete="off" spellcheck="false" aria-describedby="hubaddr-help" list="hubaddr-list"></label>
      <datalist id="hubaddr-list">${sugg.map((u) => `<option value="${esc(u)}">`).join("")}</datalist>
      <small id="hubaddr-help" class="help" style="grid-column:1/-1">L'adresse IP ou le nom du hub, ou l'adresse de son back-office copiée depuis le navigateur. Le port est trouvé tout seul.</small>
      ${sugg.length ? `<div class="sugg" style="grid-column:1/-1"><small class="muted">Hub connu :</small>${sugg.map((u) => `<button type="button" class="chip" data-hub-sugg="${esc(u)}">${esc(u)}</button>`).join("")}</div>` : ""}
      <small class="fielderr" role="alert" style="grid-column:1/-1" hidden></small>
      <fieldset style="grid-column:1/-1;border:0;padding:0;margin:0"><legend>Récepteurs à faire suivre par le hub</legend>${unlinked.map((p) => `<label style="display:flex;flex-direction:row;gap:8px;align-items:center"><input type="checkbox" name="ids" value="${esc(p.id)}" ${(pre ? pre.has(p.id) : !offIds().has(p.id)) ? "checked" : ""} style="width:auto"> ${esc(p.id)}${offIds().has(p.id) ? ' <small class="muted">(débranché)</small>' : ""}</label>`).join("") || '<p class="muted">Tous les récepteurs sont déjà suivis.</p>'}</fieldset>
      <div class="foot" style="grid-column:1/-1"><button type="submit" class="main" ${unlinked.length ? "" : "disabled"}>Lancer l'appairage</button><button type="button" data-cancel>Annuler</button><small>Une seule demande pour tous les récepteurs cochés : un code s'affiche ici et chez l'administrateur du hub, il doit être le même des deux côtés. Le hub crée une base par récepteur et la station se règle seule (rien à recopier), puis redémarre quelques secondes.</small></div></form>` : "";
    return `<div class="chain" data-sub="station" id="hubset"><h4>Hub <small>chaque récepteur suivi est une base du hub</small></h4>
      ${linkCard(d)}
      <div id="pairbox">${pairState()}</div>
      ${PAIR.q && !PAIR.q.done ? "" : `<div class="actions"><button class="main" data-open="pair" ${unlinked.length ? "" : "disabled"}>Relier la station au hub</button>${unlinked.length ? "" : '<small class="muted">Tous les récepteurs sont suivis.</small>'}</div>`}
      ${form}
      <table><tr><th>Récepteur</th><th>Liaison</th><th></th></tr>${rows || '<tr><td colspan="3" class="muted">Aucun récepteur branché.</td></tr>'}</table>${offNote}</div>`;
  }
  // Base du hub d'un récepteur : point de montage de sa sortie vers le caster du hub.
  function hubBase(p) {
    if (!p.hub_link) return null;
    let host = ""; try { host = new URL(p.hub_link.url).hostname.replace(/^\[|\]$/g, ""); } catch (e) { /* adresse illisible */ }
    const o = (p.outputs || []).find((x) => x.kind === "ntrip" && x.name === "Hub de RTK Community") || (p.outputs || []).find((x) => x.kind === "ntrip" && x.host === host);
    return o ? o.mountpoint : null;
  }
  // État vivant de la liaison d'un récepteur et de sa base sur le hub (rien n'est « vert » parce
  // que c'est configuré : seulement ce que le hub a vraiment répondu).
  const BASE_STATE = { active: ["ok", "diffusée"], validation: ["warn", "en validation par le hub"], degraded: ["warn", "dégradée"], quarantine: ["err", "en quarantaine"], archived: ["err", "archivée"] };
  function hubLive(p) {
    const h = ((ST && ST.hubs) || []).find((x) => x.pipeline === p.id);
    if (!h) return { lv: "", text: "liaison pas encore lue", base: null, pos: false };
    const res = h.resources || {};
    const bs = ((res.generations || {}).body || {}).base_state || null;
    // Position « suivie » seulement si le hub a vraiment calculé quelque chose (PPP, réseau ou
    // ligne de base), pas dès qu'il répond.
    const m = ((res.position_check || {}).body || {}).methods || {};
    const pos = !!(m.ppp || m.network || (m.rtk_links || []).length);
    if (h.state === "refused" || h.state === "error") return { lv: "err", text: "liaison interrompue", base: bs, pos };
    if (h.state !== "ok") return { lv: "warn", text: "liaison en cours de rétablissement", base: bs, pos };
    const [lv, txt] = BASE_STATE[bs] || ["warn", "état de la base pas encore connu"];
    return { lv, text: `base ${txt}`, base: bs, pos };
  }
  // Ce que la liaison de la Station apporte, chaque élément avec son état réel.
  function linkCard(d) {
    const linked = d.pipelines.filter((p) => p.hub_link);
    if (!linked.length) return "";
    const hubs = (ST && ST.hubs) || [], now = (ST && ST.now_ms) || Date.now();
    const states = linked.map((p) => (hubs.find((h) => h.pipeline === p.id) || {}).state || "starting");
    const alive = states.every((x) => x === "ok"), dead = states.some((x) => x === "refused" || x === "error");
    const last = Math.max(0, ...hubs.flatMap((h) => Object.values(h.resources || {}).map((r) => r.fetched_ms || 0)));
    const ago = last ? Math.max(0, Math.round((now - last) / 1000)) : null;
    const url = linked[0].hub_link.url;
    const lv = alive ? "ok" : dead ? "err" : "warn";
    const head = alive ? "Relié au hub" : dead ? "Liaison au hub interrompue" : "Liaison au hub en cours de rétablissement";
    const key = linked.every((p) => p.hub_link.update_key_pinned), allowed = linked.every((p) => p.hub_link.update);
    const tele = linked.some((p) => p.hub_link.telemetry);
    const item = (ok, label, state) => `<li class="${ok}"><span class="lv ${ok}" aria-hidden="true">${ok === "ok" ? "✓" : ok ? "!" : "○"}</span><span>${label}</span><small>${state}</small></li>`;
    const lives = linked.map((p) => hubLive(p));
    const bases = linked.map((p, i) => `${hubBase(p) || p.id} (${BASE_STATE[lives[i].base] ? BASE_STATE[lives[i].base][1] : "état inconnu"})`);
    const basesOk = lives.every((x) => x.base === "active"), posOk = lives.some((x) => x.pos);
    return `<div class="linkstate ${lv}${alive ? " live" : ""}" role="status"><span class="badge" aria-hidden="true">${alive ? '<svg viewBox="0 0 24 24" width="22" height="22"><path class="tick" d="M5 12.5l4.2 4.2L19 7" fill="none" stroke="currentColor" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/></svg>' : "!"}</span>
      <div><b>${head}</b><small><span data-no-i18n>${esc(url)}</span>${ago !== null ? ` · dernière remontée il y a ${ago < 90 ? `${ago} s` : `${Math.round(ago / 60)} min`}` : ""}</small>${alive ? "" : `<small>${esc(((hubs.find((h) => h.last_error) || {}).last_error) || "")} · <a href="#agents/journaux" data-evt="hub">Voir dans Diagnostics</a></small>`}</div></div>
      <ul class="brings">
        ${item(alive && basesOk ? "ok" : dead ? "err" : "warn", `Bases sur le hub : <b data-no-i18n>${esc(bases.join(", "))}</b>`, basesOk ? "diffusées par le hub" : "pas encore diffusées : l'administrateur du hub les valide")}
        ${item(posOk ? "ok" : "", "Position suivie par le hub", posOk ? "écart signalé dans Position et antenne" : "pas encore de calcul du hub")}
        ${item(tele ? "ok" : "warn", "Télémétrie et Diagnostics remontés", tele ? "activés" : "télémétrie désactivée : l'activer dans « Options » d'un récepteur ci-dessous")}
        ${item(key && allowed ? "ok" : "warn", "Mises à jour de la Station par le hub", !key ? "clé de publication du hub non épinglée : refaire l'appairage" : allowed ? "autorisées" : "non autorisé par le propriétaire")}
      </ul>
      <div class="actions">${key ? `<button data-open="hub_updates">${allowed ? "Ne plus autoriser les mises à jour par le hub" : "Autoriser le hub à mettre à jour cette Station"}</button>` : ""}</div>
      ${OPEN === "hub_updates" ? confirmForm("hub_station_updates", allowed ? "Ne plus laisser le hub mettre à jour cette Station ? Les mises à jour se feront à la main." : "Autoriser le hub à mettre à jour cette Station ? Il n'installe que des versions signées par sa clé épinglée, dans la fenêtre de maintenance, avec retour arrière automatique en cas d'échec.", allowed ? "Ne plus autoriser" : "Autoriser", false, `data-enabled="${allowed ? "0" : "1"}"`) : ""}`;
  }
  // Récepteurs débranchés (état lu dans api/status).
  function offIds() { return new Set(((ST && ST.pipelines) || []).filter((q) => window.RtkcUI.unplugged(q)).map((q) => q.id)); }
  // Adresses de hub à proposer : hub déjà relié, puis celles que garde la station (api/settings).
  function hubSuggestions(d) {
    const h = d.pairing_hint || {}, out = [];
    d.pipelines.forEach((p) => { if (p.hub_link && p.hub_link.url) out.push(p.hub_link.url); });
    (h.known || []).forEach((u) => out.push(u));
    if (h.last) out.push(h.last);
    return out.map((u) => window.RtkcUI.hubAddress(u).url).filter((u, i, a) => u && a.indexOf(u) === i);
  }
  // Envoi du formulaire d'appairage : adresse vérifiée ici (phrase simple, adresse à essayer).
  function pairSubmit(pf) {
    const a = window.RtkcUI.hubAddress(pf.elements.url.value);
    const box = pf.querySelector(".fielderr");
    if (!a.url) {
      box.innerHTML = esc(a.err) + (a.fix ? ` <button type="button" class="chip" data-hub-sugg="${esc(a.fix)}">Utiliser ${esc(a.fix)}</button>` : "");
      box.hidden = false; pf.elements.url.setAttribute("aria-invalid", "true"); pf.elements.url.focus();
      box.querySelectorAll("[data-hub-sugg]").forEach((x) => x.onclick = () => { pf.elements.url.value = x.dataset.hubSugg; box.hidden = true; pf.elements.url.removeAttribute("aria-invalid"); });
      return null;
    }
    const ids = Array.from(pf.querySelectorAll('input[name="ids"]:checked')).map((x) => x.value);
    if (!ids.length) { box.textContent = "Cocher au moins un récepteur."; box.hidden = false; return null; }
    return { url: a.url, ids, i: 0 };
  }

  // Configuration : secours et complément des constellations, avec l'état réel de chacun.
  function chainsSection(d) {
    const off = offIds();
    const own = d.pipelines.filter((q) => !q.derived && !off.has(q.id));
    const master = d.edition === "master";
    const by = (id, k) => own.filter((q) => (q[k] || []).includes(id)).map((q) => q.id);
    const rows = own.map((p) => {
      const sec = p.secours || [], comp = p.complete || [], helps = by(p.id, "secours");
      const state = [sec.length ? `secouru par ${sec.join(", ")}` : "aucun secours", comp.length ? `complété par ${comp.join(", ")}` : "", helps.length ? `secourt ${helps.join(", ")}` : ""].filter(Boolean).join(" · ");
      return `<tr><td><b>${esc(p.id)}</b></td><td>${esc(state)}</td><td class="acts">${master ? `<button data-open="secours:${esc(p.id)}">Secours</button> <button data-open="complete:${esc(p.id)}">Compléter</button>` : ""}</td></tr>
      ${OPEN === `secours:${p.id}` ? `<tr><td colspan="3">${chainsForm("secours_set", d, p, sec, "Autres récepteurs qui prennent le relais de celui-ci s'il se tait (dans l'ordre de la liste) ; ils gardent leurs propres casters. Sur une autre antenne, la position émise suit le récepteur actif.")}</td></tr>` : ""}
      ${OPEN === `complete:${p.id}` ? `<tr><td colspan="3">${chainsForm("complete_set", d, p, comp, "Une constellation que ce récepteur n'émet pas (depuis 5 s) est prise chez le récepteur coché, sur la même antenne (même groupe), à la même époque, en un seul flux. Conseil : le faire sur un point de montage expérimental, pour que les casters habituels restent intacts.")}</td></tr>` : ""}`;
    }).join("");
    return `<div class="chain"><h4>Secours et complément des constellations</h4>
      <p class="muted" style="margin:0 0 6px">Un récepteur « secouru » est remplacé par un autre s'il se tait ; un récepteur « complété » reçoit d'un autre, sur la même antenne, les constellations qu'il n'émet pas.${master ? "" : " Réglable dans l'édition Master."}</p>
      <table>${rows}</table></div>`;
  }

  // Bandeau d'explication des réglages : montré une seule fois dans ce navigateur.
  let INFO_SHOWN = null;
  function infoOnce() {
    if (INFO_SHOWN === null) { let seen = false; try { seen = localStorage.getItem("rtkc.reglages.info") === "1"; localStorage.setItem("rtkc.reglages.info", "1"); } catch (e) { /* ignoré */ } INFO_SHOWN = !seen; }
    return INFO_SHOWN;
  }
  function render() {
    const el = root();
    if (!el) return;
    if (RESTARTING) {
      el.innerHTML = `<h3>Réglages</h3><div class="msg ok">${esc(MSG && MSG.text || "Changement enregistré.")} La station redémarre, la page revient toute seule.</div>`;
      drawRcvList();
      return;
    }
    if (!DATA) { el.innerHTML = `<h3>Réglages</h3>${window.RtkcUI.skeleton("tuiles", "Lecture des réglages…")}`; return; }
    const d = DATA;
    const j = (d.journal || []).slice().reverse().slice(0, 8).map((l) => `<li><time>${esc(new Date(l.at_utc).toLocaleString("fr"))}</time> — ${esc(l.what)}${l.backup ? ` <small>(copie ${esc(l.backup)})</small>` : ""}</li>`).join("");
    // Sous-onglets (point 8) : un par récepteur branché, puis Station et Avancé ; le récepteur choisi
    // dans l'onglet État est présélectionné.
    const unplugged = new Set(((ST && ST.pipelines) || []).filter((q) => window.RtkcUI.unplugged(q)).map((q) => q.id));
    const shown = d.pipelines.filter((p) => !unplugged.has(p.id) || window.RtkcUI.showUnplugged());
    const list = (shown.length ? shown : d.pipelines);
    if (window.RtkcTabs) {
      let pref = null;
      try { const i = Number(localStorage.getItem("rtkc.station.rcv")) || 0; pref = ST && ST.pipelines && ST.pipelines[i] ? ST.pipelines[i].id : null; } catch (e) { /* ignoré */ }
      // Une page = un sujet : un sous-onglet par récepteur, Station, et Configuration (plusieurs
      // récepteurs branchés seulement). Plus de fourre-tout « Avancé ».
      const multi = d.pipelines.filter((q) => !q.derived && !unplugged.has(q.id)).length >= 2;
      // Ancienne adresse #reglages/avance : la page n'existe plus.
      if (location.hash === "#reglages/avance") window.RtkcTabs.go("reglages", multi ? "config" : "station");
      window.RtkcTabs.setSubs("reglages", [...list.map((p) => [p.id, `Récepteur ${esc(p.id)}`]), ["station", "Station"], ...(multi ? [["config", "Configuration"]] : [])], pref);
    }
    el.innerHTML = `<div class="setbar"><h3>Réglages <small style="color:var(--muted);font-weight:400">${esc(d.station.name || "")}</small></h3></div>
      ${MSG ? `<div class="msg ${MSG.err ? "err" : "ok"}">${esc(MSG.text)}</div>` : ""}
      ${infoOnce() ? `<p class="warnbox">Il faut être connecté (mot de passe de la station, demandé une fois). Chaque changement garde une copie des réglages précédents et redémarre la station quelques secondes.</p>` : ""}
      ${d.pipelines.map((p) => chain(d, p)).join("")}
      <p class="intro" data-sub="station">La station elle-même : son nom, sa liaison au hub, les alertes envoyées et le mot de passe.</p>
      <div class="chain" data-sub="station"><h4>Station <small>${esc(d.station.name || "")}${d.station.tagline ? ` · ${esc(d.station.tagline)}` : ""}</small></h4>
        <div class="actions"><button data-open="name">Nom et sous-titre</button></div>${OPEN === "name" ? nameForm(d) : ""}</div>
      ${hubBlock(d)}
      ${antBlock()}
      ${extras(d)}
      ${d.pipelines.filter((q) => !q.derived && !unplugged.has(q.id)).length >= 2 ? `<div data-sub="config"><p class="intro">Comment les récepteurs travaillent ensemble : le modèle du site, le SSR régional, le secours et le complément des constellations.</p>
        ${ssrPanel(d)}${models(d)}${chainsSection(d)}${feeds(d)}
        ${d.edition === "master" ? `<details class="chain experts"><summary><b>Réglages experts</b></summary><div class="actions"><button data-open="experimental">Point de montage expérimental</button><small class="muted">un second point de montage à partir d'un récepteur, pour les essais</small></div>${OPEN === "experimental" ? experimentalForm(d) : ""}</details>` : ""}</div>`
        : `<p class="muted" data-sub="station">Un second récepteur branché ouvre la configuration à plusieurs récepteurs (secours, SSR régional…) : Système › Récepteurs.</p>`}`;
    const pf = el.querySelector("#pairform");
    if (pf) {
      discover();
      const hf = pf.querySelector("#hubfound"); if (hf) wireFound(hf);
      pf.addEventListener("submit", (ev) => { ev.preventDefault(); const q = pairSubmit(pf); if (!q) return; PAIR.q = q; PAIR.ask = null; pq.set(PAIR.q); OPEN = null; render(); pairRun(); });
      pf.querySelectorAll("[data-hub-sugg]").forEach((x) => x.onclick = () => { pf.elements.url.value = x.dataset.hubSugg; pf.elements.url.focus(); });
    }

    el.querySelectorAll("#hubset .unplugshow").forEach((c) => c.onchange = () => { window.RtkcUI.showUnplugged(c.checked); render(); });
    const pb = el.querySelector("#pairbox"); if (pb) wirePair(pb);
    el.querySelectorAll("[data-evt]").forEach((a) => a.onclick = () => { try { sessionStorage.setItem("rtkc.evt", a.dataset.evt); } catch (e) { /* ignoré */ } });
    drawRcvList();
    el.querySelectorAll("[data-go-rcv]").forEach((a) => a.onclick = (ev) => { ev.preventDefault(); if (window.RtkcTabs) window.RtkcTabs.go("systeme", "recepteur"); });
    el.querySelectorAll("[data-go-ssr]").forEach((a) => a.onclick = (ev) => { ev.preventDefault(); if (window.RtkcTabs) window.RtkcTabs.go("reglages", "config"); });
    el.querySelectorAll("[data-go-hub]").forEach((a) => a.onclick = (ev) => { ev.preventDefault(); if (window.RtkcTabs) window.RtkcTabs.go("reglages", "station"); const h = document.getElementById("hub"); if (h) h.scrollIntoView({ block: "start", behavior: "smooth" }); });
    // Position déclarée : saisie par rapport collé, à la main ou reprise du hub (position.js).
    el.querySelectorAll(".posedit").forEach((box) => window.RtkcPosition && window.RtkcPosition.editor(box, { pipeline: box.dataset.pos, onSaved: () => { RESTARTING = true; OPEN = null; render(); waitBack(); } }));
    el.querySelectorAll("[data-open]").forEach((b) => b.onclick = () => { OPEN = OPEN === b.dataset.open ? null : b.dataset.open; MSG = null; if (b.dataset.open === "pair") PAIR.ask = null; render(); const f = el.querySelector("form.edit input"); if (f) f.focus(); });
    el.querySelectorAll("[data-cancel]").forEach((b) => b.onclick = () => { OPEN = null; PAIR.ask = null; render(); });
    el.querySelectorAll("form.edit").forEach((f) => f.onsubmit = (ev) => submit(ev, f));
    // Sortie locale : seuls les champs de la nature choisie sont montrés.
    el.querySelectorAll('form.edit[data-op="recording_set"]').forEach((f) => {
      const sync = () => f.querySelectorAll("label[data-k]").forEach((l) => { l.style.display = l.dataset.k.split(" ").includes(f.elements.kind.value) ? "" : "none"; });
      f.elements.kind.onchange = sync; sync();
    });
    el.querySelectorAll('form.edit[data-op="antenna_set"]').forEach(antennaWire);
    antWire(el);
    el.querySelectorAll('form.edit[data-op="local_set"]').forEach((f) => {
      const sync = () => f.querySelectorAll("label[data-k]").forEach((l) => { l.style.display = l.dataset.k.split(" ").includes(f.elements.kind.value) ? "" : "none"; });
      f.elements.kind.onchange = sync; sync();
    });
  }

  function change(f) {
    const v = (n) => { const i = f.elements[n]; return i ? i.value.trim() : ""; };
    const op = f.dataset.op;
    if (op === "caster_set") {
      const types = (n) => v(n).split(/[\s,;]+/).filter(Boolean).map(Number).filter((x) => Number.isInteger(x) && x > 0);
      const c = { op, pipeline: f.dataset.pipeline, host: v("host"), port: +v("port") || 2101, mountpoint: v("mountpoint"), version: +v("version") || 2, user: v("user") || null, name: v("name") || null, tls: f.elements.tls.checked, drop_types: types("drop_types"), keep_types: types("keep_types"), antenna: v("antenna") || null };
      if (f.dataset.index !== undefined) c.index = +f.dataset.index;
      if (v("password")) c.password = f.elements.password.value;
      return c;
    }
    if (op === "caster_remove") return { op, pipeline: f.dataset.pipeline, index: +f.dataset.index };
    if (op === "antenna_set") {
      const num = (n) => v(n) === "" ? null : +v(n);
      const pco = [num("pco_n"), num("pco_e"), num("pco_u")];
      return { op, pipeline: f.dataset.pipeline, antenna: v("antenna") || null, antenna_serial: v("antenna_serial") || null, antenna_height_m: num("antenna_height_m"), antenna_group: v("antenna_group") || null, pco_l1_neu_mm: pco.every((x) => x !== null) ? pco : null };
    }
    if (op === "output_move") return { op, pipeline: f.dataset.pipeline, index: +f.dataset.index, to: v("to") };
    if (op === "secours_set" || op === "complete_set") return { op, pipeline: f.dataset.pipeline, from: Array.from(f.querySelectorAll('input[name="from"]:checked')).map((x) => x.value) };
    if (op === "experimental_add") return { op, id: v("id"), source: v("source") };
    if (op === "hub_set") {
      // Jeton et AC inchangés : seules les options de la liaison existante se règlent ici.
      return { op, pipeline: f.dataset.pipeline, url: f.dataset.url, telemetry: f.elements.telemetry.checked, receiver_updates: f.elements.receiver_updates.checked };
    }
    if (op === "hub_remove") return { op, pipeline: f.dataset.pipeline };
    if (op === "hub_station_updates") return { op, enabled: f.dataset.enabled === "1" };
    if (op === "monitor_set") return { op, pipeline: f.dataset.pipeline, reference: v("reference") || null };
    if (op === "neighbor_add") {
      const c = { op, id: v("id"), host: v("host"), port: +v("port") || 2101, mountpoint: v("mountpoint"), user: v("user") || null, tls: f.elements.tls.checked };
      if (f.elements.password.value) c.password = f.elements.password.value;
      return c;
    }
    if (op === "model") return { op, model: f.dataset.model, a: v("a"), b: v("b"), priority: v("priority") || null };
    if (op === "output_enable") return { op, pipeline: f.dataset.pipeline, index: +f.dataset.index, enabled: f.dataset.enabled === "true" };
    if (op === "pipeline_enable") return { op, id: f.dataset.pipeline, enabled: f.dataset.enabled === "true" };
    if (op === "receiver_remove") return { op, id: f.dataset.pipeline };
    if (op === "station_name") return { op, name: v("name"), tagline: v("tagline") };
    if (op === "notify_set") {
      const c = { op, ntfy: v("ntfy") || null, webhook: v("webhook") || null, telegram_chat_id: v("telegram_chat_id") || null, min_level: v("min_level") || "warning", quiet_s: +v("quiet_s") || 0, resolved: f.elements.resolved.checked };
      for (const k of ["ntfy_token", "webhook_token", "telegram_token", "email_password"]) if (f.elements[k] && f.elements[k].value.trim()) c[k] = f.elements[k].value.trim();
      for (const k of ["email_to", "email_smtp", "email_user", "email_from"]) c[k] = v(k) || null;
      return c;
    }
    if (op === "notify_remove" || op === "notify_test") return { op };
    if (op === "ui_read_protect") return { op, enabled: f.dataset.enabled === "1" };
    if (op === "ui_password_set") return { op, password: f.elements.password.value, current: f.elements.current.value };
    if (op === "config_restore") return { op, name: f.dataset.name };
    if (op === "local_set") {
      const c = { op, pipeline: f.dataset.pipeline, kind: v("kind"), listen: v("listen") || null, mountpoint: v("mountpoint") || null, user: v("user") || null, max_clients: +v("max_clients") || null, device: v("device") || null, baud: +v("baud") || null };
      if (f.elements.password && f.elements.password.value) c.password = f.elements.password.value;
      if (f.dataset.index !== undefined) c.index = +f.dataset.index;
      return c;
    }
    if (op === "recording_set") {
      const c = { op, pipeline: f.dataset.pipeline, kind: v("kind"), version: v("version"), period: v("period"), interval_s: +v("interval_s"), keep_days: +v("keep_days") || 30, gzip: f.elements.gzip.checked, hatanaka: v("kind") === "rinex" && !!(f.elements.hatanaka && f.elements.hatanaka.checked), marker: v("marker") || null, dir: v("dir") || null, push: v("kind") === "rinex" ? v("push") || null : null };
      if (f.dataset.index !== undefined) c.index = +f.dataset.index;
      return c;
    }
    if (op === "receiver_add") {
      const input = v("device") ? { kind: "serial", device: v("device"), baud: +v("baud") || 115200 } : { kind: "tcp", address: v("address") };
      const c = { op, input, id: v("id") || null, antenna: v("antenna") || null, station_id: v("station_id") === "" ? null : +v("station_id") };
      return c;
    }
    return null;
  }

  async function submit(ev, f) {
    ev.preventDefault();
    const c = change(f);
    if (!c) return;
    if (c.op === "receiver_add" && c.input.kind === "tcp" && !c.input.address) { MSG = { text: "Choisissez un port série ou donnez une adresse TCP.", err: true }; render(); return; }
    if (c.op === "ui_password_set" && f.elements.password.value !== f.elements.password2.value) { MSG = { text: "Les deux mots de passe diffèrent.", err: true }; render(); return; }
    if (c.op === "notify_test") {
      f.querySelectorAll("button, input, select").forEach((e) => e.disabled = true);
      try {
        const r = await fetch("api/notify/test", { method: "POST", headers: { "content-type": "application/json" }, body: "{}" });
        const b = await r.json().catch(() => ({}));
        MSG = r.ok ? { text: "Essai envoyé : le résultat s'affiche dans quelques secondes." } : { text: b.error || `refus (${r.status})`, err: true };
        if (r.ok) { OPEN = null; setTimeout(load, 4000); }
      } catch (e) { MSG = { text: "station injoignable", err: true }; }
      render(); return;
    }
    f.querySelectorAll("button, input, select, textarea").forEach((e) => e.disabled = true);
    try {
      const r = await fetch("api/settings/apply", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ change: c }) });
      const b = await r.json().catch(() => ({}));
      // Nouveau mot de passe : pris tout de suite, sans redémarrage.
      if (r.ok && c.op === "ui_password_set") { MSG = { text: "Mot de passe changé : les autres appareils devront se reconnecter." }; OPEN = null; render(); return; }
      if (r.ok) { MSG = { text: b.what || "Enregistré." }; OPEN = null; RESTARTING = true; render(); waitBack(); return; }
      MSG = { text: b.error || `refus (${r.status})`, err: true };
    } catch (e) { MSG = { text: "station injoignable", err: true }; }
    f.querySelectorAll("button, input, select, textarea").forEach((e) => e.disabled = false);
    // Le formulaire reste ouvert avec ses valeurs ; seul le message est redessiné.
    const old = root().querySelector(".msg");
    if (old) old.outerHTML = `<div class="msg err">${esc(MSG.text)}</div>`; else f.insertAdjacentHTML("beforebegin", `<div class="msg err">${esc(MSG.text)}</div>`);
    const m = root().querySelector(".msg"); if (m) m.scrollIntoView({ block: "nearest" });
  }

  async function waitBack() {
    // La station s'arrête dans 2 s puis revient : on attend qu'elle réponde avec un nouveau démarrage.
    await new Promise((r) => setTimeout(r, 4000));
    for (let i = 0; i < 40; i++) {
      try {
        const r = await fetch("api/settings", { cache: "no-store" });
        // L'état réel (sorties, récepteurs) est relu aussi : jamais « suspendue » sous un bandeau
        // « reprise ».
        const st = r.ok ? await fetch("api/status", { cache: "no-store" }) : null;
        if (r.ok && st && st.ok) { DATA = await r.json(); ST = await st.json(); CAP = ST.capacity || null; RESTARTING = false; render(); return; }
      } catch (e) { /* pas encore revenue */ }
      await new Promise((r) => setTimeout(r, 1500));
    }
    RESTARTING = false; MSG = { text: "La station ne répond pas encore : rechargez la page dans un instant.", err: true }; render();
  }

  async function load() {
    if (PAIR.q && !PAIR.q.done && !PAIR.running) setTimeout(pairRun, 500);
    try {

      const r = await fetch("api/settings", { cache: "no-store" }); if (r.ok) DATA = await r.json();
      const st = await fetch("api/status", { cache: "no-store" }); if (st.ok) { ST = await st.json(); CAP = ST.capacity || null; }
      const ps = await fetch("api/position", { cache: "no-store" }); if (ps.ok) POS = await ps.json();
      // Liste des antennes de l'IGS téléchargée (Station C ; le Rust répond 404 : saisie libre).
      const an = await fetch("api/antennes", { cache: "no-store" }); ANT = an.ok ? await an.json().catch(() => null) : null;
      if (!ANT || typeof ANT.telechargement !== "boolean" || typeof ANT.adresse !== "string") ANT = null;
      await antLoadList();
    } catch (e) { /* la page d'état signale déjà l'injoignabilité */ }
    render();
  }

  function init() {
    const el = root();
    if (!el) return;
    // « Relier au hub » / « Refaire l'appairage » ailleurs dans la page : ouvrent ce formulaire.
    document.addEventListener("click", (ev) => {
      const a = ev.target.closest && ev.target.closest("[data-pair-open]");
      if (!a) return;
      ev.preventDefault();
      if (window.RtkcTabs) window.RtkcTabs.go("reglages", "station");
      OPEN = "pair"; PAIR.ask = null; render();
      const h = document.getElementById("hubset"); if (h) h.scrollIntoView({ block: "start" });
    });
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    render();
    load();
  }
  if (window.RtkcI18n) window.RtkcI18n.add("en", {
    "Modèles multi-récepteurs": "Multi-receiver models", "jusqu'à quatre récepteurs": "up to four receivers", "deux récepteurs au plus": "two receivers at most",
    "Un seul récepteur": "A single receiver", "Base expérimentale SSR": "Experimental SSR base", "Correction en temps réel, deux récepteurs": "Real-time correction, two receivers", "Site de référence, jusqu'à quatre récepteurs": "Reference site, up to four receivers",
    "La base simple : un récepteur, de un à trois casters (Centipède, hub, autre) en temps réel.": "The simple base: one receiver, one to three casters (Centipède, hub, other) in real time.",
    "Hatanaka (.crx, format de l'IGS, 2 à 3 fois plus petit)": "Hatanaka (.crx, IGS format, 2 to 3 times smaller)", "Courriel : destinataire(s)": "Email: recipient(s)", "Serveur SMTP": "SMTP server", "Compte SMTP": "SMTP account", "Mot de passe SMTP": "SMTP password", "Expéditeur (facultatif)": "Sender (optional)", "Mettre en place": "Set up", "Vérifier pour Ginan": "Check for Ginan", "Vérifier": "Check", "Récepteur du hub (B)": "Hub receiver (B)", "Antenne": "Antenna", "Ajouter un caster": "Add a caster", "Récepteurs": "Receivers",
    "Qui alimente quoi": "What feeds what", "Sortie": "Output", "Récepteur": "Receiver", "Secours": "Backup", "Complément": "Completion",
    "Déplacer": "Move", "Vers le récepteur": "To receiver", "Relier au hub": "Link to the hub", "Liaison au hub": "Hub link", "Délier du hub": "Unlink from the hub", "Délier": "Unlink",
    "Compléter les constellations": "Complete constellations", "Point de montage expérimental": "Experimental mountpoint", "Créer le montage expérimental": "Create the experimental setup",
    "Récepteur repris": "Receiver taken", "Identifiant du nouveau montage": "New setup id", "Enregistrer": "Save", "Enregistrer l'antenne": "Save the antenna", "Enregistrer la liaison": "Save the link",
    "Type d'antenne IGS et radôme": "IGS antenna type and radome", "Numéro de série": "Serial number", "Hauteur de l'ARP (m)": "ARP height (m)", "Groupe d'antenne": "Antenna group",
    "Centre de phase L1 : nord (mm)": "L1 phase centre: north (mm)", "est (mm)": "east (mm)", "haut (mm)": "up (mm)",
    "télécharger la liste des antennes de l'IGS": "download the IGS antenna list", "Adresse du fichier d'antennes": "Antenna file address", "Revenir à l'adresse par défaut": "Back to the default address", "Mettre à jour maintenant": "Update now", "Téléchargement lancé.": "Download started.", "Liste des antennes à jour.": "Antenna list up to date.", "Téléchargement en cours…": "Download in progress…", "téléchargement allumé": "download on", "téléchargement éteint": "download off",
    "Liste des antennes de l'IGS": "IGS antenna list", "Le nom de l'antenne se saisit à la main.": "Enter the antenna name by hand.",
    "La liste des antennes de la page « Position et antenne » vient du fichier d'antennes de l'IGS (International GNSS Service, source des noms et des centres de phase), téléchargé depuis son site et mis à jour à la demande. Éteint par défaut : la station ne contacte alors aucun site.": "The antenna list of the “Position and antenna” page comes from the IGS (International GNSS Service) antenna file, source of the names and phase centres, downloaded from its site and updated on request. Off by default: the station then contacts no site.",
    "Antenne présentée à ce caster": "Antenna presented to this caster", "antenne réelle (hub, PPP, levé)": "real antenna (hub, PPP, survey)", "ADVNULLANTENNA (Centipède)": "ADVNULLANTENNA (Centipède)",
    "Reliée au hub": "Linked to the hub", "Pour changer de hub ou refaire la liaison : Réglages › Station › Hub, « Relier la station au hub ».": "To change hub or redo the link: Settings › Station › Hub, “Link the station to the hub”.",
    "envoyer la télémétrie (état, diagnostics)": "send telemetry (status, diagnostics)", "mises à jour du récepteur sur ordre du hub": "receiver updates ordered by the hub",
    "Récepteur principal (A)": "Main receiver (A)", "Second récepteur (B), même antenne": "Second receiver (B), same antenna",
    "Récepteur pour Centipède (A, UM982)": "Receiver for Centipède (A, UM982)", "Récepteur pour le SSR et le hub (B, mosaic-X5)": "Receiver for SSR and the hub (B, mosaic-X5)",
    "Branchez le second récepteur sur la même antenne (séparateur) : il est reconnu tout seul, puis revenez ici.": "Plug the second receiver into the same antenna (splitter): it is recognised automatically; then come back here.",
    "Aucun autre récepteur ne convient.": "No other receiver fits.", "Aucune sortie.": "No output.", "antenne réelle": "real antenna", "antenne non déclarée": "antenna not declared",
    "— point de montage expérimental": "— experimental mountpoint", "Installer une mise à jour": "Install an update", "Fichier": "File", "SHA-256 publié": "Published SHA-256", "Installer (code ci-dessus)": "Install (code above)",
    "Ce que le Hub de RTK Community dit de votre base": "What Hub de RTK Community says about your base", "Détails de la liaison": "Link details", "Requêtes au hub": "Requests to the hub",
    "Télémétrie envoyée / refusée": "Telemetry sent / refused", "Rapports d'erreur envoyés / écartés": "Error reports sent / dropped", "Événements": "Events", "Lecture": "Resource", "Validité": "Validity",
  }, [
    [/^Le récepteur (.+) n'est pas relié à un Hub de RTK Community : pas de contrôle de position, de note de santé du flux ni de correction de coordonnée\.$/, "Receiver $1 is not linked to a Hub de RTK Community: no position check, no stream health score, no coordinate correction."],
    [/^groupe (.+)$/, "group $1"], [/^hub (https?:.+)$/, "hub $1"], [/^complétée par (.+)$/, "completed by $1"], [/^Secours \((.+)\)$/, "Backup ($1)"],
    [/^chaîne (.+) : (.+)$/, "chain $1: $2"], [/^récepteur (.+) : (.+)$/, "receiver $1: $2"], [/^(.+) — (.+)$/, "$1 — $2"],
  ]);
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
