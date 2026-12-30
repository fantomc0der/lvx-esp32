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
import { compileFunction } from "node:vm";
import { scanJs } from "./jsx.mjs";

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

// The line breaks that the board reads another way than Node, wherever they are.
for (const [code, name] of [["\r", "000D"], ["\u2028", "2028"], ["\u2029", "2029"]]) {
  for (const [what, before, after] of [["a comment", "let a = 1; // b", "a = 2;"], ["code", "let a = 1;", "a = 2;"],
                                       ["a template", "let a = `b", "`;"], ["an element", "x = <label>a", "b</label>;"]]) {
    const r = build(`let c;\r\nlet d;\n${before}${code}${after}`);
    const want = `x.jsx:3:${before.length + 1}: line break U+${name} in the source.\n`;
    if (!r.ok && r.err.includes(want)) passed++;
    else failures.push(`U+${name} in ${what}: expected "${want}", got ${r.ok ? "a build" : r.err}`);
  }
}
builds("a CRLF source", "let a = 1; // b\r\na = 2;");
builds("an escape for a line break in a string", 'let a = "\\u2028\\r";');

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
  // Where the operator is on a line of its own, it belongs to what follows it.
  ["let a = 1, b = 2; a\n++\nb\nreturn [a, b];", 3, "a line break before ++"],
  ["let a = 1, b = 2; a\n--\nb\nreturn [a, b];", 3, "a line break before --"],
  ["let a = [1], b = 2; a[0]\n++\nb\nreturn [a, b];", 3, "a line break before ++"],
  ["let a = 1, b = 2; a /* c\n*/ ++\nb\nreturn [a, b];", 3, "a line break before ++"],
  ["let a = 1, b = 2, g = 3; a\n++/b/g.lastIndex;\nreturn a;", 3, "a line break before ++"],
  ["let r = 1; // c\rr = 2;\nreturn r;", 2, "a line break that is not \\n"],
  ["let r = 1; // c\u2028r = 2;\nreturn r;", 2, "a line break that is not \\n"],
  ["let r = 1; // c\u2029r = 2;\nreturn r;", 2, "a line break that is not \\n"],
  // The // is a comment to JavaScript and code to the scanner, which would leave it in.
  ["let a = 1, b = {}\n/ 2; b = a // c\n+ 1;\nreturn b;", 3, "a / after }"],
  ["let b = 1; if (b) {} /'/.test(b) // '\nb = 2;\nreturn b;", 2, "a / after }"],
  ["let of = 1, b = of / 2; b = 3 // c\n+ 1;\nreturn b;", 2, "a / after of"],
  ["let await = 1, b = await / 2; b = 3 // c\n+ 1;\nreturn b;", 2, "a / after await"],
  ["let yield = 1, b = yield / 2; b = 3 // c\n+ 1;\nreturn b;", 2, "a / after yield"],
  ["let b = 1; if (b) {} ++/'/.x; // '\nb = 2;\nreturn b;", 2, "a / after }"],
  ["let b = 1; if (b) {} --/'/.x; // '\nb = 2;\nreturn b;", 2, "a / after }"],
  ["let n = 5; <!-- x\nreturn n;", 2, "an HTML comment"],
  ["let n = 5;\nn\n--> 0\nreturn n;", 4, "an HTML comment"],
]) refusesRuntime(JSON.stringify(body), runtimeOf(body), `app/lib/ui.js:${line}: ${want}.\n`);
refusesRuntime("an HTML comment on the first line", "--> x\n" + runtimeOf("return 1;"), "app/lib/ui.js:1: an HTML comment.\n");

// Here a comment that is left in would take the rest of the runtime with it, and still parse.
refusesRuntime("a / after } ++ at the top", runtimeOf("return 1;") + "if (UI) {} ++/'/.x; // '\nUI.render = null;\n", "app/lib/ui.js:4: a / after }.\n");

