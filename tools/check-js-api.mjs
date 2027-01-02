// check-js-api.mjs — verify the scripts only call bindings that exist.
//
// The selftest in app/selftest.js is the real check, but it needs the board.
// This is the part that can run without hardware: it reads the names the C
// layer actually registers and compares them against what the scripts call,
// so a typo or a binding removed from C fails the build instead of failing
// on the device.
//
//   node tools/check-js-api.mjs [directory of scripts, default app/ and examples/]
//
// Five checks, the first three derived from the C rather than restated here. Namespaced
// calls (lv.x, sys.x, fs.x, wifi.x, fetch) are checked against the names the
// layer registers. Widget methods are checked against the kind of widget they
// are called on, so `lv.label(p, {}).push(3)` fails here instead of on the
// panel — but only where the file leaves no doubt about the receiver's kind;
// see tools/widget-methods.mjs for what that means and what it skips. So is the
// parent a maker is given, and in a .jsx source what is written inside an element,
// since some kinds cannot have a widget made inside them.
//
// Props are checked against the keys read_props() reads and the kinds of widget
// each one has an effect on. The board ignores the rest by design, so that a
// script degrades on older firmware; here `<label flexAling="center" />` and
// `<label points={8} />` both fail. Covered: JSX attributes on lowercase tags in
// .jsx sources (where the names app/lib/ui.js handles itself are read from it),
// and object literals passed to a maker or to .set() on a widget whose kind is
// certain. A line that means it says so with
// `check-js-api: ignored prop on purpose` in a comment. See
// tools/widget-props.mjs.
//
// String literals are checked for characters the compiled fonts cannot draw,
// which the panel shows as an empty box. One that is certainly a widget's text
// fails; any other gets a warning, since the scan cannot tell a label's text kept
// in a constant from a string that never leaves the script. Opt out with
// `check-js-api: undrawable character on purpose`. See tools/font-glyphs.mjs.
//
// A string literal that is a path, or a part of one, in a call of fs, sys.launch() or
// sys.pin() fails with a control character in it, which the board refuses when the script
// runs. Opt out with `check-js-api: control character on purpose`. See tools/path-chars.mjs.
//
// Two ways to write a box get a warning: one that scrolls and is not clickable, and one that
// is as large as what is in it with nothing in it but sizes in percent. Opt out with
// `check-js-api: scroll without clickable on purpose` and `check-js-api: percentage of
// nothing on purpose`. So does a handler on a widget that is made without `clickable` and is
// not given it, which is never called. Opt out with `check-js-api: handler without clickable
// on purpose`. See tools/box-props.mjs.
//
// A line break that the board reads another way than Node (a lone CR, U+2028 or U+2029)
// fails in any script, since not every one of them comes out of the build.
//
// Still unchecked: other prop values, props reached through a spread, a variable or a
// computed key, and hand-written h("tag", {...}) calls.

