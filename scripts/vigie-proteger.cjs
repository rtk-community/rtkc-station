// SPDX-License-Identifier: AGPL-3.0-or-later
// Serveur d’essai neuf, isolé sur la boucle locale. Exercer les refus de session avec l’option active.
module.exports = async function proteger(ctx, base, password) {
  const assert = require('node:assert/strict');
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
