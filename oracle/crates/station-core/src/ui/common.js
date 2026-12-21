/*
 * Station de RTK Community : thème (automatique, clair, sombre) et langue (français, anglais) communs aux
 * pages de la station. Chargé dans <head> : le thème s'applique avant le premier affichage.
 *
 * Traduction : le français est la langue source. En anglais, les nœuds texte et les attributs
 * (title, placeholder, aria-label, value des boutons) dont le texte figure dans le dictionnaire
 * sont remplacés, y compris dans le contenu ajouté plus tard (MutationObserver) ; les phrases
 * contenant des nombres passent par des motifs (PATTERNS).
 */
(function () {
  'use strict';
  var store = {
    get: function (k) { try { return localStorage.getItem(k); } catch (e) { return null; } },
    set: function (k, v) { try { localStorage.setItem(k, v); } catch (e) { /* indisponible */ } },
  };
  var root = document.documentElement;

  /* ---------- Thème ---------- */
  var THEMES = ['auto', 'light', 'dark'];
  function applyTheme(t) {
    if (t === 'light' || t === 'dark') root.setAttribute('data-theme', t); else root.removeAttribute('data-theme');
  }
  applyTheme(store.get('rtkc.theme') || 'auto');
  // Animations : même effet que le réglage « réduire les animations » de l'appareil (règle dans charte.css).
  function applyMotion(off) { if (off) root.setAttribute('data-motion', 'off'); else root.removeAttribute('data-motion'); }
  applyMotion(store.get('rtkc.animations') === 'off');

  /* ---------- Langue ---------- */
  var DICT = { en: {} /* rempli par i18n-en.js (dictionnaire généré) */ };
  var PATTERNS = { en: [] };
  var lang = store.get('rtkc.lang') || ((navigator.language || 'fr').slice(0, 2) === 'fr' ? 'fr' : 'en');
  if (lang !== 'fr' && lang !== 'en') lang = 'fr';
  root.setAttribute('lang', lang);

  function norm(s) { return s.replace(/\s+/g, ' ').trim(); }
  function tr(text) {
    if (lang === 'fr' || !text) return text;
    var key = norm(text);
    if (!key) return text;
    var d = DICT[lang] || {};
    var out = d[key];
    if (out === undefined) {
      var ps = PATTERNS[lang] || [];
      for (var i = 0; i < ps.length; i++) {
        var m = key.match(ps[i][0]);
        // Les parties reprises ($1…) sont traduites à leur tour si le dictionnaire les connaît.
        if (m) { out = ps[i][1].replace(/\$(\d)/g, function (_, n) { var g = m[+n] || '', t = d[norm(g)]; return t === undefined ? g : t; }); break; }
      }
    }
    if (out === undefined) return text;
    // Garde les espaces de bord du texte d'origine.
    var lead = text.match(/^\s*/)[0], trail = text.match(/\s*$/)[0];
    return lead + out + trail;
  }
  var ATTRS = ['title', 'placeholder', 'aria-label'];
  function translateNode(n) {
    if (lang === 'fr') return;
    if (n.nodeType === 3) {
      var p = n.parentNode;
      if (p && (p.nodeName === 'SCRIPT' || p.nodeName === 'STYLE' || p.nodeName === 'CODE' || p.nodeName === 'PRE')) return;
      var t = tr(n.nodeValue);
      if (t !== n.nodeValue) n.nodeValue = t;
      return;
    }
    if (n.nodeType !== 1 || n.hasAttribute('data-no-i18n')) return;
    for (var i = 0; i < ATTRS.length; i++) {
      var a = n.getAttribute(ATTRS[i]);
      if (a) { var ta = tr(a); if (ta !== a) n.setAttribute(ATTRS[i], ta); }
    }
    if (n.nodeName === 'INPUT' && (n.type === 'button' || n.type === 'submit') && n.value) n.value = tr(n.value);
    for (var c = n.firstChild; c; c = c.nextSibling) translateNode(c);
  }
  /* ---------- Connexion : un mot de passe, donné une fois, jusqu'à « Se déconnecter » ---------- */
  // Décision du propriétaire (11/11/2026, choix A) : plus de code d'action ni de code TOTP par geste.
  // Une opération refusée faute de connexion (401 login_required / login_setup_required) ouvre la
  // fenêtre de connexion (ou de création du mot de passe à la première visite), puis est renvoyée
  // d'elle-même : les pages n'ont rien à faire.
  var login = null;
  var nativeFetch = window.fetch;
  var asking = null;
  var sessionBtn = null;
  function el(tag, text, cls) {
    var e = document.createElement(tag);
    if (text) e.textContent = text;
    if (cls) e.className = cls;
    return e;
  }
  function t(x) { return tr(x); }
  function refreshLogin() {
    if (!nativeFetch) return Promise.resolve(null);
    return nativeFetch.call(window, 'api/login', { cache: 'no-store' })
      .then(function (r) { return r.ok ? r.json() : null; })
      .then(function (v) { if (v) { login = v; root.setAttribute('data-auth', v.logged_in ? 'session' : 'none'); chip(); } return v; })
      .catch(function () { return null; });
  }
  var DCSS = '#login-dlg{border:1px solid var(--line,#8886);border-radius:14px;padding:0;background:var(--card,#fff);color:var(--ink,#111);max-width:min(420px,calc(100vw - 32px));width:100%}' +
    '#login-dlg::backdrop{background:rgba(0,0,0,.45)}#login-dlg form{display:flex;flex-direction:column;gap:10px;padding:18px 20px}' +
    '#login-dlg h2{margin:0;font-size:1.15rem}#login-dlg p{margin:0;color:var(--muted,#666);font-size:.92rem;line-height:1.45}' +
    '#login-dlg label{display:flex;flex-direction:column;gap:4px;font-size:.9rem}#login-dlg input{font:inherit;padding:8px 10px;border-radius:8px;border:1px solid var(--muted,#888);background:var(--bg,#fff);color:var(--ink,#111)}' +
    '#login-dlg .err{color:var(--err,#c33);min-height:1.2em;font-size:.9rem}#login-dlg .acts{display:flex;gap:8px;justify-content:flex-end;flex-wrap:wrap}' +
    '#login-dlg button{font:inherit;padding:8px 14px;border-radius:10px;border:1px solid var(--muted,#888);background:none;color:inherit;cursor:pointer}#login-dlg button.main{background:var(--accent,#2c6e8f);border-color:var(--accent,#2c6e8f);color:#fff;font-weight:600}';
  // Fenêtre de connexion ou de création du mot de passe ; rend vrai une fois connecté.
  function ask(kind) {
    if (asking) return asking;
    asking = new Promise(function (resolve) {
      if (!document.getElementById('login-css')) { var st = el('style'); st.id = 'login-css'; st.textContent = DCSS; document.head.appendChild(st); }
      var setup = kind === 'setup';
      var d = el('dialog'); d.id = 'login-dlg';
      var f = el('form'); f.method = 'dialog';
      f.appendChild(el('h2', t(setup ? 'Choisir le mot de passe de la station' : 'Se connecter à la station')));
      f.appendChild(el('p', t(setup
        ? "Première visite : choisissez le mot de passe qui protégera les changements (8 caractères au moins). Il sera demandé une fois par appareil, jusqu'à « Se déconnecter »."
        : "Mot de passe de la station : il n'est demandé qu'une fois sur cet appareil, jusqu'à « Se déconnecter » (en haut à droite).")));
      var l1 = el('label', t(setup ? 'Mot de passe' : 'Mot de passe de la station'));
      var p1 = el('input'); p1.type = 'password'; p1.required = true; p1.autocomplete = setup ? 'new-password' : 'current-password'; if (setup) p1.minLength = 8; l1.appendChild(p1); f.appendChild(l1);
      var p2 = null;
      if (setup) { var l2 = el('label', t('Mot de passe, encore')); p2 = el('input'); p2.type = 'password'; p2.required = true; p2.minLength = 8; p2.autocomplete = 'new-password'; l2.appendChild(p2); f.appendChild(l2); }
      if (!setup) {
        // « Mot de passe oublié ? » : il est gardé haché, on ne le retrouve pas, on le remplace.
        var fg = el('details'); fg.appendChild(el('summary', t('Mot de passe oublié ?')));
        fg.appendChild(el('p', t("Sur la machine de la station (toujours possible) : « sudo rtkc-station --reset-password ». La commande demande le nouveau mot de passe, ou en génère un et l'affiche une fois ; tous les appareils sont déconnectés.")));
        if (login && login.forgot_email) {
          fg.appendChild(el('p', t("Par courriel : un lien valable 30 minutes, à usage unique, envoyé à l'adresse des alertes de la station.")));
          var mail = el('button', t('Recevoir le lien par courriel')); mail.type = 'button';
          mail.onclick = function () {
            mail.disabled = true;
            nativeFetch.call(window, 'api/login/forgot', { method: 'POST', headers: { 'content-type': 'application/json' }, body: '{}' })
              .then(function (r) { return r.json().catch(function () { return {}; }); })
              .then(function (b) { msg.textContent = t(b.message || b.error || ''); mail.disabled = false; }, function () { msg.textContent = t('station injoignable'); mail.disabled = false; });
          };
          fg.appendChild(mail);
        } else {
          fg.appendChild(el('p', t("Le courriel des alertes n'est pas réglé : seule la voie de la machine est possible.")));
        }
        f.appendChild(fg);
      }
      var msg = el('div', '', 'err'); msg.setAttribute('role', 'alert'); f.appendChild(msg);
      var acts = el('div', '', 'acts');
      var later = el('button', t(setup ? 'Plus tard' : 'Annuler')); later.type = 'button';
      var go = el('button', t(setup ? 'Enregistrer et se connecter' : 'Se connecter'), 'main'); go.type = 'submit';
      acts.appendChild(later); acts.appendChild(go); f.appendChild(acts); d.appendChild(f);
      document.body.appendChild(d);
      var done = function (ok) { try { d.close(); } catch (e) { /* déjà fermée */ } d.remove(); asking = null; resolve(ok); };
      later.onclick = function () { done(false); };
      d.addEventListener('cancel', function (e) { e.preventDefault(); done(false); });
      f.onsubmit = function (e) {
        e.preventDefault();
        if (setup && p1.value !== p2.value) { msg.textContent = t('Les deux mots de passe diffèrent.'); return; }
        go.disabled = true; msg.textContent = '';
        nativeFetch.call(window, setup ? 'api/login/setup' : 'api/login', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ password: p1.value }) })
          .then(function (r) { return r.json().catch(function () { return {}; }).then(function (b) { return { ok: r.ok, b: b }; }); })
          .then(function (x) {
            go.disabled = false;
            if (x.ok) { login = x.b; root.setAttribute('data-auth', 'session'); chip(); done(true); return; }
            msg.textContent = t(x.b.error || 'Connexion refusée.');
            if (x.b.code === 'login_exists') { setup = false; }
          }, function () { go.disabled = false; msg.textContent = t('station injoignable'); });
      };
      if (lang !== 'fr') translateNode(d);
      d.showModal();
      p1.focus();
    });
    return asking;
  }
  // Lien « mot de passe oublié » reçu par courriel : #reinitialiser=<jeton>.
  function resetFromLink() {
    var m = /^#reinitialiser=([0-9a-f]{20,80})$/.exec(location.hash);
    if (!m) return;
    if (!document.getElementById('login-css')) { var st = el('style'); st.id = 'login-css'; st.textContent = DCSS; document.head.appendChild(st); }
    var d = el('dialog'); d.id = 'login-dlg';
    var f = el('form'); f.method = 'dialog';
    f.appendChild(el('h2', t('Nouveau mot de passe de la station')));
    f.appendChild(el('p', t('Lien à usage unique, valable 30 minutes. Tous les appareils connectés seront déconnectés.')));
    var l1 = el('label', t('Nouveau mot de passe (8 caractères au moins)')); var p1 = el('input'); p1.type = 'password'; p1.required = true; p1.minLength = 8; p1.autocomplete = 'new-password'; l1.appendChild(p1); f.appendChild(l1);
    var l2 = el('label', t('Mot de passe, encore')); var p2 = el('input'); p2.type = 'password'; p2.required = true; p2.minLength = 8; p2.autocomplete = 'new-password'; l2.appendChild(p2); f.appendChild(l2);
    var msg = el('div', '', 'err'); msg.setAttribute('role', 'alert'); f.appendChild(msg);
    var acts = el('div', '', 'acts'); var go = el('button', t('Remplacer le mot de passe'), 'main'); go.type = 'submit'; acts.appendChild(go); f.appendChild(acts);
    d.appendChild(f); document.body.appendChild(d);
    f.onsubmit = function (e) {
      e.preventDefault();
      if (p1.value !== p2.value) { msg.textContent = t('Les deux mots de passe diffèrent.'); return; }
      go.disabled = true;
      nativeFetch.call(window, 'api/login/reset', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ token: m[1], password: p1.value }) })
        .then(function (r) { return r.json().catch(function () { return {}; }).then(function (b) { return { ok: r.ok, b: b }; }); })
        .then(function (x) {
          go.disabled = false;
          if (x.ok) { history.replaceState(null, '', location.pathname); d.close(); d.remove(); refreshLogin(); return; }
          msg.textContent = t(x.b.error || 'Refusé.');
        }, function () { go.disabled = false; msg.textContent = t('station injoignable'); });
    };
    if (lang !== 'fr') translateNode(d);
    d.showModal();
  }
  function needs(code) { return code === 'login_required' || code === 'login_setup_required'; }
  if (nativeFetch) window.fetch = function (input, init) {
    var self = this, args = arguments;
    var url = String((input && input.url) || input || '');
    return nativeFetch.apply(self, args).then(function (r) {
      if (r.status !== 401 || /api\/login/.test(url)) return r;
      return r.clone().json().catch(function () { return {}; }).then(function (b) {
        if (!needs(b.code)) return r;
        return ask(b.code === 'login_setup_required' ? 'setup' : 'login').then(function (ok) {
          return ok ? nativeFetch.apply(self, args) : r;
        });
      });
    });
  };
  function chip() {
    if (!sessionBtn) return;
    var on = !!(login && login.logged_in);
    sessionBtn.hidden = !login || (!on && !login.configured);
    sessionBtn.textContent = on ? (lang === 'fr' ? 'Se déconnecter' : 'Sign out') : (lang === 'fr' ? 'Se connecter' : 'Sign in');
    sessionBtn.title = on
      ? (lang === 'fr' ? "Connecté sur cet appareil : le mot de passe n'est plus demandé. « Se déconnecter » le redemandera." : 'Signed in on this device: the password is not asked again. "Sign out" asks for it again.')
      : (lang === 'fr' ? 'Les changements demandent le mot de passe de la station.' : 'Changes need the station password.');
  }
  function toggleSession() {
    if (login && login.logged_in) {
      nativeFetch.call(window, 'api/logout', { method: 'POST' }).then(function () {
        return refreshLogin();
      }).then(function (v) { if (v && v.read_protected) location.reload(); });
    } else ask('login');
  }
  function start() {
    if (lang !== 'fr') {
      translateNode(document.body);
      new MutationObserver(function (ms) {
        for (var i = 0; i < ms.length; i++) {
          var m = ms[i];
          if (m.type === 'characterData') translateNode(m.target);
          else for (var j = 0; j < m.addedNodes.length; j++) translateNode(m.addedNodes[j]);
        }
      }).observe(document.body, { childList: true, subtree: true, characterData: true });
    }
    if (/^#reinitialiser=/.test(location.hash)) { resetFromLink(); return; }
    // Première visite : créer le mot de passe ; lecture protégée : se connecter d'abord.
    refreshLogin().then(function (v) {
      if (!v) return;
      if (!v.configured && v.setup_allowed) ask('setup');
      else if (v.read_protected && !v.logged_in) ask('login').then(function (ok) { if (ok) location.reload(); });
    });
    // Commandes : thème et langue, en haut à droite.
    var bar = document.createElement('div');
    bar.className = 'prefs';
    bar.setAttribute('data-no-i18n', '');
    // Dans la barre supérieure (comme le hub) s'il y en a une, sinon en haut à droite.
    var host = document.getElementById('topctl');
    bar.style.cssText = host ? 'display:flex;gap:4px;align-items:center;flex-wrap:wrap' : 'position:fixed;top:8px;right:8px;display:flex;gap:4px;z-index:50';
    var css = 'font:600 13px var(--font,system-ui,sans-serif);min-height:30px;padding:3px 10px;border-radius:6px;border:1px solid color-mix(in srgb,var(--accent,#2a78d6) 45%,transparent);background:color-mix(in srgb,var(--accent,#2a78d6) 14%,var(--surface,transparent));color:var(--link,inherit);cursor:pointer';
    var tb = document.createElement('button');
    tb.type = 'button';
    tb.style.cssText = css;
    function themeLabel() {
      var t = store.get('rtkc.theme') || 'auto';
      tb.textContent = t === 'light' ? '☀' : t === 'dark' ? '☾' : '◐';
      tb.title = lang === 'fr' ? 'Thème : ' + ({ auto: 'automatique', light: 'clair', dark: 'sombre' })[t] + ' (cliquer pour changer)'
        : 'Theme: ' + ({ auto: 'automatic', light: 'light', dark: 'dark' })[t] + ' (click to change)';
      tb.setAttribute('aria-label', tb.title);
    }
    tb.onclick = function () {
      var t = store.get('rtkc.theme') || 'auto';
      var next = THEMES[(THEMES.indexOf(t) + 1) % THEMES.length];
      store.set('rtkc.theme', next);
      applyTheme(next);
      themeLabel();
    };
    themeLabel();
    var mb = document.createElement('button');
    mb.type = 'button';
    mb.id = 'motion-btn';
    mb.style.cssText = css;
    mb.textContent = '∿';
    function motionLabel() {
      var off = store.get('rtkc.animations') === 'off';
      mb.setAttribute('aria-pressed', off ? 'true' : 'false');
      mb.style.textDecoration = off ? 'line-through' : 'none';
      mb.title = lang === 'fr' ? (off ? 'Animations : arrêtées' : 'Animations : activées')
        : (off ? 'Animations: off' : 'Animations: on');
      mb.setAttribute('aria-label', mb.title);
    }
    mb.onclick = function () {
      var off = store.get('rtkc.animations') !== 'off';
      store.set('rtkc.animations', off ? 'off' : 'on');
      applyMotion(off);
      motionLabel();
    };
    motionLabel();
    var lb = document.createElement('button');
    lb.type = 'button';
    lb.style.cssText = css;
    lb.textContent = lang === 'fr' ? 'EN' : 'FR';
    lb.title = lang === 'fr' ? 'English' : 'Français';
    lb.onclick = function () { store.set('rtkc.lang', lang === 'fr' ? 'en' : 'fr'); location.reload(); };
    // Connexion : « Se connecter » / « Se déconnecter », toujours visible en haut.
    sessionBtn = document.createElement('button');
    sessionBtn.type = 'button';
    sessionBtn.id = 'action-logout';
    sessionBtn.style.cssText = css + ';font-weight:600';
    sessionBtn.hidden = true;
    sessionBtn.onclick = toggleSession;
    // Taille du texte, comme le hub (A− / A+), gardée dans ce navigateur.
    var zoom = function (d) {
      var z = Math.min(1.4, Math.max(0.85, (parseFloat(store.get('rtkc.zoom')) || 1) + d * 0.075));
      store.set('rtkc.zoom', String(z)); document.body.style.zoom = z;
    };
    var zm = document.createElement('button'), zp = document.createElement('button');
    zm.type = zp.type = 'button'; zm.style.cssText = zp.style.cssText = css;
    zm.textContent = 'A−'; zp.textContent = 'A+';
    zm.title = lang === 'fr' ? 'Texte plus petit' : 'Smaller text'; zp.title = lang === 'fr' ? 'Texte plus grand' : 'Larger text';
    zm.setAttribute('aria-label', zm.title); zp.setAttribute('aria-label', zp.title);
    zm.onclick = function () { zoom(-1); }; zp.onclick = function () { zoom(1); };
    if (store.get('rtkc.zoom')) document.body.style.zoom = store.get('rtkc.zoom');
    lb.setAttribute('aria-label', lb.title);
    bar.appendChild(tb);
    bar.appendChild(mb);
    bar.appendChild(lb);
    if (host) { bar.appendChild(zm); bar.appendChild(zp); }
    bar.appendChild(sessionBtn);
    (host || document.body).appendChild(bar);
    chip();
    setInterval(function () { if (!document.hidden) refreshLogin(); }, 60000);
  }
  /* ---------- Affichage sobre : transitions, squelettes de chargement, mise à jour sans clignotement ---------- */
  // Tout est coupé si l'utilisateur a demandé à son système de réduire les animations.
  var UI_CSS = [
    'button, a.btn, .tabbar button { transition: background-color .15s ease, border-color .15s ease, color .15s ease, box-shadow .15s ease, transform .08s ease; }',
    'button:active:not(:disabled) { transform: scale(.98); }',
    '.tab-in { animation: ui-in .18s ease-out; }',
    /* Onglets de récepteurs (État, Réglages) : bordure contrastée (3:1 au moins), onglet choisi plein (couleur d'accent, texte blanc), relié au contenu par un filet. */
    /* Onglets de récepteurs et sous-onglets : comme la bande de pages du hub (.nav2) — texte gras, onglet choisi plein (bleu des onglets, texte blanc). */
    '.rtabs-label { margin: 16px 0 6px; font-size: 12px; font-weight: 650; text-transform: uppercase; letter-spacing: .05em; color: var(--ink-2); }',
    '.rtabs { display: flex; flex-wrap: wrap; gap: 4px; padding: 4px 6px; background: var(--surface-2); border: 1px solid var(--border); border-radius: var(--radius, 8px); }',
    '.rtabs button { font: inherit; font-size: 14px; font-weight: 600; min-height: 40px; padding: 6px 14px; border-radius: 7px; border: 1px solid transparent; background: none; color: var(--ink-2); cursor: pointer; display: inline-flex; gap: 8px; align-items: center; text-align: left; }',
    '.rtabs button:hover { background: var(--hover); color: var(--ink); }',
    '.rtabs button[aria-selected="true"] { background: var(--tab-on); color: var(--tab-on-ink, #fff); }',
    '.rtabs button[aria-selected="true"] small { color: inherit; opacity: .9; }',
    '.rtabs button[aria-selected="true"] .dot { box-shadow: 0 0 0 2px #fff; }',
    '.rtabs button:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }',
    '.rtabs .rt-t small { display: block; color: var(--muted); font-size: 12px; font-weight: 400; }',
    /* Boutons comme ceux du hub (.btn) : secondaire teinté, principal plein. */
    'button.btn, a.btn { font: inherit; font-size: 13.5px; font-weight: 600; display: inline-flex; align-items: center; gap: 6px; padding: 5px 12px; min-height: 34px; border-radius: 6px; border: 1px solid color-mix(in srgb, var(--accent) 45%, transparent); background: color-mix(in srgb, var(--accent) 14%, var(--surface)); color: var(--link); cursor: pointer; text-decoration: none; }',
    /* Règle commune avec le hub : aucun bouton destructeur en rouge au repos ; le rouge seulement dans la confirmation (formulaire qui dit ce qui va s'arrêter). */
    'button.danger:not(form button):not(:disabled) { color: var(--ink) !important; background: var(--surface-2) !important; border-color: var(--border) !important; font-weight: 500 !important; }',
    /* État vide : pictogramme et une phrase (charte commune, .vide). */
    '@keyframes ui-in { from { opacity: 0; transform: translateY(4px); } }',
    '.skel-box { padding: 2px 0 6px; }',
    '.skel-box .sr { position: absolute; width: 1px; height: 1px; overflow: hidden; clip-path: inset(50%); white-space: nowrap; }',
    '.skel { display: block; height: .85em; margin: .6em 0; border-radius: 6px; background: linear-gradient(90deg, var(--line, #8883) 25%, color-mix(in srgb, var(--line, #8883) 35%, transparent) 37%, var(--line, #8883) 63%); background-size: 400% 100%; animation: ui-skel 1.4s ease infinite; }',
    '.skel.w40 { width: 40%; } .skel.w60 { width: 60%; } .skel.w80 { width: 80%; }',
    '.skel.bloc { height: 64px; border-radius: 10px; } .skel.graph { height: 120px; border-radius: 10px; }',
    '.skel-row { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 8px; }',
    '@keyframes ui-skel { 0% { background-position: 100% 50%; } 100% { background-position: 0 50%; } }',
    '@media (prefers-reduced-motion: reduce) { *, *::before, *::after { animation-duration: .01ms !important; animation-iteration-count: 1 !important; transition-duration: .01ms !important; scroll-behavior: auto !important; } .skel { animation: none; } }'
  ].join('\n');
  (function () { var st = document.createElement('style'); st.textContent = UI_CSS; document.head.appendChild(st); })();
  // Forme du futur contenu pendant le chargement : « tuiles » (rangée de blocs), « graphique », ou lignes de texte.
  function skeleton(kind, text) {
    var body = kind === 'tuiles' ? '<div class="skel-row"><i class="skel bloc"></i><i class="skel bloc"></i><i class="skel bloc"></i></div><i class="skel w80"></i><i class="skel w60"></i>'
      : kind === 'graphique' ? '<i class="skel w40"></i><i class="skel graph"></i><i class="skel w80"></i>'
      : '<i class="skel w80"></i><i class="skel w60"></i><i class="skel w40"></i>';
    return '<div class="skel-box" aria-busy="true"><span class="sr">' + (text || 'Lecture…') + '</span>' + body + '</div>';
  }
  // Met un bloc à jour sans le reconstruire : seuls les textes et attributs qui changent sont touchés.
  // Un volet ouvert le reste, une sélection ou un champ en cours de saisie ne sont pas perdus, et les
  // transitions CSS (barres, couleurs) jouent entre l'ancienne et la nouvelle valeur.
  function syncAttrs(x, y) {
    var i, a;
    for (i = x.attributes.length - 1; i >= 0; i--) {
      a = x.attributes[i].name;
      if (!y.hasAttribute(a) && !(a === 'open' && x.nodeName === 'DETAILS')) x.removeAttribute(a);
    }
    for (i = 0; i < y.attributes.length; i++) {
      a = y.attributes[i];
      if (a.name === 'open' && x.nodeName === 'DETAILS') continue;
      if (a.name === 'value' && x === document.activeElement) continue;
      if (x.getAttribute(a.name) !== a.value) x.setAttribute(a.name, a.value);
    }
  }
  function syncChildren(a, b) {
    var x = a.firstChild, y = b.firstChild, ny, nx;
    while (y) {
      ny = y.nextSibling;
      if (x && x.nodeType === y.nodeType && x.nodeName === y.nodeName && (x.nodeType !== 1 || x.getAttribute('data-key') === y.getAttribute('data-key'))) {
        if (x.nodeType === 1) { syncAttrs(x, y); syncChildren(x, y); }
        else if (x.nodeValue !== y.nodeValue) x.nodeValue = y.nodeValue;
        x = x.nextSibling;
      } else {
        a.insertBefore(y, x);
      }
      y = ny;
    }
    while (x) { nx = x.nextSibling; a.removeChild(x); x = nx; }
  }
  function morph(target, html) {
    if (!target) return;
    if (!target.firstChild) { target.innerHTML = html; return; }
    var t = document.createElement('template');
    t.innerHTML = html;
    syncChildren(target, t.content);
  }
  // Récepteur configuré mais débranché (toutes ses entrées « absent » ou suspendues, au moins une
  // absente) : tenu hors des vues principales tant que « afficher les récepteurs débranchés »
  // n'est pas coché (choix gardé dans ce navigateur, partagé par État et Flux).
  function unplugged(p) {
    var ins = (p && p.inputs) || [];
    return ins.some(function (i) { return i.state === 'absent'; }) && ins.every(function (i) { return i.state === 'absent' || i.state === 'disabled'; });
  }
  function showUnplugged(v) {
    if (v === undefined) return store.get('rtkc.unplugged') === '1';
    store.set('rtkc.unplugged', v ? '1' : '0');
    return v;
  }
  // Récepteurs montrés : tous si l'utilisateur l'a demandé ou si aucun n'est branché.
  function shownPipelines(ps) {
    ps = ps || [];
    if (showUnplugged()) return ps;
    var live = ps.filter(function (p) { return !unplugged(p); });
    return live.length ? live : ps;
  }
  // Adresse du hub saisie ou collée : tout ce qui est naturel est admis (192.0.2.8,
  // http://192.0.2.8, hub.exemple.fr, adresse du back-office copiée du navigateur) ; la station
  // en déduit l'adresse d'appairage et la vérifie (pairing::resolve). Seuls refus ici : rien de
  // saisi, ou un identifiant/mot de passe dans l'adresse.
  function hubAddress(v) {
    var t = String(v == null ? '' : v).trim();
    if (!t) return { err: "Indiquer l'adresse du hub, par exemple 192.0.2.8 ou hub.exemple.fr." };
    if (/^[a-z][a-z0-9+.-]*:\/\/[^/?#]*@/i.test(t) || /^[^/:?#]+(:[^/@?#]*)?@/.test(t)) return { err: "Pas d'identifiant ni de mot de passe dans l'adresse du hub." };
    if (/\s/.test(t)) return { err: 'Adresse « ' + t + ' » illisible : indiquer l\'adresse IP ou le nom du hub, par exemple 192.0.2.8.' };
    return { url: t };
  }
  // État vide : un pictogramme et une phrase (classe .vide de la charte commune).
  function vide(text, kind) {
    var paths = { liste: '<path d="M5 6h14M5 12h14M5 18h9"/>', fichier: '<path d="M6 3h8l4 4v14H6z"/><path d="M14 3v4h4"/>', ok: '<circle cx="12" cy="12" r="9"/><path d="M8 12.5l2.8 2.8L16 10"/>', lien: '<path d="M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1 1"/><path d="M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.7 5.7l1-1"/>' };
    return '<div class="vide"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">' + (paths[kind] || paths.liste) + '</svg><span>' + text + '</span></div>';
  }
  window.RtkcUI = { vide: vide, morph: morph, skeleton: skeleton, unplugged: unplugged, showUnplugged: showUnplugged, shownPipelines: shownPipelines, hubAddress: hubAddress };
  window.RtkcAuth = function () { return login && login.logged_in ? 'session' : 'none'; };
  window.RtkcLogin = { ask: ask, refresh: refreshLogin, state: function () { return login; } };
  window.RtkcI18n = {
    lang: function () { return lang; },
    t: tr,
    add: function (l, dict, patterns) {
      var d = DICT[l] || (DICT[l] = {});
      for (var k in dict) if (Object.prototype.hasOwnProperty.call(dict, k)) d[norm(k)] = dict[k];
      // Motif en texte (ancré ici) ou expression régulière déjà écrite (/^…$/, i18n-en.js).
      if (patterns) for (var i = 0; i < patterns.length; i++) {
        var p = patterns[i][0];
        (PATTERNS[l] || (PATTERNS[l] = [])).push([p instanceof RegExp ? p : new RegExp('^' + p + '$'), patterns[i][1]]);
      }
    },
  };
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start); else start();
})();
