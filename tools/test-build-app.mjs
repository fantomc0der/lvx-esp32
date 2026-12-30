// test-build-app.mjs — the build's limit on output line length, and what it does to the runtime.
//
//   node tools/test-build-app.mjs
//
// The board refuses a serial line over a cap counted in UTF-8 bytes, so the
// build has to count the same way and take the cap from the firmware. Each case
// runs the real build in a scratch tree holding one app and the files it reads.

import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { dirname, join, resolve } from "node:path";
import { tmpdir } from "node:os";

const BUILD = resolve("tools/build-app.mjs");
const HEADER = "firmware/lvgl-js-bindings/src/js_bindings.h";
const RUNTIME = "app/lib/ui.js";
const header = readFileSync(HEADER, "utf8");
const cap = Number(header.match(/kJsvmMaxSerialLine = (\d+);/)[1]);

let passed = 0;
const failures = [];

function build(line, headerText = header, runtime = readFileSync(RUNTIME, "utf8")) {
  const dir = mkdtempSync(join(tmpdir(), "build-app-"));
  try {
    for (const f of [HEADER, RUNTIME, "app/src/x.jsx"]) mkdirSync(dirname(join(dir, f)), { recursive: true });
    writeFileSync(join(dir, HEADER), headerText);
    writeFileSync(join(dir, RUNTIME), runtime);
    writeFileSync(join(dir, "app/src/x.jsx"), line + "\n");
    const r = spawnSync(process.execPath, [BUILD, "x"], { cwd: dir, encoding: "utf8" });
    return { ok: r.status === 0, err: r.stderr, out: r.status === 0 ? readFileSync(join(dir, "app/apps/x.js"), "utf8") : "" };
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

function builds(what, line, headerText) {
  const r = build(line, headerText);
  if (r.ok) passed++; else failures.push(`${what}: expected a build, got\n${r.err}`);
}

function refuses(what, line, headerText) {
  const r = build(line, headerText);
  // Line 4 because the bundle puts three lines ahead of the app's first.
  const want = `x.js:4: line is ${Buffer.byteLength(line)} bytes`;
  if (!r.ok && r.err.includes(want)) passed++;
  else failures.push(`${what}: expected "${want}", got ${r.ok ? "a build" : r.err}`);
}

const ascii = bytes => `const s = "${"x".repeat(bytes - 'const s = "";'.length)}";`;

builds("a line exactly at the cap", ascii(cap));
refuses("a line one byte over", ascii(cap + 1));
refuses("a line over in bytes but not in characters", `const s = "${"é".repeat(cap / 2)}";`);
refuses("a cap lowered in the header", ascii(1001), header.replace(/kJsvmMaxSerialLine = \d+;/, "kJsvmMaxSerialLine = 1000;"));

// The comments go and the code that looks like one stays. Run, since what a mangled
// runtime does is the point.
{
  const { ok, err, out } = build("result(render());", header, `const UI = {   // a
  render() { /* b */ return /['/*]/.source + \`\${\`//\`}\`; }   // c
};
`);
  let result = err;
  if (ok) try { new Function("result", out)(r => { result = r; }); } catch (e) { result = e.message; }
  if (result === "['/*]//" && !/\/\/ [ac]|b \*\//.test(out)) passed++;
  else failures.push(`a runtime with a regular expression: got ${result} from\n${out}`);
}

if (failures.length) {
  for (const f of failures) console.error(`FAIL ${f}`);
  process.exit(1);
}
console.log(`ok — ${passed} build tests passed`);
