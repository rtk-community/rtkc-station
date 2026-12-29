// SPDX-License-Identifier: AGPL-3.0-or-later
// Serveur d’essai neuf, isolé sur la boucle locale. Exercer les refus de session avec l’option active.
const assert = require('node:assert/strict');
module.exports = async function proteger(ctx, base, password) {
  assert.equal(new URL(base).hostname, '127.0.0.1');
  const post = async (path, data) => {
    const rep = await ctx.request.post(base + path, { data, headers: { origin: base } });
    assert.equal(rep.status(), 200, path);
  };
  await post('/api/login/setup', { password });
  await post('/api/login/local', { required: true });
  await post('/api/logout', {});
  const etat = await (await ctx.request.get(base + '/api/login')).json();
  assert.equal(etat.local_password, true);
  assert.equal(etat.logged_in, false);
};

// Dans une page déjà ouverte, les demandes vers `motif` arrivent à la vraie Station comme celles d’un visiteur
// relayé et sans session : c’est elle qui refuse, et la page doit le dire. Rend la fonction qui y met fin.
module.exports.sansSession = async function sansSession(page, base, motif) {
  assert.equal(new URL(base).hostname, '127.0.0.1');
  const passer = async (r) => {
    const q = r.request();
    const rep = await fetch(q.url(), { method: q.method(), body: q.postData() || undefined,
      headers: { 'content-type': 'application/json', origin: base, forwarded: 'for=192.0.2.1' } });
    assert.equal(rep.status, 401, q.url());
    await r.fulfill({ status: rep.status, contentType: 'application/json', body: await rep.text() });
  };
  await page.route(motif, passer);
  return () => page.unroute(motif, passer);
};