import { existsSync, readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";
import { deriveModel, findWrongKindCalls, findWrongParents } from "./widget-methods.mjs";
import { derivePropModel, deriveJsxModel, findBadProps, findBadJsxProps, findWrongJsxParents,
         describeBadProp, describeWrongJsxParent } from "./widget-props.mjs";
import { deriveSymbols, findUnknownSymbols, findUndrawable, describeUndrawable } from "./font-glyphs.mjs";
import { findControlChars, describeControlChar } from "./path-chars.mjs";
import { findBoxProps, findJsxBoxProps, describeBoxProp } from "./box-props.mjs";
import { findOddLineEnd, splitLines, transformJsx } from "./jsx.mjs";

const SRC = "firmware/lvgl-js-bindings/src";
// The scripts that ship and the examples, unless a directory is named — which is
// how the tests point it at a script that is supposed to fail.
const SCRIPTS = process.argv[2] ? [process.argv[2]] : ["app", ...(existsSync("examples") ? ["examples"] : [])];

const cFiles = readdirSync(SRC)
  .filter(f => f.endsWith(".cpp"))
  .map(f => [f, readFileSync(join(SRC, f), "utf8")]);

const cSource = cFiles.map(([, text]) => text).join("\n");

// JS_SetPropertyStr(ctx, <target>, "<name>", ...) — the one call that publishes
// anything to scripts, so collecting it by target gives the whole surface.
//
// Collected per file, because the target is a C local whose name is not unique
// across the layer: several modules build their object in a variable called `o`.
// Merging those would let fs.<a sys or wifi key> pass this check.
const registered = {};      // target -> Set(name), merged across files
const perFile = {};         // file -> { target -> Set(name) }
for (const [file, text] of cFiles) {
  perFile[file] = {};
  for (const m of text.matchAll(/JS_SetPropertyStr\(\s*ctx,\s*(\w+),\s*"([^"]+)"/g)) {
    (registered[m[1]] ??= new Set()).add(m[2]);
    (perFile[file][m[1]] ??= new Set()).add(m[2]);
  }
}

// Widget constructors come from a table rather than individual calls.
const makers = new Set();
const makersBlock = cSource.match(/kMakers\[\]\s*=\s*\{([\s\S]*?)\};/);
if (makersBlock) {
  for (const m of makersBlock[1].matchAll(/"(\w+)"/g)) makers.add(m[1]);
}

const surface = {
  lv: new Set([...(registered.lv ?? []), ...makers]),
  sys: registered.sys ?? new Set(),
  // The fs module builds its object in a local called `o`, so it has to be read
  // from its own file only — `o` is used the same way in bindings_sys.cpp and
  // bindings_wifi.cpp for the objects sys.info() and wifi.status() return.
  fs: perFile["bindings_fs.cpp"]?.o ?? new Set(),
  wifi: registered.wifi ?? new Set(),
};
const globals = registered.global ?? new Set();

for (const [ns, names] of Object.entries(surface)) {
  if (names.size === 0) {
    console.error(`error: found no bindings for "${ns}" — did the C layer move?`);
    process.exit(2);
  }
}

// Which widget methods each kind of widget accepts, read out of the maker
// table and the guards inside the methods themselves. It throws rather than
// coming back empty, for the same reason as the check above: a table that
// quietly emptied would pass every script instead of failing loudly.
let widgets, props, symbols;
try {
  widgets = deriveModel(cSource);
  props = derivePropModel(cSource, widgets);
  symbols = new Set(deriveSymbols(cSource).map(([name]) => name));
} catch (e) {
  console.error(`error: ${e.message}`);
  process.exit(2);
}

// ---------------------------------------------------------------- scripts

function* scripts(dir) {
  for (const e of readdirSync(dir, { withFileTypes: true })) {
    const p = join(dir, e.name);
    if (e.isDirectory()) yield* scripts(p);
    else if (/\.jsx?$/.test(e.name)) yield p;
  }
}

let problems = 0;
let warnings = 0;

function reportUndrawable(file, found) {
  for (const f of found) {
    console.error(`${file}:${f.line}  ${describeUndrawable(f)}`);
    if (f.drawn) problems++; else warnings++;
  }
}

function reportControlChars(file, found) {
  for (const f of found) {
    console.error(`${file}:${f.line}  ${describeControlChar(f)}`);
    problems++;
  }
}

function reportBoxProps(file, found) {
  for (const f of found) {
    console.error(`${file}:${f.line}  ${describeBoxProp(f)}`);
    warnings++;
  }
}

// The component runtime reaches its widgets through lv[tag](), which the scan
// below cannot see, so its tag table is checked against the makers directly.
// Without this, dropping a maker from C would break every JSX app using that
// element with nothing failing until the panel showed it.
const RUNTIME = "app/lib/ui.js";
let jsxProps = null;
try {
  const text = readFileSync(RUNTIME, "utf8");
  try {
    jsxProps = deriveJsxModel(text, props, widgets);
  } catch (e) {
    console.error(`${RUNTIME}  ${e.message}`);
    problems++;
  }
  const block = text.match(/HOST_TAGS\s*=\s*\[([\s\S]*?)\]/);
  if (!block) {
    console.error(`${RUNTIME}  HOST_TAGS is gone — this check can no longer see the element list`);
    problems++;
  } else {
    for (const m of block[1].matchAll(/"(\w+)"/g)) {
      if (!surface.lv.has(m[1])) {
        console.error(`${RUNTIME}  <${m[1]}> has no lv.${m[1]}() maker behind it`);
        problems++;
      }
    }
  }
} catch {
  // No runtime in the tree is fine; it is an app-layer library, not firmware.
}

for (const file of SCRIPTS.flatMap(d => [...scripts(d)])) {
  const text = readFileSync(file, "utf8");

  const odd = findOddLineEnd(text);
  if (odd) {
    console.error(`${file}:${odd.line}:${odd.column}  ${odd.message}`);
    problems++;
  }

  // Props and characters are read from the source: other calls are checked in the built .js.
  if (file.endsWith(".jsx")) {
    if (!jsxProps) continue;
    try {
      for (const p of findBadJsxProps(text, jsxProps, file)) {
        console.error(`${file}:${p.line}  ${describeBadProp(p)}`);
        problems++;
      }
      for (const p of findWrongJsxParents(text, jsxProps, file)) {
        console.error(`${file}:${p.line}  ${describeWrongJsxParent(p)}`);
        problems++;
      }
      const plain = transformJsx(text, file);
      reportUndrawable(file, findUndrawable(plain, widgets, text));
      reportControlChars(file, findControlChars(plain, text));
      reportBoxProps(file, [...findJsxBoxProps(text, widgets, file), ...findBoxProps(plain, widgets, text)]);
    } catch (e) {
      console.error(e.message);   // the transform's own errors carry file:line
      problems++;
    }
    continue;
  }

  for (const m of text.matchAll(/\b(lv|sys|fs|wifi)\.(\w+)\s*\(/g)) {
    const [, ns, name] = m;
    if (!surface[ns].has(name)) {
      const line = splitLines(text.slice(0, m.index)).length;
      console.error(`${file}:${line}  ${ns}.${name}() is not a binding`);
      problems++;
    }
  }

  if (/\bfetch\s*\(/.test(text) && !globals.has("fetch")) {
    console.error(`${file}  calls fetch() but it is not registered`);
    problems++;
  }

  for (const p of findWrongKindCalls(text, widgets)) {
    console.error(
      `${file}:${p.line}  ${p.receiver} is an lv.${p.tag}, and .${p.method}() ` +
      (p.allowed ? `only works on ${p.allowed.map(k => `lv.${k}`).join(" or ")}` : "refuses that kind"));
    problems++;
  }

  for (const p of findWrongParents(text, widgets)) {
    console.error(`${file}:${p.line}  lv.${p.tag}() is given an lv.${p.parent} as its parent, which refuses other widgets`);
    problems++;
  }

  for (const s of findUnknownSymbols(text, symbols)) {
    console.error(`${file}:${s.line}  lv.symbol.${s.name} is not a symbol`);
    problems++;
  }

  // A built file's characters and boxes are reported against its source, where the
  // author can act on them, unless that source is not here.
  const source = text.match(/^\/\/ GENERATED by tools\/build-app\.mjs from (\S+)/)?.[1];
  if (!source || !existsSync(source)) {
    reportUndrawable(file, findUndrawable(text, widgets));
    reportControlChars(file, findControlChars(text));
    reportBoxProps(file, findBoxProps(text, widgets));
  }

  for (const p of findBadProps(text, props, widgets)) {
    console.error(`${file}:${p.line}  ${describeBadProp(p)}`);
    problems++;
  }
}

const total = Object.values(surface).reduce((n, s) => n + s.size, 0);
if (problems) {
  console.error(`\n${problems} problem(s) against ${total} known bindings`);
  process.exit(1);
}
console.log(`ok — scripts only use the ${total} bindings and ${props.all.size} props the C layer has` +
            (warnings ? `, with ${warnings} warning(s)` : ""));
