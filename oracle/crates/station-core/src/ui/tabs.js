/*
 * Station de RTK Community : onglets de la page (décision du propriétaire, 11/11/2026) — État · Réglages ·
 * Enregistrements · Flux · Diagnostics · Système. L'onglet Hub disparaît (la liaison, la correction
 * suggérée et les conseils vont dans Réglages › Station) ; Récepteur et Machine vont dans Système.
 * Chaque bloc porte `data-tab` ; seul l'onglet choisi est montré (classe `tab-off`).
 *
 * Sous-onglets (une page ne doit pas dépasser environ un écran et demi) : un onglet qui en a
 * montre sous la barre une rangée d'onglets (même composant que les récepteurs de l'État, flèches
 * gauche/droite, Début, Fin) ; les blocs et parties de blocs portent `data-sub` (une ou plusieurs
 * valeurs séparées par des espaces) et seuls ceux du sous-onglet choisi sont montrés (règle CSS,
 * donc aussi après chaque nouveau rendu des modules). Adresse : `#flux/qualite`. Les modules aux
 * sous-onglets variables (Réglages : un par récepteur) les déclarent par RtkcTabs.setSubs ;
 * ils sont prévenus du changement par l'événement `rtkc:sub`.
 *
 * Anciennes adresses : #hub → Réglages › Station ; #recepteur → Système › Récepteur ;
 * #machine, #surveillance → Système › Machine ; #diagnostics → Diagnostics ; #journaux →
 * Diagnostics › Journaux. Pastilles : diagnostics des agents et alertes de la machine.
 */
