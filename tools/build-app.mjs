// build-app.mjs — turn app/src/*.jsx and examples/*/*.jsx into the plain .js the
// board loads.
//
//   node tools/build-app.mjs                 build every app and example
//   node tools/build-app.mjs counter         build one
//   node tools/build-app.mjs --check         fail if a committed output is stale
//
// The board has no module system and loads one file, so a built app is the
// runtime plus the app, concatenated. The output is committed, because the
// output is what ships: app/apps/*.js is the card layout, and push.ps1 sends
// from there. An example's output sits beside its source in examples/<name>/,
// off the card until somebody pushes it.
//
// Two things this does that a plain concatenation would not:
//
//   The runtime is stripped of comments and reflowed onto long lines. That is
//   not for bytes, it is for the serial path: push.ps1 sleeps between lines and
//   the host reads one character per loop(), so line count is what a push
//   costs. It also keeps the app's own line numbers close to the .jsx, so a
//   stack trace off the board still points somewhere useful. The build refuses a
//   runtime in which a line break means something.
//
//   Lines stay under the host's 4 KB cap (kJsvmMaxSerialLine in js_bindings.h),
//   past which the board refuses the upload. The runtime is reflowed to fit; an
//   app's own lines pass through as written, so a longer one fails the build.

import { readFileSync, writeFileSync, readdirSync, existsSync, mkdirSync } from "node:fs";
import { join, basename, sep } from "node:path";
import { execFileSync } from "node:child_process";
import { compileFunction } from "node:vm";
import { findOddLineEnd, scanJs, stripComments, transformJsx } from "./jsx.mjs";

const SRC = "app/src";
const OUT = "app/apps";
const EXAMPLES = "examples";
const RUNTIME = "app/lib/ui.js";

// Every file is read with line endings normalised, sources and outputs alike.
// .gitattributes makes git check text out as LF, but the working tree can still
// hold CRLF: an editor that saves it, or a clone whose files were checked out
// with CRLF and not refreshed. The generator emits LF, so building from such a
// file would carry \r into the output, and the check would call an output stale
// that git considers unchanged. The board does not care either way: the upload
// protocol strips \r a line at a time.
const readText = path => readFileSync(path, "utf8").split("\r\n").join("\n");

// Long enough that the runtime is a couple of dozen lines, short enough that
// one line is well under both the host's 4 KB line cap and the 256 bytes the USB
// CDC driver buffers between two loop() iterations unless a sketch enlarges it.
const LINE_WIDTH = 180;

// The host's cap, in UTF-8 bytes, read from the firmware source.
const HEADER = "firmware/lvgl-js-bindings/src/js_bindings.h";
const cap = readText(HEADER).match(/kJsvmMaxSerialLine = (\d+);/);
if (!cap) throw new Error(`kJsvmMaxSerialLine not found in ${HEADER}`);
const MAX_LINE_BYTES = Number(cap[1]);

// What the runtime hands back; the bundle destructures exactly these.
const EXPORTS = ["h", "Fragment", "render", "useState", "useReducer", "useEffect",
                 "useRef", "useMemo", "useCallback", "useInterval"];

// ---------------------------------------------------------------- packing

// Words that JavaScript reads differently when what follows is on a later line,
// with no syntax error either way: `return\nx` returns nothing, and `async\nf()`
// is not an async method.
const BREAK_AFTER = new Set(["return", "break", "continue", "yield", "async", "using"]);

// The error from parsing `code` as the body of a function, which is what the bundle
// makes of the runtime, or null.
function syntaxError(code) {
  try { compileFunction(code, [], { filename: RUNTIME }); return null; } catch (e) { return e; }
}

