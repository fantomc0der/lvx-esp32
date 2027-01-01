// font-glyphs.mjs — which characters the compiled fonts can draw, and which
// string literals ask for one they cannot.
//
// LVGL draws a character its font lacks as an empty box, and nothing reports
// it, on the PC or on the panel. Every Montserrat size a board enables carries
// the same glyphs: the tables below. LVGL is not in this repo, so they are
// written out here, and tools/test-font-glyphs.mjs compares them with its
// sources wherever those are installed, which includes CI's firmware job.
//
// What a string is for decides how sure the scan can be. A literal that is the
// text of a widget (a `text` prop, a child of a <label>, a row given to a list)
// is certain to be drawn. Any other may be a label's text kept in a constant or
// may never leave the script, so it is only worth a warning. What console.*()
// is given is not looked at, nor is a comment or a regular expression.

import { tokenize, isPunc, isName, matchGroup, splitOn, walkWidgetCalls } from "./widget-methods.mjs";
import { splitLines } from "./jsx.mjs";

// First and last code point of each run the fonts cover, symbols aside.
export const TEXT_RANGES = [[0x20, 0x7E], [0xB0, 0xB0], [0x2022, 0x2022]];

// lv.symbol: LVGL's LV_SYMBOL_* macros by name.
export const SYMBOLS = {
  bullet: 0x2022, audio: 0xF001, video: 0xF008, list: 0xF00B, ok: 0xF00C,
  close: 0xF00D, power: 0xF011, settings: 0xF013, home: 0xF015, download: 0xF019,
  drive: 0xF01C, refresh: 0xF021, mute: 0xF026, volume_mid: 0xF027, volume_max: 0xF028,
  image: 0xF03E, tint: 0xF043, prev: 0xF048, play: 0xF04B, pause: 0xF04C, stop: 0xF04D,
  next: 0xF051, eject: 0xF052, left: 0xF053, right: 0xF054, plus: 0xF067,
  minus: 0xF068, eye_open: 0xF06E, eye_close: 0xF070, warning: 0xF071, shuffle: 0xF074,
  up: 0xF077, down: 0xF078, loop: 0xF079, directory: 0xF07B, upload: 0xF093,
  call: 0xF095, cut: 0xF0C4, copy: 0xF0C5, save: 0xF0C7, bars: 0xF0C9,
  envelope: 0xF0E0, charge: 0xF0E7, paste: 0xF0EA, bell: 0xF0F3, keyboard: 0xF11C,
  gps: 0xF124, file: 0xF15B, wifi: 0xF1EB, battery_full: 0xF240, battery_3: 0xF241,
  battery_2: 0xF242, battery_1: 0xF243, battery_empty: 0xF244, usb: 0xF287,
  bluetooth: 0xF293, trash: 0xF2ED, edit: 0xF304, backspace: 0xF55A, sd_card: 0xF7C2,
  new_line: 0xF8A2,
};

// What LVGL gives no width, so that no box appears either: lv_text_is_marker().
export const MARKER_RANGES = [
  [0x00, 0x1F], [0x061C, 0x061C], [0x115F, 0x1160], [0x180B, 0x180E], [0x200B, 0x200F],
  [0x2028, 0x202F], [0x205F, 0x206F], [0xFEFF, 0xFEFF], [0xF8FF, 0xF8FF],
];

const symbolCodes = new Set(Object.values(SYMBOLS));
const within = (code, ranges) => ranges.some(([from, to]) => code >= from && code <= to);

export const drawable = code =>
  within(code, TEXT_RANGES) || symbolCodes.has(code) || within(code, MARKER_RANGES);

// The names in bindings_lv.cpp's kSymbols[], as [name, macro]. Throws rather
// than returning none, as deriveModel() does.
export function deriveSymbols(cSource) {
  const block = cSource.match(/kSymbols\[\]\s*=\s*\{([\s\S]*?)\};/);
  const rows = [...(block?.[1] ?? "").matchAll(/\{\s*"(\w+)"\s*,\s*LV_SYMBOL_(\w+)\s*\}/g)];
  if (!rows.length) throw new Error("no symbols found — kSymbols[] moved");
  return rows.map(m => [m[1], m[2]]);
}

// Every `lv.symbol.<name>` that is not in the table, as { line, name }.
export function findUnknownSymbols(src, names) {
  const { tokens } = tokenize(src);
  const problems = [];
  tokens.forEach((t, k) => {
    if (!isName(t) || t.v !== "lv" || t.dotted) return;
    if (!isPunc(tokens[k + 1], ".") || tokens[k + 2]?.v !== "symbol") return;
    const name = tokens[k + 4];
    if (name?.dotted && !names.has(name.v)) problems.push({ line: name.line, name: name.v });
  });
  return problems;
}

// ---------------------------------------------------------------- literals

const ESCAPE = /\\(?:u\{([0-9a-fA-F]+)\}|u([0-9a-fA-F]{4})|x([0-9a-fA-F]{2})|[^])/g;

