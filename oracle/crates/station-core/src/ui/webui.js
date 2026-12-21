/*
 * Station de RTK Community : « Interface web du récepteur » (onglet Récepteur). Un mosaic-X5 branché en
 * USB a sa page de configuration à 192.168.3.1, que seule la station voit : la station ouvre un
 * relais (port 8091) pour l'adresse qui le demande, 30 min au plus, par un utilisateur connecté.
 * Un récepteur en réseau se joint aussi par son adresse.
 */
(function () {
  'use strict';
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const root = () => document.getElementById("rcvweb");
  let S = { st: null, msg: null, targets: [] };

  function render() {
    const el = root(); if (!el) return;
    const st = S.st || {};
    const link = st.open ? `${location.protocol === "https:" ? "http:" : location.protocol}//${location.hostname}:${st.port}/` : "";
    el.innerHTML = `<h3>Interface web du récepteur</h3>
      <p style="color:var(--muted);margin:0 0 8px;font-size:.9rem">Septentrio mosaic-X5 (et autres récepteurs à page web) : la page de configuration du récepteur, ouverte depuis votre navigateur à travers la station. Branché en USB, le mosaic est à 192.168.3.1 ; en réseau, à son adresse. Le relais ne sert que votre adresse et se referme seul au bout de 30 min.</p>
      ${st.open ? `<p><b>Ouvert</b> vers ${esc(st.target)} pour ${esc(st.client)}, encore ${Math.ceil((st.remaining_s || 0) / 60)} min : <a href="${esc(link)}" target="_blank" rel="noopener">${esc(link)}</a></p>` : ""}
      <div style="display:flex;gap:8px;flex-wrap:wrap;align-items:end">
        <label style="display:flex;flex-direction:column;font-size:.85rem;color:var(--muted)">Récepteur<select id="wutarget" style="font:inherit;padding:5px 8px;border-radius:8px">${S.targets.map(([v, l]) => `<option value="${esc(v)}">${esc(l)}</option>`).join("")}</select></label>
        <button id="wuopen" style="font:inherit;padding:5px 12px;border-radius:9px">${st.open ? "Rouvrir" : "Ouvrir l'interface"}</button>
        ${st.open ? `<button id="wuclose" style="font:inherit;padding:5px 12px;border-radius:9px">Fermer</button>` : ""}
      </div>
      ${S.msg ? `<p style="color:${S.msg.err ? "var(--err)" : "var(--ok)"}">${esc(S.msg.text)}</p>` : ""}
      <p style="color:var(--muted);font-size:.82rem;margin:6px 0 0">Ce que vous changez dans cette page s'applique directement au récepteur. La station n'y écrit rien.</p>`;
    const $ = (id) => el.querySelector("#" + id);
    const post = async (path, body) => {
      const r = await fetch(path, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) });
      const b = await r.json().catch(() => ({}));
      if (!r.ok) throw new Error(b.error || `refus (${r.status})`);
      return b;
    };
    $("wuopen").onclick = async () => {
      try { S.st = await post("api/receiver/webui/open", { target: $("wutarget").value }); S.msg = { text: "Relais ouvert : suivez le lien." }; }
      catch (e) { S.msg = { text: e.message, err: true }; }
      render();
    };
    if ($("wuclose")) $("wuclose").onclick = async () => {
      try { S.st = await post("api/receiver/webui/close", {}); S.msg = { text: "Relais fermé." }; }
      catch (e) { S.msg = { text: e.message, err: true }; }
      render();
    };
  }

  async function load() {
    try {
      const cfg = await fetch("api/settings", { cache: "no-store" }).then((r) => r.json());
      S.targets = [["192.168.3.1:80", "mosaic branché en USB (192.168.3.1)"]];
      for (const p of cfg.pipelines || []) for (const i of p.inputs || []) {
        if (i.kind === "tcp" && i.address) { const h = i.address.split(":")[0]; S.targets.push([`${h}:80`, `récepteur ${p.id} : ${h}`]); }
      }
      S.st = await fetch("api/receiver/webui", { cache: "no-store" }).then((r) => r.json());
    } catch (e) { /* la page d'état signale déjà l'injoignabilité */ }
    render();
  }

  if (window.RtkcI18n) window.RtkcI18n.add("en", {
    "Interface web du récepteur": "Receiver web interface", "Ouvrir l'interface": "Open the interface", "Rouvrir": "Reopen", "Fermer": "Close",
    "Relais ouvert : suivez le lien.": "Relay open: follow the link.", "Relais fermé.": "Relay closed.", "Code requis.": "Code required.",
    "Ce que vous changez dans cette page s'applique directement au récepteur. La station n'y écrit rien.": "What you change on that page applies directly to the receiver. The station writes nothing to it.",
  });
  function init() { if (!root()) return; render(); load(); setInterval(() => { if (S.st && S.st.open) load(); }, 30000); }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
