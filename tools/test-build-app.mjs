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
    // Node prints an uncaught error with the platform's own line endings.
    return { ok: r.status === 0, err: r.stderr.replaceAll("\r\n", "\n"), out: r.status === 0 ? readFileSync(join(dir, "app/apps/x.js"), "utf8") : "" };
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

// A line break in the runtime that means something stops the build. Each of these
// does something else, or nothing, with its lines joined.
const runtimeOf = body => `const UI = { render() {\n${body}\n} };\n`;
function refusesRuntime(what, runtime, want) {
  const r = build("result(render());", header, runtime);
  if (!r.ok && r.err.includes(want)) passed++;
  else failures.push(`${what}: expected "${want}", got ${r.ok ? r.out : r.err}`);
}
for (const [body, line, want] of [
  ["return `a\n  b`;", 2, "a line break inside a template"],
  ["return `${1}a\n${2}`;", 2, "a line break inside a template"],
  ["\n/*\n*/ return 'a\\\n  b';", 4, "a line break inside a string"],
  ["return\n1;", 2, "a line break after return"],
  ["return /*\n*/ 1;", 2, "a line break after return"],
  ["return // x\n`${1}`;", 2, "a line break after return"],
  ["x: for (;;) { for (;;) { break\nx; } }", 2, "a line break after break"],
  ["x: for (;;) { for (;;) { continue\nx; } }", 2, "a line break after continue"],
  ["return function* () { yield\n1; };", 2, "a line break after yield"],
  ["return class { async\nf() {} };", 2, "a line break after async"],
  ["let using, x;\nusing\nx = null;", 3, "a line break after using"],
  ["let n = 5; <!-- x\nreturn n;", 2, "an HTML comment"],
  ["let n = 5;\nn\n--> 0\nreturn n;", 4, "an HTML comment"],
]) refusesRuntime(JSON.stringify(body), runtimeOf(body), `app/lib/ui.js:${line}: ${want}.\n`);
refusesRuntime("an HTML comment on the first line", "--> x\n" + runtimeOf("return 1;"), "app/lib/ui.js:1: an HTML comment.\n");

// Where a line break puts in a semicolon that the code needs, the line before it is named.
for (const [body, before] of [
  ["let a = 1; // x\nlet b = 2\nreturn a + b;", "let b = 2"],
  ["let f = () => {}\nf();", "let f = () => {}"],
  ["let a = 1, b = 2; a\n++\nb;", "++"],
  // Far enough along that the build would end its line there anyway.
  [`let a = "${"x".repeat(200)}"\nreturn a;`, `let a = "${"x".repeat(200)}"`],
]) refusesRuntime(JSON.stringify(body), runtimeOf(body), `the line break after this line ends a statement: ${before}\n`);
refusesRuntime("the first line", "let a = 1\n" + runtimeOf("return a;"), "ends a statement: let a = 1\n");
refusesRuntime("a runtime that does not parse as it is", runtimeOf("let a = 1;\nlet = = 2;"), "does not parse after the transform");

// One that means nothing does not.
{
  const { ok, err } = build("render();", header, runtimeOf("return 1;") + "if (0) return\n");
  if (ok) passed++; else failures.push(`a return on the last line: ${err}`);
}
for (const [body, want] of [
  ["return `${1 +\n  2}\\n`;", "3\n"],
  ["if (1) return 'a'\n", "a"],
  ["let a = [];\nfor (const x of [1, 2]) { if (x > 1) { break\n} a.push(x); }\nreturn a.length;", 1],
  ["for (;;) { break\n; }\nreturn 1;", 1],
  ["const o = { return: 4 };\nreturn o.return\n+ 1;", 5],
  ["return new (class { #async = 4; f() { return this.#async\n+ 1; } })().f();", 5],
  ["let n = 2, k = 0;\nwhile (n --> 0) k++;\nreturn k;", 2],
  ["const s = 'return';\nreturn s\n+ '<!--';", "return<!--"],
]) {
  const { ok, err, out } = build("result(render());", header, runtimeOf(body));
  let result = err;
  if (ok) try { new Function("result", out)(r => { result = r; }); } catch (e) { result = e.message; }
  if (result === want) passed++;
  else failures.push(`the runtime ${JSON.stringify(body)}: expected ${JSON.stringify(want)}, got ${result}`);
}

if (failures.length) {
  for (const f of failures) console.error(`FAIL ${f}`);
  process.exit(1);
}
console.log(`ok — ${passed} build tests passed`);
