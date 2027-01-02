// depth-slack.mjs — how much of the board's stack a tree at the promised depth takes, in
// parts of a plain call, where app/depth-probe.js finds whole levels.
//
//   node tools/depth-slack.mjs depth-slack.js [bottom ...]
//   .\push.ps1 depth-slack.js -Dest /app.js -Until 'DEPTHSLACK \d+ measured'
//   .\push.ps1 app\app.js
//
// Writes one script: app/depth-probe.js as it is, for its trees, and the measurement after it.
// Without a bottom it takes "label" and "roller", and about a minute for those. The numbers go
// into the table over kBoardFactor in firmware/host-test/tests/test_depth.cpp, and the first
// line has the plain calls after a promise. docs/host-test.md says when to run it. What is under
// a mount is left out, as it is from kBoardCalls. In the suite's own numbers it is not: to
// compare a mount with those, add the 2.3 to 2.7 calls that are given there.
//
// It puts plain calls on the stack first, as many as still let the tree fit, and then one
// function with more and more variables, which is a part of a call each. What is left when
// the tree only just fits is what the tree takes. A mount is called with them on the stack.
// An update and a fill begin in the runtime's flush, which a promise calls, so there they go
// under that, by way of Promise.prototype.then.

import { readFileSync, writeFileSync } from "node:fs";

const [out, ...bottoms] = process.argv.slice(2);
if (!out) {
  console.error("usage: node tools/depth-slack.mjs <file to write> [bottom ...]");
  process.exit(1);
}

// Functions that call what they are given, the one at k with 4 * k variables.
const names = Array.from({ length: 60 }, (_, i) => "v" + i);
const pads = Array.from({ length: 16 }, (_, k) =>
  `fn => () => { ${k ? `var ${names.slice(0, k * 4).join(", ")}; ` : ""}return fn(); }`);

const measure = String.raw`
(async () => {
const { shapes, mount, promised } = depthProbe;
const frame = () => new Promise(done => lv.timer(10, done, { once: true }));
const down = (n, fn) => n ? down(n - 1, fn) + 1 : fn();
const under = (n, k, fn) => { try { down(n, pads[k](fn)); return true; } catch { return false; } };
const plain = () => { let n = 0; const f = () => { n++; return f() + 1; }; try { f(); } catch {} return n; };
// The largest n up to hi that passes, or -1. A frame before each try, for the 5 seconds.
const most = async (hi, passes) => {
  let lo = -1;
  for (hi++; hi - lo > 1;) { const mid = (lo + hi) >> 1; await frame(); if (await passes(mid)) lo = mid; else hi = mid; }
  return lo;
};

// What the next function given to a promise is called through, once.
let through = null;
const then = Promise.prototype.then;
Promise.prototype.then = function (a, b) {
  const call = through;
  if (!call || typeof a !== "function") return then.call(this, a, b);
  through = null;
  return then.call(this, v => call(() => a(v)), b);
};

await frame();
const all = plain();
// What a call of down() and each of the pads takes, in plain calls.
const downs = await most(300, n => { try { down(n, () => 1); return true; } catch { return false; } });
const perDown = (all - 1) / (downs + 1);
const perPad = pads.map(pad => {
  let n = 0, next;
  const f = () => { n++; return next(); };
  next = pad(f);
  try { f(); } catch {}
  return all / n - 1;
});
console.log("SLACK a script has " + all + " plain calls");

let measured = 0;
for (const op of depthProbe.ops) {
  // How much is left where the tree begins, with none of them under it but what is always
  // there. For a mount that is asked for from as deep as the mounts below are.
  let base = 0;
  const look = () => { base = plain(); };
  const from = async (n, k) => under(n, k, look);
  if (op === "mount") await most(0, n => from(n, 0));
  else {
    through = go => { down(0, pads[0](look)); return go(); };
    Promise.resolve().then(() => 0);
    await frame();
  }
  for (const shape of shapes) for (const bottom of BOTTOMS) {
    const fits = async (n, k) => {
      if (op === "mount") {
        let good = false;
        return under(n, k, () => { good = mount(shape, bottom, op, promised); }) && good;
      }
      if (!mount(shape, bottom, op, promised)) return false;
      await frame();
      let threw = false;
      through = go => { try { return down(n, pads[k](go)); } catch { threw = true; } };
      depthProbe.step();
      through = null;
      await frame();
      return depthProbe.ok() && !threw;
    };
    const calls = await most(downs, n => fits(n, 0));
    if (calls < 0) { console.log("SLACK " + op + " " + shape + " " + bottom + " does not fit"); continue; }
    const k = await most(pads.length - 1, k => fits(calls, k));
    measured++;
    console.log("SLACK " + op + " " + shape + " " + bottom + " takes " + (base - calls * perDown - perPad[k] + perPad[0]).toFixed(2) + " of " + base);
  }
}
Promise.prototype.then = then;
console.log("DEPTHSLACK " + measured + " measured");
})();
`;

const script = "globalThis.depthProbeOnly = true;\n" + readFileSync("app/depth-probe.js", "utf8") +
  `;\nconst pads = [\n${pads.join(",\n")}\n];\n` +
  measure.replace("BOTTOMS", () => JSON.stringify(bottoms.length ? bottoms : ["label", "roller"]));
writeFileSync(out, script);
console.log(`wrote ${out}, ${script.length} characters`);
