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
//   stack trace off the board still points somewhere useful.
//
//   Lines stay under the host's 4 KB cap (kJsvmMaxSerialLine in js_bindings.h),
//   past which the board refuses the upload. The runtime is reflowed to fit; an
//   app's own lines pass through as written, so a longer one fails the build.

import { readFileSync, writeFileSync, readdirSync, existsSync, mkdirSync } from "node:fs";
import { join, basename, sep } from "node:path";
import { execFileSync } from "node:child_process";
import { transformJsx } from "./jsx.mjs";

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
const EXPORTS = ["h", "Fragment", "render", "useState", "useEffect", "useRef",
                 "useMemo", "useCallback", "useInterval"];

// ---------------------------------------------------------------- packing

// Drops comments while leaving strings, template literals and regex literals
// alone. Same `/` ambiguity as the JSX scanner, resolved the same way: a slash
// in an expression position starts a regex, anywhere else it is division.
function stripComments(src) {
  let out = "";
  let i = 0;
  let last = "";
  const EXPR_AFTER = "([{,;:=+-*/%!&|^~?<>\n";
  const KEYWORDS = /\b(return|case|in|of|typeof|instanceof|new|delete|void|do|else|yield|await|throw)$/;

  const exprPos = () => last === "" || EXPR_AFTER.includes(last) || KEYWORDS.test(out);

  while (i < src.length) {
    const c = src[i];
    if (c === "/" && src[i + 1] === "/") {
      while (i < src.length && src[i] !== "\n") i++;
      continue;
    }
    if (c === "/" && src[i + 1] === "*") {
      i += 2;
      while (i < src.length && !(src[i] === "*" && src[i + 1] === "/")) i++;
      i += 2;
      continue;
    }
    if (c === '"' || c === "'" || c === "`") {
      const q = c;
      out += src[i++];
      while (i < src.length) {
        const d = src[i];
        out += d;
        i++;
        if (d === "\\") { out += src[i]; i++; continue; }
        if (d === q) break;
      }
      last = "x";
      continue;
    }
    if (c === "/" && exprPos()) {
      out += src[i++];
      let inClass = false;
      while (i < src.length) {
        const d = src[i];
        out += d;
        i++;
        if (d === "\\") { out += src[i]; i++; continue; }
        if (d === "[") inClass = true;
        else if (d === "]") inClass = false;
        else if (d === "/" && !inClass) break;
      }
      last = "x";
      continue;
    }
    out += c;
    if (!/\s/.test(c) || c === "\n") last = c;
    i++;
  }
  return out;
}

// Every statement in the runtime ends in `;` or `}`, so joining lines with a
// space is always valid — there is nothing here that relies on a newline to
// terminate it. The build verifies that claim with `node --check` rather than
// trusting it.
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
  const runtime = reflow(stripComments(readText(RUNTIME)));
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

// Control characters are the one thing `node --check` will not catch for us.
// Node accepts a raw NUL inside a string literal; QuickJS's tokenizer rejects
// it, so the file parses on the PC, survives the checksummed push intact, and
// then fails to evaluate on the panel with a syntax error pointing at a line
// that looks perfectly fine. Found exactly that way, once.
function checkCharacters(path, text) {
  for (let i = 0; i < text.length; i++) {
    const c = text.charCodeAt(i);
    if (c > 31 || c === 9 || c === 10 || c === 13) continue;
    const line = text.slice(0, i).split("\n").length;
    const col = i - text.lastIndexOf("\n", i - 1);
    throw new Error(
      `${path}:${line}:${col}: control character U+${c.toString(16).padStart(4, "0")} in the source.\n` +
      `  Node accepts it, QuickJS does not — this would fail only on the board.`);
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
