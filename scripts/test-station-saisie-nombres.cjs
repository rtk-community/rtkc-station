// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const fs = require("node:fs"), vm = require("node:vm"), path = require("node:path"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
function charge(f,vars) {
  vm.runInNewContext(fs.readFileSync(path.join(dir, f), "utf8"), vars);
  return vars;
}
const {VR} = charge("reglages-commun.js", {Vigie:{esc:String}});
assert.equal(VR.lireNombre("  -34,5 "), -34.5);
assert.equal(VR.lireNombre("0 34,5"), null);
assert.equal(VR.lireNombre("1\u00a02"), null);
assert.equal(VR.lireNombre("4.5e-2"), .045);
console.log("Nombres OK");
