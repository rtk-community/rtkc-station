// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const path = require("node:path"), fs = require("node:fs"), vm = require("node:vm"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src = fs.readFileSync(path.join(dir, "coquille.js"), "utf8");
const ctx = {blocVisible:()=>({querySelectorAll:()=>[],contains:()=>true}), document:{}};
vm.runInNewContext(src.slice(src.indexOf("  function occupe()"),src.indexOf("  // Les six liens fixes")),ctx);
const a = ctx.document.activeElement={tagName:"SELECT",matches:s=>s===":open"};
assert.ok(ctx.occupe());
a.matches=()=>false;
assert.equal(ctx.occupe(),false);
a.matches=()=>{throw new Error("Ancien navigateur");};
assert.equal(ctx.occupe(),false);
a.tagName="TEXTAREA";assert.ok(ctx.occupe());
a.tagName="INPUT";a.type="text";assert.ok(ctx.occupe());
a.type="checkbox";assert.equal(ctx.occupe(),false);
console.log("Relecture après sélection OK");