// Whether a / starts a regular expression or divides, after every keyword and every
// punctuator of the language. Read the wrong way, what is a comment can pass for code.
// Each row is [token, reading, code up to the token, code after]: "regex" and "division"
// are for the scanner in tools/jsx.mjs to get right, "refused regex" and "refused
// division" are where that takes a parser, so that the build has to refuse the code, and
// "never" is for a token that no / can follow in a runtime. A token with a "never" row and
// no other cannot be followed by one in any of the places tried.
const loop = "for (;;) ";
const SLASHES = [
  // Reserved words.
  ["await", "refused regex", "return async () => { await", "; }"],
  ["await", "refused division", "let await = 1; await"],
  ["break", "regex", loop + "break"],   // on a later line, where it is a statement
  ["break", "never", loop + "{ if (1) break", " }", " "],
  ["case", "regex", "switch (1) { case", ": }"],
  ["catch", "never", "try { } catch", " { }"],
  ["class", "never", "(class", " { })"],
  ["const", "never", "const"],
  ["continue", "regex", loop + "continue"],
  ["debugger", "regex", "debugger"],
  ["default", "never", "switch (1) { default", " }"],   // export default is for a module
  ["delete", "regex", "delete"],
  ["do", "regex", "do", "; while (0)"],
  ["else", "regex", "if (1) ; else"],
  ["enum", "never", "enum"],
  ["export", "never", "export"],
  ["extends", "regex", "(class extends", " { })"],
  ["false", "division", "false"],
  ["finally", "never", "try { } finally", " { }"],
  ["for", "never", "for"],
  ["function", "never", "(function", " () { })"],
  ["if", "never", "if"],
  ["import", "never", "import"],
  ["in", "regex", "1 in"],
  ["in", "regex", "for (let x in", ") ;"],
  ["instanceof", "regex", "1 instanceof"],
  ["new", "regex", "new"],
  ["null", "division", "null"],
  ["return", "regex", "return"],
  ["super", "never", "({ f() { super", " } })"],
  ["switch", "never", "switch"],
  ["this", "division", "this"],
  ["throw", "regex", "throw"],
  ["true", "division", "true"],
  ["try", "never", "try"],
  ["typeof", "regex", "typeof"],
  ["var", "never", "var"],
  ["void", "regex", "void"],
  ["while", "never", "while"],
  ["with", "never", "with"],
  ["yield", "refused regex", "return function* () { yield", "; }"],
  ["yield", "refused division", "let yield = 1; yield"],
  // Words that are a keyword only in some places, and a name in all others. As a keyword,
  // each but of is followed by a name, a bracket or another keyword.
  ["of", "refused regex", "for (let x of", ") ;"],
  ["of", "refused division", "let of = 1; of"],
  ...["accessor", "arguments", "as", "async", "defer", "eval", "from", "get", "implements", "interface", "let", "meta",
      "package", "private", "protected", "public", "set", "source", "static", "target", "undefined", "using"]
    .map(word => [word, "division", word]),
  ["static", "never", "(class { static", " })"],
  ["get", "never", "({ get", " })"],
  ["set", "never", "({ set", " })"],
  ["async", "never", "({ async", " })"],
  // A keyword as the name of a property, or a private one.
  ...["await", "extends", "in", "of", "return", "typeof", "yield"].flatMap(word => [
    [word, "division", `let o = {}; o.${word}`],
    [word, "division", `let o = {}; o?.${word}`],
    [word, "division", `(class { #${word}; f() { this.#${word}`, "; } })"],
  ]),
  // Brackets.
  ["(", "regex", "(", ")"],
  ["(", "regex", "if (", ") ;"],
  [")", "division", "(1)"],
  [")", "division", "let f; f(1)"],
  [")", "division", "let o = {}; o.if(1)"],
  ...["if (1)", "while (0)", "for (;0;)", "for (let x of [])", "with ({})", "do ; while (0)"].map(head => [")", "regex", head]),
  [")", "never", "switch (1)", " { }"],
  ["[", "regex", "[", "]"],
  ["]", "division", "[1]"],
  ["]", "division", "let a = []; a[0]"],
  ["{", "regex", "{", "}"],
  ["{", "regex", "`${", "}`"],
  ["}", "refused regex", "if (1) { }"],
  ["}", "refused regex", "function f() { }"],
  ["}", "refused division", "let o = { }"],
  ["}", "refused division", "let f = function () { }"],
  // The rest of the punctuators.
  [";", "regex", ";"],
  [",", "regex", "1,"],
  [":", "regex", "1 ? 2 :"],
  [":", "regex", "x:"],
  ["?", "regex", "1 ?", " : 2"],
  ["...", "regex", "[...", "]"],
  ["=>", "regex", "let f = () =>"],
  [".", "never", "let o; o."],
  ["?.", "never", "let o; o?."],
  ["#", "never", "(class { #", " })"],
  ["@", "never", "@"],
  ...["+", "-", "~", "!"].map(op => [op, "regex", op]),
  ...["+", "-", "*", "%", "**", "<<", ">>", ">>>", "<", ">", "<=", ">=", "==", "!=", "===", "!==", "&", "|", "^", "&&", "||", "??"]
    .map(op => [op, "regex", `let a = 1; a ${op}`]),
  ["/", "regex", "let a = 1; a /", "", " "],   // the space keeps it from being a comment
  ...["=", "+=", "-=", "*=", "/=", "%=", "**=", "<<=", ">>=", ">>>=", "&=", "|=", "^=", "&&=", "||=", "??="]
    .map(op => [op, "regex", `let a = 1; a ${op}`]),
  ...["++", "--"].flatMap(op => [
    [op, "regex", op],
    [op, "regex", `if (1) ${op}`],
    [op, "regex", `typeof ${op}`],
    [op, "division", `let a = 1; a${op}`],
    [op, "refused regex", `if (1) { } ${op}`],
    [op, "refused division", `let of = 1; of${op}`],
  ]),
  // What is neither.
  ["", "regex", ""],
  ["a name", "division", "let a = 1; a"],
  ["a name", "regex", "var a"],
  ["a name", "regex", "let a"],   // on a later line, where nothing else ends the statement
  ["a name", "refused regex", "let a, b"],
  ["a name", "division", "let a\\u{69}in = 1; a\\u{69}in"],
  ["a number", "division", "1."],
  ["a string", "division", "'a'"],
  ["a template", "division", "`a${1}`"],
  ["a regular expression", "division", "/a/g"],
];
{
  const parses = code => {
    try { compileFunction(code); return true; } catch { return false; }
  };
  const fail = (row, what) => failures.push(`a / after ${JSON.stringify(row)}: ${what}`);
  for (const row of SLASHES) {
    const [, reading, before, after = "", ...only] = row;
    const read = new Set();
    let bad = false;
    for (const sp of only.length ? only : ["", " ", "\n", " /* x */ ", " // x\n"]) {
      // Read the other way, the first has a string that does not end, and so does the second
      // a regular expression. With the comment after them, both could end.
      for (const [as, code] of [["regex", "/'/.x"], ["division", "/ 2"]]) {
        const at = before + sp;
        if (!parses(`${at}${code}${after}\n;`)) continue;
        const src = `${at}${code}${after} // '\n;`;
        read.add(as);
        if (reading.startsWith("refused")) {
          const r = build("render();", header, runtimeOf(src));
          if (r.ok || !r.err.includes("Error: app/lib/ui.js")) { bad = true; fail(row, `expected no build of ${JSON.stringify(src)}`); }
          continue;
        }
        const tokens = [];
        scanJs(src, t => tokens.push(t));
        const kind = tokens.find(t => t.from === at.length)?.kind;
        if (kind !== (as === "regex" ? "regex" : "operator")) { bad = true; fail(row, `the scanner reads ${JSON.stringify(src)} as ${kind}`); }
      }
    }
    const want = reading === "never" ? "" : reading.split(" ").at(-1);
    if ([...read].join() !== want) { bad = true; fail(row, `JavaScript reads "${[...read]}"`); }
    if (!bad) passed++;
  }

  // The keywords as the engine lists them, so that a new one needs a row.
  const atoms = readFileSync("firmware/quickjs-ng/src/quickjs-atom.h", "utf8").split("/* empty string */")[0];
  const keywords = [...atoms.matchAll(/^DEF\(\w+, "(\w+)"\)/gm)].map(m => m[1]);
  const punctuators = `{ } ( ) [ ] . ... ; , < > <= >= == != === !== + - * / % ** ++ -- << >> >>> & | ^ ! ~ && || ?? ? ?. :
    = += -= *= /= %= **= <<= >>= >>>= &= |= ^= &&= ||= ??= => # @`.split(/\s+/);
  const missing = [...keywords, ...punctuators].filter(token => !SLASHES.some(([t]) => t === token));
  if (keywords.length > 40 && !missing.length) passed++;
  else failures.push(`${keywords.length} keywords in quickjs-atom.h, and no row for ${missing.join(" ")}`);
}