(function () {
  'use strict';
  const TABS = [
    ["etat", "État"], ["reglages", "Réglages"], ["enregistrements", "Enregistrements"], ["flux", "Flux"], ["agents", "Diagnostics"], ["systeme", "Système"],
  ];
  // Sous-onglets fixes ; Réglages les déclare lui-même (un par récepteur).
  const SUBS = {
    flux: [["comparaison", "Comparaison"], ["qualite", "Qualité du signal"], ["disponibilite", "Disponibilité"], ["detail", "Détail par récepteur"]],
    agents: [["bilan", "Bilan"], ["recepteur", "Récepteurs"], ["reseau", "Réseau"], ["machine", "Micro-ordinateur"], ["journaux", "Journaux"]],
    systeme: [["machine", "Machine"], ["programme", "Programme"], ["recepteur", "Récepteurs"], ["maj", "Mises à jour"], ["sauvegardes", "Sauvegardes"], ["disques", "Disques et données"], ["arret", "Arrêt et redémarrage"]],
  };
  const KEY = "rtkc.tab";
  // Pictogrammes des sections (SVG en ligne, couleurs de série de la charte commune).
  const ICON = {
    etat: ["--s3", '<path d="M3 12h4l3-7 4 14 3-7h4"/>'],
    reglages: ["--s1", '<circle cx="12" cy="12" r="3"/><path d="M12 2v3M12 19v3M2 12h3M19 12h3M4.9 4.9l2.1 2.1M17 17l2.1 2.1M4.9 19.1 7 17M17 7l2.1-2.1"/>'],
    enregistrements: ["--s4", '<path d="M4 5h16v14H4z"/><path d="M8 9h8M8 13h5"/>'],
    flux: ["--s1", '<path d="M3 17l5-6 4 4 8-9"/><path d="M15 6h5v5"/>'],
    agents: ["--s2", '<circle cx="11" cy="11" r="6"/><path d="M20 20l-4.5-4.5"/>'],
    systeme: ["--s3", '<rect x="4" y="4" width="16" height="12" rx="1"/><path d="M8 20h8M12 16v4"/>'],
  };
  const icon = (id) => ICON[id] ? `<svg class="ti" viewBox="0 0 24 24" aria-hidden="true" style="color:var(${ICON[id][0]})" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">${ICON[id][1]}</svg>` : "";
  // Onglets comme le menu du hub (.nav) : texte gras, onglet ouvert souligné de bleu ; dans la
  // barre supérieure. Sur un téléphone, la rangée passe sur deux lignes (rien de caché à droite).
  const CSS = `
  .tabbar { display: flex; flex-wrap: wrap; gap: 0; margin: 0; padding: 0; background: none; border: 0; }
  header.top .tabbar { order: 2; }
  .tabbar button { flex: none; display: inline-flex; align-items: center; gap: 6px; padding: 12px 12px 9px; border: 0; border-bottom: 3px solid transparent;
    background: none; color: var(--ink-2); font: inherit; font-size: 14px; font-weight: 600; white-space: nowrap; cursor: pointer; }
  .tabbar .ti { width: 17px; height: 17px; flex: none; }
  .tabbar button[hidden], .tabbar .b[hidden] { display: none; }
  .tabbar button:hover { background: var(--hover); color: var(--ink); }
  .tabbar button[aria-selected="true"] { color: var(--ink); border-bottom-color: var(--tab-on); }
  .tabbar button:focus-visible { outline: 2px solid var(--accent); outline-offset: -2px; }
  .tabbar .b { min-width: 18px; padding: 0 5px; border-radius: 9px; font-size: 11px; line-height: 17px; text-align: center; color: #fff; font-weight: 600; }
  .tabbar .b.warn { background: var(--warn); color: #1a1100; } .tabbar .b.error { background: var(--crit); } .tabbar .b.info { background: var(--accent); }
  @media (max-width: 700px) { header.top .tabbar { order: 5; flex: 1 0 100%; margin: 0 -14px; padding: 0 6px; border-top: 1px solid var(--border); } .tabbar button { padding: 10px 9px 7px; font-size: 13.5px; } }
  .tab-off { display: none !important; }
  .subbar { margin: 0 0 14px; }
  .subbar .rtabs { padding: 4px 6px; border-bottom: 0; background: var(--surface-2); border: 1px solid var(--border); border-radius: var(--radius); }
  .subbar .rtabs button { min-height: 34px; padding: 5px 12px; font-size: 13.5px; }
  `;

  let current = null, bar = null;
  const blocks = (id) => Array.from(document.querySelectorAll(`[data-tab="${id}"]`));
  const store = { get() { try { return localStorage.getItem(KEY); } catch (e) { return null; } }, set(v) { try { localStorage.setItem(KEY, v); } catch (e) { /* stockage indisponible */ } },
    raw(k) { try { return localStorage.getItem(k); } catch (e) { return null; } }, rawset(k, v) { try { localStorage.setItem(k, v); } catch (e) { /* stockage indisponible */ } } };
  const visible = () => TABS.map(([id]) => id);

  const ALIAS = { diagnostics: "agents", journaux: "agents/journaux", machine: "systeme/machine", surveillance: "systeme/machine", recepteur: "systeme/recepteur", hub: "reglages/station" };
  const SUBKEY = "rtkc.sub.";
  let sub = {}, subbar = null, subcss = null;

  function subsOf(id) { return SUBS[id] || null; }
  // Rangée de sous-onglets sous la barre principale, et règle CSS qui cache les autres parties.
  function drawSubs() {
    const list = subsOf(current);
    if (!subbar) return;
    subbar.hidden = !list;
    if (!list) { subcss.textContent = ""; return; }
    let cur = sub[current];
    if (!list.some(([k]) => k === cur)) { cur = store.raw(SUBKEY + current); if (!list.some(([k]) => k === cur)) cur = list[0][0]; sub[current] = cur; }
    subbar.innerHTML = `<div class="rtabs" role="tablist" aria-label="Sous-sections">${list.map(([k, l]) => `<button type="button" role="tab" data-s="${k}" aria-selected="${k === cur}" tabindex="${k === cur ? 0 : -1}">${l}</button>`).join("")}</div>`;
    const t = current;
    subcss.textContent = `[data-tab="${t}"][data-sub]:not([data-sub~="${cur}"]), [data-tab="${t}"] [data-sub]:not([data-sub~="${cur}"]) { display: none !important; }`;
    // Placée juste avant le premier bloc visible de l'onglet.
    const first = blocks(t)[0];
    if (first && subbar.nextElementSibling !== first) first.before(subbar);
  }
  function setSub(k, push, focus) {
    sub[current] = k;
    store.rawset(SUBKEY + current, k);
    drawSubs();
    if (push) history.replaceState(null, "", "#" + current + "/" + k);
    document.dispatchEvent(new CustomEvent("rtkc:sub", { detail: { tab: current, sub: k } }));
    if (focus) { const b = subbar.querySelector(`[data-s="${k}"]`); if (b) b.focus(); }
    setTimeout(() => window.dispatchEvent(new Event("resize")), 30);
  }

  function show(id, push) {
    id = ALIAS[id] || id;
    let want = null;
    if (id.includes("/")) [id, want] = id.split("/", 2);
    id = ALIAS[id] && !ALIAS[id].includes("/") ? ALIAS[id] : id;
    if (!TABS.some(([t]) => t === id) || !visible().includes(id)) id = "etat";
    const changed = current !== null && current !== id;
    current = id;
    if (want) { sub[id] = want; store.rawset(SUBKEY + id, want); }
    for (const [t] of TABS) for (const el of blocks(t)) {
      el.classList.toggle("tab-off", t !== id);
      // Fondu court à l'arrivée sur un onglet (coupé par « réduire les animations »).
      el.classList.remove("tab-in");
      if (changed && t === id) { void el.offsetWidth; el.classList.add("tab-in"); }
    }
    if (bar) bar.querySelectorAll("button").forEach((b) => {
      const on = b.dataset.t === id;
      b.setAttribute("aria-selected", on ? "true" : "false");
      b.tabIndex = on ? 0 : -1;
    });
    store.set(id);
    drawSubs();
    const h = subsOf(id) || want ? "#" + id + "/" + (sub[id] || want) : "#" + id;
    if ((push || want) && location.hash !== h) history.replaceState(null, "", h);
    if (subsOf(id)) document.dispatchEvent(new CustomEvent("rtkc:sub", { detail: { tab: id, sub: sub[id] } }));
    // Les graphiques se dessinent à la taille de leur cadre : on les redessine une fois visibles.
    setTimeout(() => window.dispatchEvent(new Event("resize")), 30);
  }

  // Sous-onglets déclarés par un module (Réglages : un par récepteur, Station, Avancé).
  window.RtkcTabs = {
    setSubs(tab, list, preferred) {
      const before = JSON.stringify(SUBS[tab] || null);
      SUBS[tab] = list && list.length ? list : undefined;
      if (preferred && !sub[tab] && list.some(([k]) => k === preferred)) sub[tab] = preferred;
      if (tab === current && before !== JSON.stringify(SUBS[tab] || null)) drawSubs();
    },
    sub(tab) { return sub[tab] || null; },
    go(tab, s) { show(s ? tab + "/" + s : tab, true); },
  };

  function badge(id, n, level) {
    const b = bar && bar.querySelector(`button[data-t="${id}"] .b`);
    if (!b) return;
    b.hidden = !n;
    b.textContent = n ? String(n) : "";
    b.className = "b " + (level === "critical" ? "error" : level === "warning" ? "warn" : "info");
  }

  // Une seule pastille, sur Diagnostics : constats des agents et alertes de la machine, chaque
  // problème compté une fois. Les alertes sont aussi données à l'État (window.RtkcAlerts).
  async function poll() {
    const worst = (xs) => xs.some((l) => l === "critical") ? "critical" : xs.some((l) => l === "warning") ? "warning" : "info";
    let d = null, al = null;
    try { const a = await fetch("api/agents", { cache: "no-store" }); if (a.ok) d = (await a.json()).diagnoses || []; } catch (e) { /* hors ligne : la page le dit déjà */ }
    try { const m = await fetch("api/monitor", { cache: "no-store" }); if (m.ok) al = (await m.json()).alerts || []; } catch (e) { /* idem */ }
    if (al) window.RtkcAlerts = al;
    if (d === null && al === null) return;
    const text = (x) => String(x.message || x.title || x.summary || "").toLowerCase();
    const extra = (al || []).filter((a) => !(d || []).some((x) => text(x).includes(text(a).slice(0, 24))));
    const all = [...(d || []), ...extra];
    badge("agents", all.length, worst(all.map((x) => x.level)));
    badge("systeme", 0, "info");
    document.dispatchEvent(new CustomEvent("rtkc:alerts"));
  }

  function init() {
    if (!document.querySelector("[data-tab]")) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    bar = document.createElement("nav");
    bar.className = "tabbar";
    bar.setAttribute("role", "tablist");
    bar.setAttribute("aria-label", "Sections de la station");
    bar.innerHTML = TABS.map(([id, label]) => `<button type="button" role="tab" data-t="${id}" aria-selected="false" tabindex="-1">${icon(id)}${label}<span class="b" hidden></span></button>`).join("");
    const top = document.querySelector("header.top");
    const header = top ? null : document.querySelector("body > header");
    if (top) {
      // Barre supérieure comme celle du hub : les onglets après la marque.
      const brand = top.querySelector(".brand");
      if (brand) brand.after(bar); else top.prepend(bar);
    } else if (header) {
      // Master : en-tête collant pleine largeur, la barre se colle juste dessous.
      bar.classList.add("wide");
      header.after(bar);
      const fit = () => document.documentElement.style.setProperty("--tabs-top", header.offsetHeight + "px");
      fit(); window.addEventListener("resize", fit);
    } else {
      const h = document.querySelector("main > header");
      if (h) h.after(bar); else document.body.prepend(bar);
    }
    bar.addEventListener("click", (ev) => { const b = ev.target.closest("button[data-t]"); if (b) { show(b.dataset.t, true); window.scrollTo({ top: 0 }); } });
    bar.addEventListener("keydown", (ev) => {
      if (ev.key !== "ArrowRight" && ev.key !== "ArrowLeft") return;
      const ids = visible(), i = ids.indexOf(current);
      const next = ids[(i + (ev.key === "ArrowRight" ? 1 : ids.length - 1)) % ids.length];
      show(next, true);
      const b = bar.querySelector(`button[data-t="${next}"]`); if (b) b.focus();
      ev.preventDefault();
    });
    subbar = document.createElement("div"); subbar.className = "subbar"; subbar.hidden = true;
    subcss = document.createElement("style"); document.head.appendChild(subcss);
    subbar.addEventListener("click", (ev) => { const b = ev.target.closest("button[data-s]"); if (b) setSub(b.dataset.s, true); });
    subbar.addEventListener("keydown", (ev) => {
      const list = subsOf(current); if (!list) return;
      const ks = list.map(([k]) => k), i = ks.indexOf(sub[current]);
      const k = { ArrowRight: 1, ArrowLeft: -1 }[ev.key];
      if (k) { setSub(ks[(i + k + ks.length) % ks.length], true, true); ev.preventDefault(); }
      else if (ev.key === "Home") { setSub(ks[0], true, true); ev.preventDefault(); }
      else if (ev.key === "End") { setSub(ks[ks.length - 1], true, true); ev.preventDefault(); }
    });
    window.addEventListener("hashchange", () => show(location.hash.slice(1), false));
    show(location.hash.slice(1) || store.get() || "etat", false);
    document.dispatchEvent(new CustomEvent("rtkc:tabs"));
    poll(); setInterval(poll, 20000);
  }

  window.RtkcTabIcon = icon;
  if (window.RtkcI18n) window.RtkcI18n.add("en", {
    "État": "Status", "Flux": "Streams", "Diagnostics": "Diagnostics", "Machine": "Machine", "Hub": "Hub", "Réglages": "Settings",
    "Enregistrements": "Recordings", "Récepteur": "Receiver", "Système": "System",
    "Sections de la station": "Station sections", "Sous-sections": "Subsections",
    "Comparaison": "Comparison", "Qualité du signal": "Signal quality", "Disponibilité": "Availability", "Détail par récepteur": "Per receiver",
    "Bilan": "Summary", "Récepteurs": "Receivers", "Réseau": "Network", "Micro-ordinateur": "Computer", "Journaux": "Logs",
    "Mises à jour": "Updates", "Programme": "Program", "Disques et données": "Disks and data", "Arrêt et redémarrage": "Shutdown and restart",
  });
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();