// Fails unless the runtime means the same with its lines joined by spaces. It has to
// parse as written, since some code parses only once it is joined: `throw\nx`. The
// scan finds what would change silently. Every other line break that matters is one
// where JavaScript puts in a semicolon because the code does not parse without it,
// so there the joined code does not parse either. All the lines are joined for that,
// so the answer does not depend on where reflow() ends its own.
function checkLineBreaks(src) {
  const wrong = syntaxError(src);
  if (wrong) {
    const line = wrong.stack.match(/:(\d+)\n/)?.[1];
    throw new Error(`${RUNTIME}:${line}: ${wrong.message}. The runtime does not parse as written.`);
  }

  const tokens = [];
  scanJs(src, t => { if (t.kind !== "comment") tokens.push(t); });
  const joins = "The build joins the runtime's lines with spaces, which could change what this does.";
  const refuse = (at, what, why = joins) => {
    throw new Error(`${RUNTIME}:${src.slice(0, at).split("\n").length}: ${what}.\n  ${why}`);
  };
  const either = joins + "\n  If a statement ends there, write its semicolon. If not, take the line break out.";
  // Each ends a line for JavaScript, but reflow() joins only the lines that end in \n.
  const other = src.search(/[\r\u2028\u2029]/);
  if (other >= 0) refuse(other, "a line break that is not \\n", "The build takes nothing else for the end of a line.");
  tokens.forEach(({ kind, from, to, pieces = [[from, to]], property }, k) => {
    const text = src.slice(from, to);
    const next = tokens[k + 1];
    if (pieces.some(([a, b]) => src.slice(a, b).includes("\n"))) refuse(from, `a line break inside a ${kind}`);
    if (!property && BREAK_AFTER.has(text) && next && !/[;}]/.test(src[next.from]) &&
        src.slice(to, next.from).includes("\n")) refuse(from, `a line break after ${text}`, either);
    const prev = tokens[k - 1];
    const startsLine = !prev || src.slice(prev.to, from).includes("\n");
    // Old JavaScript's other comments, which run to the end of the line.
    if (src.startsWith("<!--", from) || (startsLine && src.startsWith("-->", from))) refuse(from, "an HTML comment");
    // Here the scanner can take a division for a regular expression or the other way
    // round, and then a comment for code. A ++ or a -- in between does not help it.
    const word = t => t && src.slice(t.from, t.to);
    const before = /^(\+\+|--)$/.test(word(prev)) ? tokens[k - 2] : prev;
    if (text[0] === "/" && !before?.property && /^(\}|yield|await|of)$/.test(word(before)))
      refuse(from, `a / after ${word(before)}`, "The build cannot tell whether it divides. Write that another way.");
    // On a later line than a value it goes with what follows, and on the same line with
    // the value. Only a `;` or a brace is taken to say that no value comes before it.
    if ((text === "++" || text === "--") && prev && startsLine && !/[;{}]/.test(src[prev.from]))
      refuse(from, `a line break before ${text}`, either);
  });

  const lines = stripComments(src).split("\n").map(l => l.trim()).filter(Boolean);
  // With the first `joined` line breaks as spaces and the rest as they are.
  const parses = joined =>
    !syntaxError(lines.slice(0, joined + 1).join(" ") + "\n" + lines.slice(joined + 1).join("\n"));
  if (parses(lines.length)) return;
  if (!parses(0)) {
    throw new Error(
      `${RUNTIME}: does not parse with its comments taken out.\n` +
      `  tools/jsx.mjs says which code its scanner can misread. Write that another way.`);
  }
  let ends = 1;
  while (parses(ends)) ends++;
  throw new Error(
    `${RUNTIME}: the line break after this line ends a statement: ${lines[ends - 1]}\n` +
    `  The build joins the runtime's lines with spaces. End the statement with a semicolon.`);
}

// Joining lines with a space is only valid for code checkLineBreaks() has passed.
function reflow(src) {
  const lines = src.split("\n").map(l => l.trim()).filter(Boolean);
  const out = [];
  let cur = "";
  for (const line of lines) {
    if (!cur) { cur = line; continue; }
    if (cur.length + 1 + line.length > LINE_WIDTH) { out.push(cur); cur = line; }
    else cur += " " + line;
  }
  if (cur) out.push(cur);
  return out.join("\n");
}

// The app goes first, wrapped in a function, and the runtime after it. That
// ordering is the whole reason for the wrapper: the runtime is a couple of
// hundred lines even reflowed (it cannot be one, the host refuses a line past
// 4 KB), so putting it first would push every line of the app down by that much
// and a stack trace off the board would point nowhere near the .jsx. This way
// the offset is three lines, whatever the runtime grows to.
//
// The wrapper also keeps the app's top-level names to itself, which the runtime
// already does. The cost is that the serial REPL can no longer reach into an
// app's variables — true of the runtime's internals either way, and the reason
// a built app is a build artifact rather than something to debug in place.
function bundle(appSource, appName, srcPath) {
  const source = readText(RUNTIME);
  checkLineBreaks(source);
  const runtime = reflow(stripComments(source));
  return [
    `// GENERATED by tools/build-app.mjs from ${srcPath.split(sep).join("/")} — do not edit.`,
    `// Edit the source and rebuild:  node tools/build-app.mjs ${appName}`,
    `function __app() {   // line ${BANNER_LINES + 1} here is line 1 of the .jsx`,
    appSource.replace(/\n$/, ""),
    `}`,
    `const {${EXPORTS.join(", ")}} = (function () {`,
    runtime,
    `return UI; })();`,
    `__app();`,
    "",
  ].join("\n");
}

const BANNER_LINES = 3;

// ---------------------------------------------------------------- driver