// What to do about it, or why it matters.
for (const [body, want] of [
  ["let a = 1, b = 2; a\n++\nb;", "break before ++.\n  The build joins the runtime's lines with spaces, which could change what this does.\n  If a statement ends there"],
  ["return\n1;", "break after return.\n  The build joins the runtime's lines with spaces, which could change what this does.\n  If a statement ends there"],
  ["let a = 1; // c\ra = 2;", "is not \\n.\n  The build takes nothing else for the end of a line."],
  ["let a = {} / 2;", "a / after }.\n  The build cannot tell whether it divides."],
]) refusesRuntime(`the advice for ${JSON.stringify(body)}`, runtimeOf(body), want);

// Where a line break puts in a semicolon that the code needs, the line before it is named.
for (const [body, before] of [
  ["let a = 1; // x\nlet b = 2\nreturn a + b;", "let b = 2"],
  ["let f = () => {}\nf();", "let f = () => {}"],
  // Far enough along that the build would end its line there anyway.
  [`let a = "${"x".repeat(200)}"\nreturn a;`, `let a = "${"x".repeat(200)}"`],
]) refusesRuntime(JSON.stringify(body), runtimeOf(body), `the line break after this line ends a statement: ${before}\n`);
refusesRuntime("the first line", "let a = 1\n" + runtimeOf("return a;"), "ends a statement: let a = 1\n");

