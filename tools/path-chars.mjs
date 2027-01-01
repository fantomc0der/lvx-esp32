// path-chars.mjs — which paths in a script have a control character in them.
//
// The board's filesystem ends a path at the first character below U+0020, so the firmware
// refuses one that has such a character with a TypeError, and a script finds out when it
// runs. Here a literal that is the path of a call, or a part of it, is looked at on the PC:
// "C:\new" is the usual way to come by one. A path in a constant or a variable is left to
// the board.

import { tokenize, isPunc, isName, matchGroup, splitOn } from "./widget-methods.mjs";
import { results } from "./font-glyphs.mjs";
import { splitLines } from "./jsx.mjs";

// How many of a call's first arguments are paths. Each function of fs takes one,
// but for available(), which takes nothing.
const pathsOf = (object, name) =>
  object === "fs" ? (name === "rename" ? 2 : 1) : object === "sys" && ["launch", "pin"].includes(name) ? 1 : 0;

// An app is sloppy code, so a string can have octal escapes. In a template one is an error, and
// only a \0 that no digit follows is none. \8 and \9 are the digits themselves.
const escapes = octal => new RegExp(String.raw`\\(?:u\{([0-9a-fA-F]+)\}|u([0-9a-fA-F]{4})|x([0-9a-fA-F]{2})|(${octal})|(\r\n|[^]))`, "g");
const IN_STRING = escapes("[0-3][0-7]{0,2}|[4-7][0-7]?"), IN_TEMPLATE = escapes("0(?![0-9])");
const NAMED = { b: "\b", t: "\t", n: "\n", v: "\v", f: "\f", r: "\r" };

// The first control character that a literal's source text stands for, or undefined.
const controlChar = (text, escape) => text.replace(escape, (all, braced, four, two, octal, one) => {
  if (octal !== undefined) return String.fromCharCode(parseInt(octal, 8));
  const hex = braced ?? four ?? two;
  if (hex !== undefined) return String.fromCodePoint(parseInt(hex, 16));
  return /[\r\n\u2028\u2029]/.test(one) ? "" : NAMED[one] ?? one;   // a continued line has no break
}).match(/[\0-\x1f]/)?.[0];

const SKIP = /(?:\/\/|\/\*).*\bcheck-js-api:\s*control character on purpose\b/;

// Reports { line, call, code } for each literal. `written` is as for findUndrawable(), and a
// template that spans lines takes the comment after its last.
export function findControlChars(src, written = src) {
  const { tokens } = tokenize(src);
  const lines = splitLines(written);
  const problems = [];
  tokens.forEach((t, k) => {
    const name = tokens[k + 2];
    if (!isName(t) || t.dotted || !isPunc(tokens[k + 1], ".") || !isPunc(tokens[k + 3], "(")) return;
    const close = matchGroup(tokens, k + 3);   // -1 if it never ends, which leaves no argument
    const literals = new Set();
    for (const arg of splitOn(tokens, k + 4, close, ",").slice(0, pathsOf(t.v, name.v))) results(tokens, ...arg, literals);
    for (const literal of literals) {
      // String.raw`\n` is no line break, and what another tag makes of it is its own.
      if (isName(tokens[tokens.indexOf(literal) - 1]) || SKIP.test(lines[literal.line - 1])) continue;
      const escape = literal.str === undefined ? IN_TEMPLATE : IN_STRING;
      const c = literal.pieces.map(piece => controlChar(piece.text, escape)).find(c => c !== undefined);
      if (c !== undefined) problems.push({ line: literal.line, call: `${t.v}.${name.v}()`, code: c.charCodeAt(0) });
    }
  });
  return problems;
}

export const describeControlChar = ({ call, code }) =>
  `${call} is given a path with a control character in it, U+${code.toString(16).toUpperCase().padStart(4, "0")}, which the board refuses`;