// A source builds to app/apps/<name>.js, the card's app directory, unless it
// says otherwise with `// @out <path>` near the top. The launcher lists
// everything in /apps, so a test belongs outside it — the same reason
// app/selftest.js is not in there. An example builds to the directory it is in.
function buildOne({ name, srcPath, outDir }) {
  const jsx = readText(srcPath);
  const odd = findOddLineEnd(jsx);
  if (odd) throw new Error(`${srcPath}:${odd.line}:${odd.column}: ${odd.message}`);
  const directive = jsx.slice(0, 2000).match(/^\s*\/\/\s*@out\s+(\S+)\s*$/m);
  const outPath = directive ? directive[1].split("/").join(sep) : join(outDir, name + ".js");
  return { outPath, text: bundle(transformJsx(jsx, srcPath), name, srcPath) };
}

// Every source under both roots. An example is examples/<name>/<name>.jsx; any
// other .jsx in its directory is not an entry point. Names are what the command
// line takes and what the card's flat /apps holds, so the two roots share one
// set of them.
function findSources() {
  const found = readdirSync(SRC).filter(f => f.endsWith(".jsx"))
    .map(f => ({ name: f.slice(0, -4), srcPath: join(SRC, f), outDir: OUT }));
  if (!existsSync(EXAMPLES)) return found;
  for (const e of readdirSync(EXAMPLES, { withFileTypes: true })) {
    const outDir = join(EXAMPLES, e.name);
    const srcPath = join(outDir, e.name + ".jsx");
    if (!e.isDirectory() || !existsSync(srcPath)) continue;
    const taken = found.find(s => s.name === e.name);
    if (taken) throw new Error(`${srcPath} has the same name as ${taken.srcPath} — rename one`);
    found.push({ name: e.name, srcPath, outDir });
  }
  return found;
}

// A control character is invisible in an editor, and `node --check` takes one in a
// string or a comment. Most reach the script on the board too. A NUL does not always:
// QuickJS looks past some comments for the next word, and that look ends at a NUL,
// which is a syntax error on a line that looks perfectly fine. Firmware that goes by
// the first NUL for the length of a script ends it there, in a comment with no error.
function checkCharacters(path, text) {
  for (let i = 0; i < text.length; i++) {
    const c = text.charCodeAt(i);
    if (c > 31 || c === 9 || c === 10 || c === 13) continue;
    const line = text.slice(0, i).split("\n").length;
    const col = i - text.lastIndexOf("\n", i - 1);
    throw new Error(
      `${path}:${line}:${col}: control character U+${c.toString(16).padStart(4, "0")} in the source.\n` +
      `  Node accepts it, and a NUL can end the script on the board. Write \\u${c.toString(16).padStart(4, "0")} in a string.`);
  }
}

// The board aborts an upload at a line past its cap, so such a file could be
// built but never pushed.
function checkLineLengths(path, text) {
  text.split("\n").forEach((line, i) => {
    const bytes = Buffer.byteLength(line);
    if (bytes > MAX_LINE_BYTES) {
      throw new Error(
        `${path}:${i + 1}: line is ${bytes} bytes, over the ${MAX_LINE_BYTES} the board accepts over serial.\n` +
        `  Break the line up in the .jsx.`);
    }
  });
}

function checkSyntax(path, text) {
  const tmp = join(process.env.TEMP || "/tmp", "build-app-check.js");
  writeFileSync(tmp, text);
  try {
    execFileSync(process.execPath, ["--check", tmp], { stdio: "pipe" });
  } catch (e) {
    const msg = (e.stderr || "").toString().split("\n").slice(0, 6).join("\n");
    throw new Error(`${path} does not parse after the transform:\n${msg}`);
  }
}

const args = process.argv.slice(2);
const check = args.includes("--check");
const names = args.filter(a => !a.startsWith("--"));

if (!existsSync(SRC)) {
  console.error(`no ${SRC}/ — nothing to build`);
  process.exit(0);
}
if (!existsSync(OUT)) mkdirSync(OUT, { recursive: true });

const sources = findSources();
const targets = names.length
  ? names.map(n => {
      const name = basename(n).replace(/\.jsx?$/, "");
      const source = sources.find(s => s.name === name);
      if (!source) throw new Error(`no ${SRC}/${name}.jsx or ${EXAMPLES}/${name}/${name}.jsx`);
      return source;
    })
  : sources;

let stale = 0;
for (const target of targets) {
  const { outPath, text } = buildOne(target);
  checkCharacters(outPath, text);
  checkLineLengths(outPath, text);
  checkSyntax(outPath, text);
  const existing = existsSync(outPath) ? readText(outPath) : null;
  if (check) {
    if (existing !== text) {
      console.error(`stale: ${outPath} does not match ${target.srcPath}`);
      stale++;
    }
    continue;
  }
  if (existing === text) {
    console.log(`unchanged  ${outPath}`);
  } else {
    writeFileSync(outPath, text);
    const lines = text.split("\n").length;
    console.log(`built      ${outPath}  (${text.length} chars, ${lines} lines)`);
  }
}

if (stale) {
  console.error(`\n${stale} output(s) out of date — run: node tools/build-app.mjs`);
  process.exit(1);
}
if (check) console.log(`ok — ${targets.length} built app(s) match their sources`);
