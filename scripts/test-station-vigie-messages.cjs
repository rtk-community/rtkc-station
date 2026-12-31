// SPDX-License-Identifier: AGPL-3.0-or-later
// Exécute les rendus des pages Vigie avec des relevés simulés, sans navigateur ni serveur.
"use strict";
const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

const dir = process.argv[2] || join(__dirname, "../c_port/station-reseau/vigie");
const pages = {};
const ecoute = { addEventListener() {} };
const ctx = vm.createContext({
  VIGIE_GABARITS: {}, document: ecoute, window: ecoute, location: { hash: "" }, atob,
  localStorage: { getItem: () => null }
});
function charger(fichier) {
  vm.runInContext(readFileSync(join(dir, fichier), "utf8"), ctx, { filename: fichier });
}
charger("coquille.js");
ctx.Vigie.page = def => { pages[def.sous] = def.contenu; };
for (const fichier of ["flux-commun.js", "flux.js", "flux-detail.js", "etat-commun.js", "etat-liaisons.js", "etat-ciel.js"]) {
  charger(fichier);
}

const maintenant = Date.now();
function donnees() {
  return {
    status: {
      now_ms: maintenant,
      pipelines: [{
        id: "a", frames_out: 20, types: { 1005: { count: 10 }, 1077: { count: 10 } },
        inputs: [{ state: "receiving", frames: 20 }],
        outputs: [{ kind: "ntrip", state: "connected", bytes_sent: 1200, frames_sent: 10, mountpoint: "MONT" }]
      }, {
        id: "b", frames_out: 30, types: { 1097: { count: 30 } },
        inputs: [{ state: "receiving", frames: 30 }],
        outputs: [{ kind: "file", state: "writing", bytes_sent: 3800, frames_sent: 30 }]
      }]
    },
    vigie: { pipelines: [{ id: "a", label: "A" }, { id: "b", label: "B" }] },
    page: {
      hist: { chains: [
        { id: "a", t: [maintenant], types: { 1005: [0], 1077: [1] } },
        { id: "b", t: [maintenant], types: { 1097: [null] } }
      ] },
      rtcm: { known: true, outputs: [{ chain: "a", index: 0, mountpoint: "MONT", types: [
        { type: 1005, state: "sent", sent: 10, last_ms: maintenant },
        { type: 1077, state: "excluded", reason: "drop", sent: 0, last_ms: 0 }
      ] }] }
    }
  };
}
function messages(lg, d) {
  return pages["flux.html"](lg, d).match(/<section class="p c5">.*?<\/section>/s)[0];
}

for (const lg of ["fr", "en"]) {
  const fr = lg === "fr";
  const titre = fr ? "Messages RTCM observés par récepteur" : "RTCM messages observed per receiver";
  const nonObserve = fr ? "non observé" : "not observed";
  const lien = fr ? "Vérifier les transmissions par destination dans Liaisons" : "Check transmissions by destination in Links";
  const action = 'href="etat-liaisons.html">' + lien;

  test(lg + " · comparaison avec le caster MONT et un récepteur qui enregistre seulement", () => {
    const d = donnees();
    const carte = messages(lg, d);
    assert.ok(carte.includes(titre));
    assert.ok(carte.includes(action));
    assert.match(carte, /<th>1 · A<\/th><th>2 · B<\/th>/);
    assert.ok(carte.includes('>1077</td><td>GPS (MSM7)</td><td class="m">1 Hz</td><td class="m">' + nonObserve + '</td>'));
    assert.match(carte, />1005<\/td><td>[^<]+<\/td><td class="m">rare<\/td>/); // observé, hors du dernier relevé : pas « 0 Hz »
    assert.ok(carte.includes('>1097</td><td>Galileo (MSM7)</td><td class="m">' + nonObserve + '</td><td class="m">—</td>'));
    assert.doesNotMatch(carte, /envoyé|\bsent\b|MONT/);

    const liaisons = pages["etat-liaisons.html"](lg, d, { adresse: p => p, chaines: d => d.vigie.pipelines });
    const suivi = liaisons.match(/<section[^>]* data-rtcm>.*?<\/section>/s)[0];
    assert.match(suivi, />MONT · R1</);
    assert.match(suivi, fr ? /data-type="1077".*Exclu par la sortie · exclusion explicite/ : /data-type="1077".*Excluded by output · explicit exclusion/);
    assert.match(suivi, fr ? /data-type="1005"><dt>1005<\/dt><dd>Transmis/ : /data-type="1005"><dt>1005<\/dt><dd>Sent/);
    assert.doesNotMatch(suivi, /1097/);

    d.status.pipelines[0].outputs = [];
    assert.equal(messages(lg, d), carte);
  });

  test(lg + " · aucun message observé sans sortie de diffusion", () => {
    const d = donnees();
    d.status.pipelines[0].outputs = [];
    for (const p of d.status.pipelines) p.types = {};
    const carte = messages(lg, d);
    assert.ok(carte.includes(titre));
    assert.ok(carte.includes(action));
    assert.match(carte, fr ? />Vide</ : />Empty</);
    assert.doesNotMatch(carte, /<table|Désactivé|Turned off/);
  });

  test(lg + " · la liste des récepteurs illisible ne vaut pas une liste vide", () => {
    for (const status of [null, {}]) {
      const d = donnees();
      d.status = status;
      const carte = messages(lg, d);
      assert.match(carte, fr ? />Inconnu</ : />Unknown</);
      assert.match(carte, /data-reessayer/);
      assert.ok(carte.includes(action));
    }
  });

  test(lg + " · Ciel garde les types observés même si une sortie les exclut", () => {
    const d = donnees();
    for (const sorties of [d.status.pipelines[0].outputs, []]) {
      d.status.pipelines[0].outputs = sorties;
      const ciel = pages["etat-ciel.html"](lg, d, { adresse: p => p, chaines: d => d.vigie.pipelines });
      assert.match(ciel, fr ? /Messages RTCM observés sur cette chaîne/ : /RTCM messages observed on this chain/);
      assert.match(ciel, />1077<\/td>/);
      assert.doesNotMatch(ciel, /Messages RTCM envoyés|RTCM messages sent/);
    }
  });

  test(lg + " · cadence indisponible lorsque l’historique est illisible", () => {
    const d = donnees();
    d.page.hist = null;
    const carte = messages(lg, d);
    assert.ok(carte.includes(titre));
    assert.ok(carte.includes(action));
    assert.match(carte, fr ? />Inconnu</ : />Unknown</);
    assert.doesNotMatch(carte, /<table/);
    assert.match(carte, /data-reessayer/);
  });

  test(lg + " · détail du récepteur qui enregistre seulement", () => {
    ctx.location.hash = "#r2";
    try {
      const detail = pages["flux-detail.html"](lg, donnees()).split('data-ajout="detail"')[1];
      assert.ok(detail.includes(action));
      assert.match(detail, fr ? /2 · B.*Messages RTCM observés par seconde/s : /2 · B.*Observed RTCM messages per second/s);
      assert.match(detail, fr ? /Trames produites/i : /Frames produced/i);
      assert.match(detail, />1097</);
      assert.doesNotMatch(detail, />1077</);
    } finally {
      ctx.location.hash = "";
    }
  });
}
