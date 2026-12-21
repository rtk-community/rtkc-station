/*
 * Station de RTK Community : page « Système » (lot S3) — version et installation, mises à jour par le
 * hub, redémarrage de la station, redémarrage ou extinction de la machine (utilisateur connecté),
 * mise à jour du système d'exploitation avec barre de progression (7/11). Les journaux sont dans
 * l'onglet Diagnostics (diag.js).
 */
(function () {
  'use strict';
  const root = () => document.getElementById("system");
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const S = { storageBusy:false, storageSubmitted:false, info: null, msg: null, os: null, osmsg: null, ostimer: null };

  const CSS = `
  #system [hidden] { display: none !important; }
  #system dl { display: grid; grid-template-columns: repeat(auto-fill, minmax(230px, 1fr)); gap: 4px 16px; margin: 0; font-size: .9rem; }
  #system dt { color: var(--muted); font-size: .78rem; } #system dd { margin: 0 0 4px; word-break: break-all; }
  #system .row { display: flex; gap: 8px; flex-wrap: wrap; align-items: end; margin: 8px 0; }
  #system label { display: flex; flex-direction: column; font-size: .85rem; color: var(--muted); gap: 2px; }
  #system label.row1 { flex-direction: row; align-items: center; gap: 6px; color: var(--ink); }
  #system input, #system select { font: inherit; padding: 5px 8px; border-radius: 8px; border: 1px solid var(--muted); background: var(--card, var(--panel)); color: var(--ink); }
  #system button, #system a.btn { font: inherit; padding: 5px 12px; border-radius: 6px; border: 1px solid color-mix(in srgb, var(--accent) 45%, transparent); background: color-mix(in srgb, var(--accent) 14%, var(--surface)); color: var(--link); font-weight: 600; cursor: pointer; text-decoration: none; }
  #system button.danger { border-color: var(--crit-ink); }
  #system button:disabled { opacity: .45; cursor: default; }
  #system .note { margin: 6px 0; padding: 6px 10px; border-radius: 8px; border-left: 3px solid var(--accent); background: color-mix(in srgb, var(--accent) 7%, transparent); font-size: .9rem; }
  #system .note.ok { border-left-color: var(--good-ink); } #system .note.err { border-left-color: var(--crit-ink); background: color-mix(in srgb, var(--err) 8%, transparent); }
  #system .muted { color: var(--muted); }
  #system table.devs { border-collapse: collapse; width: 100%; color: var(--ink); font-size: .9rem; }
  #system table.devs td { padding: 4px 8px 4px 0; border-bottom: 1px solid var(--line); }
  #system table.devs td:last-child { text-align: right; padding-right: 0; }
  #system h4 { margin: 12px 0 6px; font-size: .95rem; }
  #system .osprog { height: 16px; border-radius: 8px; background: var(--line); overflow: hidden; margin: 8px 0 4px; }
  #system .osbar { height: 100%; border-radius: 8px; background-color: var(--accent); background-image: linear-gradient(45deg, rgba(255,255,255,.3) 25%, transparent 25%, transparent 50%, rgba(255,255,255,.3) 50%, rgba(255,255,255,.3) 75%, transparent 75%, transparent); background-size: 24px 24px; animation: osmove .9s linear infinite; transition: width .8s ease; }
  @keyframes osmove { from { background-position: 0 0; } to { background-position: 24px 0; } }
  @media (prefers-reduced-motion: reduce) { #system .osbar { animation: none; } }
  #system .osline { margin: 2px 0 4px; font-size: .9rem; }
  #system .oslog { max-height: 220px; overflow: auto; font-size: .75rem; border: 1px solid var(--line); border-radius: 8px; padding: 6px 8px; white-space: pre-wrap; }
  `;

  const UPD = { idle: "aucune mise à jour prévue", planned: "mise à jour planifiée", waiting: "en attente de sa fenêtre", downloading: "téléchargement", applied: "appliquée, redémarrage", confirming: "vérification après redémarrage", confirmed: "confirmée", failed: "échec", skipped: "écartée", rolled_back: "retour à la version précédente", window_passed: "fenêtre dépassée" };

  function storagePanel(storage) {
    if (!storage?.available) return '<p>Inventaire des disques indisponible.</p>';
    const size = n => Number.isFinite(n) ? (n / 1073741824).toFixed(1) + ' Gio' : '—';
    const health = {passed:'SMART : bon',failed:'SMART : défaut',warning:'SMART : avertissement',unknown:'SMART : inconnu'};
    return (storage.disks || []).map(d => `<div class="note"><b>${esc(d.device)}</b> · ${esc(d.kind)} · ${size(d.size_bytes)} · ${esc(health[d.smart] || health.unknown)}
      ${(d.volumes || []).map(v => `<div>${esc(v.mount)} · libre ${size(v.free_bytes)} / ${size(v.total_bytes)}${v.alert==='critical'?' · Remplissage critique':v.alert==='warning'?' · Disque presque plein':''}</div>`).join('')}</div>`).join('') +
      (storage.placements || []).filter(p => p.sd_with_ssd_available).map(p => `<p class="note err">${esc(p.data)} : données sur carte SD alors qu’un SSD est disponible.</p>`).join('') +
      '<p class="muted">Le déplacement exige un contrôleur de stockage installé et la coordination des écritures.</p>';
  }

  const dur = (s) => { const d = Math.floor(s / 86400), h = Math.floor(s % 86400 / 3600), m = Math.floor(s % 3600 / 60); return d ? `${d} j ${h} h` : h ? `${h} h ${m} min` : `${m} min`; };
  function render() {
    if(S.storageBusy)return;
    const el = root(); if (!el) return;
    const i = S.info;
    if (!i) { el.innerHTML = `<h3>Système</h3>${window.RtkcUI.skeleton("tuiles")}`; return; }
    const hubs = (i.hub_updates || []).map((h) => {
      const u = h.update || {}, st = u.state || (h.state === "disabled" ? "" : "idle");
      return `<div><dt>Mises à jour par le hub${h.pipeline ? " (" + esc(h.pipeline) + ")" : ""}</dt><dd>${esc(UPD[st] || st || "—")}${u.version ? " · " + esc(u.version) : ""}${u.unavailable ? " · " + esc(u.unavailable) : ""}</dd></div>`;
    }).join("");
    el.innerHTML = `<div data-sub="programme"><h3>Programme et système</h3>
      <dl>
        <div><dt>Logiciel</dt><dd>${esc(i.edition_name)} ${esc(i.version)}</dd></div>
        <div><dt>Système d'exploitation</dt><dd>${esc(i.os || "—")}</dd></div>
        <div><dt>Lancée par</dt><dd><span>${esc(i.supervisor)}</span> · <span>processus ${esc(i.pid)}</span></dd></div>
        <div><dt>Programme en service depuis</dt><dd>${i.uptime_s !== undefined ? esc(dur(i.uptime_s)) : "—"}${i.started_at_utc ? ` <span class="muted">(démarré le ${esc(new Date(i.started_at_utc).toLocaleString("fr"))})</span>` : ""}</dd></div>
        <div><dt>Dernier redémarrage</dt><dd>${i.last_restart ? `${esc(i.last_restart.cause)}${i.last_restart.previous_exit_ms ? ` <span class="muted">(arrêt le ${esc(new Date(i.last_restart.previous_exit_ms).toLocaleString("fr"))})</span>` : ""}` : "—"}</dd></div>
        <div><dt>Programme</dt><dd>${esc(i.executable || "—")}</dd></div>
        <div><dt>Configuration</dt><dd>${esc(i.config)}</dd></div>
        <div><dt>Versions installées (A/B)</dt><dd>${i.ab.current ? `en service ${esc(i.ab.current)}` : "installation simple"}${i.ab.previous ? ` · précédente ${esc(i.ab.previous)}` : ""}${(i.ab.installed || []).length ? ` · ${esc(i.ab.installed.join(", "))}` : ""}</dd></div>
        ${hubs || `<div><dt>Mises à jour par le hub</dt><dd>pas de liaison avec un hub</dd></div>`}
      </dl>
      <p class="muted" style="margin:0;font-size:.9rem">Journaux de la station, du service et du noyau : onglet <a href="#agents/journaux">Diagnostics › Journaux</a>.</p></div>
      <div data-sub="disques"><h3>Disques et données</h3>
      ${storagePanel(i.storage)}
      <h4>Déplacement SSD</h4><p>Copie vérifiée avant bascule ; les données originales sont conservées.</p>
      <button id="sy-storage-load" ${S.storageBusy?'disabled':''}>Lire les destinations SSD</button>
      <div id="sy-storage-body"></div><p id="sy-storage-result" role="status"></p></div>
      <div data-sub="arret"><h3>Arrêt et redémarrage</h3>
      <div class="row"><button id="syrestart">Redémarrer la station</button>
        <button id="syreboot" class="danger" ${i.power_helper ? "" : "disabled"} title="${i.power_helper ? "" : "Service système absent : relancez install.sh pour l'installer"}">Redémarrer la machine</button>
        <button id="sypoweroff" class="danger" ${i.power_helper ? "" : "disabled"} title="${i.power_helper ? "" : "Service système absent : relancez install.sh pour l'installer"}">Éteindre la machine</button></div>
      <p class="muted" style="margin:0;font-size:.85rem">Redémarrer la station : quelques secondes sans flux, la configuration est relue. La machine : une minute environ. Éteinte, elle ne se rallume qu'en coupant puis rétablissant l'alimentation.</p>
      ${S.msg ? `<div class="note ${S.msg.err ? "err" : "ok"}">${esc(S.msg.text)}</div>` : ""}
      <h4>Appareils connectés</h4>
      <p class="muted" style="margin:0 0 6px;font-size:.88rem">Un appareil qui a donné le mot de passe de la station reste connecté jusqu'à « Se déconnecter » (en haut à droite), y compris par le tunnel du hub. Changer le mot de passe (Réglages) déconnecte tous les appareils.</p>
      <div id="sydevices" class="muted">Lecture en cours…</div></div>
      <div data-sub="maj"><h3>Mises à jour</h3>
      <h4>Installer une mise à jour</h4>
      <p class="muted" style="margin:0 0 6px;font-size:.88rem">Envoyez le programme ou son archive avec le manifeste signé de la publication. La clé publique de publication doit être configurée au préalable dans station.update_signing_key. La signature, l'empreinte, l'architecture et l'édition sont vérifiées avant toute écriture ou exécution. L'installation utilise le mécanisme A/B de retour à la version précédente.</p>
      <div class="row"><label>Fichier<input id="syupfile" type="file" accept=".tar.gz,.tgz,application/gzip,application/octet-stream"></label>
        <label>Manifeste signé<input id="syupmanifest" type="file" accept=".json,application/json"></label>
        <label>SHA-256 publié<input id="syupsha" maxlength="64" spellcheck="false" placeholder="64 caractères (conseillé)" style="width:22em;font-family:ui-monospace,monospace"></label>
        <button id="syupgo">Installer</button></div>
      ${S.up ? `<div class="note ${S.up.err ? "err" : "ok"}">${esc(S.up.text)}</div>` : ""}
      <h4>Historique des mises à jour</h4>
      <div id="syhistory" class="muted">Lecture en cours…</div>
      <h4>Système d'exploitation</h4>
      <div id="syos"></div>
</div>`;
    const $ = (id) => el.querySelector("#" + id);
    const act = async (path, body, what) => {
      if (!confirm(what + " ?")) return;
      try {
        const r = await fetch(path, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) });
        const b = await r.json().catch(() => ({}));
        S.msg = r.ok ? { text: what + " : demandé. La page se reconnecte d'elle-même." } : { text: b.error || `refus (${r.status})`, err: true };
      } catch (e) { S.msg = { text: "station injoignable", err: true }; }
      render();
    };
    $("syrestart").onclick = () => act("api/system/restart", {}, "Redémarrer la station");
    const post = async (path, body) => { const r = await fetch(path, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) }); const b = await r.json().catch(() => ({})); if (!r.ok) { const e = new Error(b.error || `refus (${r.status})`); e.code = b.code; throw e; } return b; };
    $("sy-storage-load").onclick=async()=>{
      if(S.storageBusy)return;S.storageBusy=true;$("sy-storage-load").disabled=true;
      try{
        const d=await post('api/system/storage',{request:{command:'status'}});
        const box=$("sy-storage-body");
        box.innerHTML=`<p>${esc(d.phase)}</p><label>Données<select id="sy-data">${d.datasets.map(x=>`<option value="${esc(x.id)}">${esc(x.id)}</option>`).join('')}</select></label><label>SSD<select id="sy-target">${d.targets.map(x=>`<option value="${esc(x.id)}">${esc(x.id)}</option>`).join('')}</select></label><button id="sy-storage-move" ${d.available&&!S.storageSubmitted?'':'disabled'}>Préparer le déplacement</button>`;
        $("sy-storage-move").onclick=async()=>{
          if(S.storageBusy||S.storageSubmitted)return;S.storageBusy=true;$("sy-storage-move").disabled=true;
          try{
            const p=await post('api/system/storage',{request:{command:'preview',dataset:$("sy-data").value,target:$("sy-target").value}});
            if(!confirm('Confirmer le déplacement avec interruption des écritures ? '+p.files+' / '+p.bytes+' octets'))return;
            S.storageSubmitted=true;
            const r=await post('api/system/storage',{request:{command:'apply',plan_token:p.plan_token,confirmed:true}});
            $("sy-storage-result").textContent=r.phase==='applied'&&r.original_retained?'Déplacement vérifié ; original conservé.':'Résultat incertain : consulter l’état sans répéter.';
          }catch(e){$("sy-storage-result").textContent=S.storageSubmitted?'Résultat incertain : consulter l’état sans répéter.':'Préparation refusée ou contrôleur indisponible.';}
          finally{S.storageBusy=false;if(!S.storageSubmitted&&$("sy-storage-move"))$("sy-storage-move").disabled=false;}
        };
      }catch(e){$("sy-storage-result").textContent='Contrôleur de stockage indisponible ou connexion refusée.';}
      finally{S.storageBusy=false;$("sy-storage-load").disabled=false;}
    };
    $("syupgo").onclick = async () => {
      const f = $("syupfile").files[0], sha = $("syupsha").value.trim(), manifest = $("syupmanifest").files[0];
      if (!f) { S.up = { text: "Choisissez le fichier de la publication.", err: true }; render(); return; }
      if (!manifest || manifest.size > 6000) { S.up = { text: "Manifeste signé requis (6 000 octets maximum).", err: true }; render(); return; }
      S.up = { text: `Envoi et vérification de ${f.name} (${Math.round(f.size / 1e5) / 10} Mo)…` }; render();
      try {
        const r = await fetch("api/update/upload?sha256=" + encodeURIComponent(sha), { method: "POST", headers: { "content-type": "application/octet-stream", "x-update-manifest": btoa(String.fromCharCode(...new Uint8Array(await manifest.arrayBuffer()))) }, body: await f.arrayBuffer() });
        const b = await r.json().catch(() => ({}));
        S.up = r.ok ? { text: `Version ${b.installed && b.installed.version} installée : la station redémarre et se confirme d'elle-même après une minute de marche saine.` } : { text: b.error || `refus (${r.status})`, err: true };
      } catch (e) { S.up = { text: "station injoignable pendant l'envoi", err: true }; }
      render();
    };
    $("syreboot").onclick = () => act("api/system/power", { action: "reboot" }, "Redémarrer la machine");
    $("sypoweroff").onclick = () => act("api/system/power", { action: "poweroff" }, "Éteindre la machine");
    loadDevices();
    renderOs();
  }

  // Mise à jour du système d'exploitation : liste en attente, barre de progression animée qui suit
  // l'avancement réel d'apt (service système rtkc-station-os).
  const OSSTEP = { update: "liste des paquets", upgrade: "installation des paquets", interrupted: "interrompue, coupure possible" };
  function renderOs() {
    const box = root() && root().querySelector("#syos"); if (!box) return;
    const o = S.os;
    if (!o) { box.innerHTML = `<p class="muted">Recherche des mises à jour…</p>`; return; }
    const p = o.progress || {}, pd = o.pending || null, running = p.phase === "running";
    const when = (u) => u ? new Date(u * 1000).toLocaleString("fr") : "—";
    const pct = Math.max(0, Math.min(100, p.pct || 0));
    let h = "";
    if (running) {
      h += `<div class="osprog" role="progressbar" aria-valuemin="0" aria-valuemax="100" aria-valuenow="${Math.round(pct)}"><div class="osbar" style="width:${Math.max(3, pct)}%"></div></div>
        <p class="osline"><b>${Math.round(pct)} %</b> · <span>${p.action === "upgrade" ? "mise à jour du système" : "actualisation de la liste des paquets"}</span> · <span class="muted">${esc(p.step || "préparation…")}</span></p>
        <p class="muted" style="font-size:.85rem;margin:0">Ne coupez pas l'alimentation pendant la mise à jour. La station continue de fonctionner.</p>`;
    } else {
      if (p.phase === "done") h += `<div class="note ok">${p.action === "upgrade" ? "Système mis à jour" : "Liste des paquets actualisée"} le ${esc(when(p.finished_unix))}.${p.reboot_required ? " Redémarrez la machine pour en profiter (noyau ou bibliothèques mis à jour)." : ""}</div>`;
      if (p.phase === "failed") h += `<div class="note err">Échec (${esc(OSSTEP[p.failed_step] || p.failed_step || "?")}) le ${esc(when(p.finished_unix))}. La station continue ; réessayez plus tard.</div>${(p.log_tail || []).length ? `<pre class="oslog">${esc(p.log_tail.join("\n"))}</pre>` : ""}`;
      if (p.reboot_required && p.phase !== "done") h += `<div class="note">Redémarrage de la machine nécessaire (mise à jour déjà installée).</div>`;
      if (pd && pd.error) h += `<p class="muted">${esc(pd.error)}</p>`;
      else if (pd) h += `<p style="margin:4px 0">${pd.count ? `<b>${esc(pd.count)}</b> mise(s) à jour en attente` : "Système à jour"} <span class="muted">· liste des paquets du ${esc(when(pd.lists_unix))}</span></p>${(pd.packages || []).length ? `<details><summary>Voir les paquets</summary><div class="muted" style="font-size:.82rem;columns:2 16em">${pd.packages.map(([n, v]) => `<div>${esc(n)} <span>${esc(v)}</span></div>`).join("")}</div></details>` : ""}`;
    }
    const off = !o.available || running ? "disabled" : "";
    h += `<div class="row"><button id="syosrefresh" ${off}>Actualiser la liste</button><button id="syosup" ${off}>Mettre à jour le système${pd && pd.count ? ` (${esc(pd.count)})` : ""}</button>${p.reboot_required && !running ? `<button id="syosreboot" class="danger">Redémarrer la machine</button>` : ""}</div>`;
    h += o.available
      ? `<p class="muted" style="font-size:.85rem;margin:0">Paquets Debian / Raspberry Pi OS (apt) : aucun paquet retiré, vos fichiers de configuration gardés.</p>`
      : `<p class="muted" style="font-size:.85rem;margin:0">Service système absent : relancez install.sh (mise à jour de la station) pour l'installer ; sinon, sur la machine : <code>sudo apt update && sudo apt full-upgrade</code>.</p>`;
    if (S.osmsg) h += `<div class="note ${S.osmsg.err ? "err" : "ok"}">${esc(S.osmsg.text)}</div>`;
    box.innerHTML = h;
    const send = async (body, what) => {
      if (!confirm(what)) return;
      try {
        const r = await fetch(body.path, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ action: body.action }) });
        const b = await r.json().catch(() => ({}));
        if (!r.ok) S.osmsg = { text: b.error || `refus (${r.status})`, err: true };
        else if (body.path === "api/system/os") { S.osmsg = null; S.os.progress = { phase: "running", action: body.action, pct: 0 }; }
        else S.osmsg = { text: "Redémarrage de la machine demandé : la page se reconnecte d'elle-même." };
      } catch (e) { S.osmsg = { text: "station injoignable", err: true }; }
      renderOs(); scheduleOs();
    };
    const $ = (id) => box.querySelector("#" + id);
    if ($("syosrefresh")) $("syosrefresh").onclick = () => send({ path: "api/system/os", action: "refresh" }, "Actualiser la liste des paquets (apt-get update) ?");
    if ($("syosup")) $("syosup").onclick = () => send({ path: "api/system/os", action: "upgrade" }, "Mettre à jour le système d'exploitation ? De quelques minutes à une demi-heure ; ne coupez pas l'alimentation pendant ce temps.");
    if ($("syosreboot")) $("syosreboot").onclick = () => send({ path: "api/system/power", action: "reboot" }, "Redémarrer la machine ?");
  }
  async function loadOs() {
    try {
      const r = await fetch("api/system/os", { cache: "no-store" });
      if (r.ok) S.os = await r.json();
    } catch (e) { /* injoignable */ }
    renderOs(); scheduleOs();
  }
  // Toutes les 2 s pendant une mise à jour, sinon toutes les minutes.
  function scheduleOs() {
    clearTimeout(S.ostimer);
    const running = S.os && S.os.progress && S.os.progress.phase === "running";
    S.ostimer = setTimeout(loadOs, running ? 2000 : 60000);
  }



  // Appareils connectés (mot de passe déjà donné) ; déconnexion à distance.
  function browserName(agent) {
    const a = agent || "";
    const os = /Android/.test(a) ? "Android" : /iPhone|iPad/.test(a) ? "iPhone ou iPad" : /Windows/.test(a) ? "Windows" : /Mac OS X/.test(a) ? "Mac" : /Linux/.test(a) ? "Linux" : "";
    const br = /Edg\//.test(a) ? "Edge" : /Firefox\//.test(a) ? "Firefox" : /Chrome\//.test(a) ? "Chrome" : /Safari\//.test(a) ? "Safari" : "";
    return [br, os].filter(Boolean).join(" · ") || (a ? a.slice(0, 40) : "Navigateur inconnu");
  }
  async function loadDevices() {
    const box = root().querySelector("#sydevices"); if (!box) return;
    const out = async (body) => {
      const r = await fetch("api/logout", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) });
      if (!r.ok) { const b = await r.json().catch(() => ({})); S.msg = { text: b.error || "Déconnexion refusée.", err: true }; render(); return; }
      loadDevices();
    };
    try {
      const d = await fetch("api/login", { cache: "no-store" }).then((r) => r.json());
      const list = d.sessions || [];
      box.replaceChildren();
      if (!d.logged_in) {
        box.textContent = "La liste des appareils connectés s'affiche une fois connecté.";
        return;
      }
      const table = document.createElement("table");
      table.className = "devs";
      for (const s of list) {
        const tr = document.createElement("tr");
        const name = document.createElement("td"); name.textContent = browserName(s.agent);
        if (s.current) { const me = document.createElement("b"); me.textContent = " (cet appareil)"; name.appendChild(me); }
        const where = document.createElement("td"); where.textContent = s.peer || "";
        const when = document.createElement("td"); when.textContent = `connecté le ${new Date(s.created_utc).toLocaleString()}`;
        const seen = document.createElement("td"); seen.textContent = `vu le ${new Date(s.last_seen_utc).toLocaleString()}`;
        const act = document.createElement("td");
        const b = document.createElement("button"); b.textContent = s.current ? "Se déconnecter" : "Déconnecter"; b.onclick = () => out(s.current ? {} : { id: s.id });
        act.appendChild(b);
        tr.append(name, where, when, seen, act); table.appendChild(tr);
      }
      box.appendChild(table);
      if (list.length > 1) { const all = document.createElement("button"); all.className = "danger"; all.textContent = "Déconnecter tous les appareils"; all.style.marginTop = "6px"; all.onclick = () => { if (confirm(window.RtkcI18n ? window.RtkcI18n.t("Déconnecter tous les appareils ? Chacun devra redonner le mot de passe.") : "Déconnecter tous les appareils ? Chacun devra redonner le mot de passe.")) out({ all: true }); }; box.appendChild(all); }
    } catch (e) { box.textContent = "Liste indisponible."; }
  }

  async function loadHistory() {
    const box = root() && root().querySelector("#syhistory"); if (!box) return;
    try {
      const response = await fetch("api/update", { cache: "no-store" });
      if (!response.ok) throw new Error("lecture refusée");
      const state = await response.json();
      if (!Array.isArray(state.history)) throw new Error("réponse invalide");
      const warning = state.history_error ? "Historique illisible." :
        state.history_partial ? "Liste partielle : les fichiers les plus récents peuvent manquer." : "";
      box.textContent = warning;
      const detail = document.createElement("p");
      detail.textContent = "Au plus 8 fichiers, classés par date de modification (pas par date d’installation).";
      box.appendChild(detail);
      if (!state.history.length && !warning) box.appendChild(document.createTextNode("Aucun historique enregistré."));
      const list = document.createElement("ul");
      for (const name of state.history.slice(0, 8)) {
        const item = document.createElement("li"); item.textContent = String(name); list.appendChild(item);
      }
      box.appendChild(list);
    } catch (error) {
      box.textContent = "Historique indisponible : la lecture n’a pas abouti.";
    }
  }

  async function load() {
    try {
      S.info = await fetch("api/system", { cache: "no-store" }).then((r) => r.json());
    } catch (e) { /* injoignable */ }
    const a = document.activeElement;
    if (!(a && root().contains(a))) render();
    loadHistory();
  }

  function init() {
    if (!root()) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    render(); load(); loadOs();
    setInterval(load, 60000);
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