// A runtime that does not parse as written is an error at its line, also when it would
// parse with its lines joined, as all of these but the first and the last do. (Whether
// the one with using does depends on the Node.)
for (const [body, line] of [
  ["let a = 1;\nlet = = 2;", 3],
  ["throw\nnew Error('x');", 2],
  ["let f = (a)\n=> a;\nreturn f(1);", 3],
  ["let x = 1; x\n++;\nreturn x;", 3],
  ["let x = 1; x\n--;\nreturn x;", 3],
  ["let a = [1]; a[0]\n++;\nreturn a;", 3],
  ["let x = 1; x /* c\n*/ ++;\nreturn x;", 3],
  ["return async () => { await\nusing x = null; };", 3],
  ["return 1; }", 3],
]) refusesRuntime(JSON.stringify(body), runtimeOf(body), `Error: app/lib/ui.js:${line}: `);
refusesRuntime("the engine's own words", runtimeOf("throw\nnew Error('x');"),
               "ui.js:2: Illegal newline after throw. The runtime does not parse as written.");
refusesRuntime("a comment the scanner sees in a regular expression", runtimeOf("let x, a\n/[//]/.test('x');"),
               "app/lib/ui.js: does not parse with its comments taken out.");

// A regular expression after extends that hides a comment from a scanner that divides there.
{
  const { ok, err, out } = build("result(render());", header,
    runtimeOf("return 'kept';") + "class A extends /'/.constructor {} // '\nUI.render = () => 'changed';\n");
  let result = err;
  if (ok) new Function("result", out)(r => { result = r; });
  if (result === "changed") passed++; else failures.push(`a regular expression after extends: got ${result}`);
}

// One that means nothing does not.
for (const [what, runtime] of [
  ["a return on the last line", runtimeOf("return 1;") + "if (0) return\n"],
  ["a ++ on the first line", "++new Date().x;\n" + runtimeOf("return 1;")],
]) {
  const { ok, err } = build("render();", header, runtime);
  if (ok) passed++; else failures.push(`${what}: ${err}`);
}
for (const [body, want] of [
  ["return `${1 +\n  2}\\n`;", "3\n"],
  ["return `${{}}${/'/.source}`;", "[object Object]'"],   // a / that starts a substitution comes after none
  ["if (1) return 'a'\n", "a"],
  ["let a = [];\nfor (const x of [1, 2]) { if (x > 1) { break\n} a.push(x); }\nreturn a.length;", 1],
  ["for (;;) { break\n; }\nreturn 1;", 1],
  // With the semicolon that the error for a line break before a ++ asks for.
  ["let a = 1, b = 2; a;\n++\nb;\nreturn a + '' + b;", "13"],
  ["let a = 1; if (a) {\n--a; }\n++a;\n--a; return a;", 0],
  ["const o = { of: 6 };\nreturn o.of / 2;", 3],
  ["let a = 1; a++;\nreturn a++\n+ a--;", 5],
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