// The characters a literal's source text stands for, as { code, line }, with
// \u escapes read and a pair of surrogate escapes joined.
function characters({ text, line }) {
  return splitLines(text).flatMap((part, k) => {
    const decoded = part.replace(ESCAPE, (all, braced, four, two) => {
      const hex = braced ?? four ?? two;
      // Of any other escape, the character itself: \n counts as an n, which every
      // font has. The line breaks themselves are left out, as they draw nothing.
      return hex === undefined ? all.slice(1) : String.fromCodePoint(parseInt(hex, 16));
    });
    return [...decoded].map(c => ({ code: c.codePointAt(0), line: line + k }));
  });
}

const COMPARES = new Set(["===", "!==", "==", "!=", "<", ">", "<=", ">="]);

// Adds to `out` the literals in tokens[from, to) that can be what the expression
// evaluates to, or part of it: through ?:, +, ||, parentheses, an array and a
// template's ${ }. An argument, an index and an operand of a comparison are not.
export function results(tokens, from, to, out) {
  for (let k = from; k < to; k++) {
    const t = tokens[k];
    const prev = k > from ? tokens[k - 1] : undefined;
    const next = tokens[k + 1];
    if (isPunc(t, "(") || isPunc(t, "[") || isPunc(t, "{")) {
      const follows = prev && prev.kind !== "edge" && (prev.kind !== "punc" || isPunc(prev, ")") || isPunc(prev, "]"));
      if (!follows && !isPunc(t, "{")) continue;
      k = matchGroup(tokens, k);
      if (k === -1) return;
    } else if (t.pieces) {
      let before = k - 1;
      while (tokens[before].sub > t.sub) before--;
      const compared = [tokens[before], next].some(n => COMPARES.has(n?.v));
      if (!compared && !isPunc(next, ".") && !isPunc(next, "?.") && !isPunc(next, "[")) out.add(t);
    }
  }
}

const TEXT_PROPS = new Set(["text", "placeholder", "options"]);

// The literals certain to be drawn by a widget.
function drawnLiterals(tokens, classOfTag) {
  const out = new Set();

  const fromProps = (open, keys) => {
    if (!isPunc(tokens[open], "{")) return;
    for (const [from, to] of splitOn(tokens, open + 1, matchGroup(tokens, open), ",")) {
      const key = tokens[from];
      if (keys.has(key?.str ?? key?.v) && isPunc(tokens[from + 1], ":")) results(tokens, from + 2, to, out);
    }
  };
  const args = open => splitOn(tokens, open + 1, matchGroup(tokens, open), ",");

  walkWidgetCalls(tokens, classOfTag, {
    onMaker: (tag, open) => fromProps(args(open)[1]?.[0], TEXT_PROPS),
    onMethod(tag, receiver, method, open) {
      if (method.v === "set") fromProps(open + 1, TEXT_PROPS);
      if (method.v === "add" || method.v === "addTab") results(tokens, ...args(open)[0], out);
    },
  });

  // h("label", { text: "a" }, "b"), which is what a JSX element becomes. Only a
  // lowercase tag is a widget; what a component does with a prop is its own.
  tokens.forEach((t, k) => {
    if (!isName(t) || t.v !== "h" || t.dotted || !isPunc(tokens[k + 1], "(")) return;
    const [tag, props, ...children] = args(k + 1);
    if (tokens[tag[0]].str === undefined) return;
    fromProps(props?.[0], tokens[tag[0]].str === "tab" ? new Set(["name"]) : TEXT_PROPS);
    for (const child of children) results(tokens, ...child, out);
  });
  return out;
}

const SKIP = /(?:\/\/|\/\*).*\bcheck-js-api:\s*undrawable character on purpose\b/;

// Reports { line, code, drawn } once per character and line, for each string
// literal in `src` holding a character no font here has. `drawn` is whether the
// literal is certain to reach a widget. `written` is the file as its author sees
// it: the JSX transform keeps line numbers but can drop the comment that opts a
// line out. A template spanning lines can only take one after its last.
export function findUndrawable(src, model, written = src) {
  const { tokens } = tokenize(src);
  const lines = splitLines(written);
  const drawn = drawnLiterals(tokens, model.classOfTag);
  const found = new Map();

  for (let k = 0; k < tokens.length; k++) {
    const t = tokens[k];
    if (isName(t) && t.v === "console" && !t.dotted && isPunc(tokens[k + 1], ".") &&
        isPunc(tokens[k + 3], "(")) {
      const close = matchGroup(tokens, k + 3);
      if (close !== -1) k = close;
      continue;
    }
    for (const { code, line } of (t.pieces ?? []).flatMap(characters)) {
      if (drawable(code) || SKIP.test(lines[line - 1]) || SKIP.test(lines[t.line - 1])) continue;
      const key = `${line} ${code}`;
      found.set(key, { line, code, drawn: drawn.has(t) || !!found.get(key)?.drawn });
    }
  }
  return [...found.values()].sort((a, b) => a.line - b.line);
}

export function describeUndrawable({ code, drawn }) {
  const name = `"${String.fromCodePoint(code)}" (U+${code.toString(16).toUpperCase().padStart(4, "0")})`;
  return drawn
    ? `${name} is not in the compiled fonts, so the panel draws a box for it`
    : `warning: ${name} is not in the compiled fonts: a box, if this string reaches a widget`;
}
