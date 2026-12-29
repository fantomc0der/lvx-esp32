// test-font-glyphs.mjs — is what font-glyphs.mjs says about LVGL true?
//
//   node tools/test-font-glyphs.mjs [path to the lvgl library]
//
// The tables there are written out by hand because LVGL is not in this repo.
// This reads the real ones: the character map of every Montserrat size a board
// enables, the LV_SYMBOL_* macros, and lv_text_is_marker(). With a path it must
// find LVGL there, which is how CI's firmware job runs it. With none it looks
// where the Arduino IDE and the host build put it, and skips if neither did.

import { existsSync, readFileSync, readdirSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";
import { TEXT_RANGES, SYMBOLS, MARKER_RANGES } from "./font-glyphs.mjs";

const given = process.argv[2];
const lvgl = given ?? [
  join(homedir(), "Documents/Arduino/libraries/lvgl"),
  join(homedir(), "Arduino/libraries/lvgl"),
  "firmware/host-test/.build/_deps/lvgl-src",
].find(existsSync);
if (!lvgl) {
  console.log("skipped — LVGL is not installed here; pass its path to run this");
  process.exit(0);
}

let passed = 0;
const failures = [];
const list = codes => [...codes].sort((a, b) => a - b).map(c => c.toString(16)).join(" ");

function same(actual, expected, what) {
  const lvglOnly = [...actual].filter(c => !expected.has(c));
  const tableOnly = [...expected].filter(c => !actual.has(c));
  if (!lvglOnly.length && !tableOnly.length) passed++;
  else failures.push(`${what}\n  only in LVGL:  ${list(lvglOnly)}\n  only in table: ${list(tableOnly)}`);
}

function expand(ranges) {
  const out = new Set();
  for (const [from, to] of ranges) for (let c = from; c <= to; c++) out.add(c);
  return out;
}

const read = path => readFileSync(join(lvgl, "src", path), "utf8");

// The code points a font's cmaps[] maps to a glyph: a whole range, or the
// offsets into it that a sparse map lists.
function covered(source) {
  const lists = new Map([...source.matchAll(/uint16_t (\w+)\[\] = \{([^}]*)\}/g)]
    .map(m => [m[1], m[2].match(/0x[0-9a-f]+/gi).map(Number)]));
  const out = new Set();
  const maps = source.match(/cmaps\[\] = \{([\s\S]*?)\n\};/)[1];
  for (const [, start, length, unicodes, type] of maps.matchAll(
    /range_start = (\d+), \.range_length = (\d+),[^}]*?unicode_list = (\w+),[^}]*?type = LV_FONT_FMT_TXT_CMAP_(\w+)/g)) {
    if (type === "FORMAT0_TINY") for (let k = 0; k < +length; k++) out.add(+start + k);
    else if (type === "SPARSE_TINY") for (const k of lists.get(unicodes)) out.add(+start + k);
    else throw new Error(`a ${type} character map, which this cannot read`);
  }
  return out;
}

const table = new Set([...expand(TEXT_RANGES), ...Object.values(SYMBOLS)]);
for (const board of readdirSync("firmware/boards")) {
  const conf = readFileSync(join("firmware/boards", board, "lv_conf.h"), "utf8");
  const sizes = [...conf.matchAll(/^#define LV_FONT_MONTSERRAT_(\d+)\s+1\b/gm)].map(m => m[1]);
  if (!sizes.length) failures.push(`${board} enables no Montserrat size`);
  for (const size of sizes)
    same(covered(read(`font/lv_font_montserrat_${size}.c`)), table, `${board}, Montserrat ${size}`);
}

const macros = [...read("font/lv_symbol_def.h").matchAll(/#define LV_SYMBOL_(\w+)\s+"((?:\\x\w\w)+)"/g)]
  .map(m => [m[1].toLowerCase(), Buffer.from(m[2].replaceAll("\\x", ""), "hex").toString("utf8").codePointAt(0)])
  .filter(([name]) => name !== "dummy");   // U+F8FF, which no font draws
const shown = entries => entries.map(([name, code]) => `${name}=${code.toString(16)}`).join(" ");
if (shown(macros) === shown(Object.entries(SYMBOLS))) passed++;
else failures.push(`LV_SYMBOL_*\n  LVGL:  ${shown(macros)}\n  table: ${shown(Object.entries(SYMBOLS))}`);

const marker = read("misc/lv_text_private.h").match(/lv_text_is_marker\(uint32_t letter\)\s*\{([\s\S]*?)\n\}/)[1];
same(expand([
  ...[...marker.matchAll(/letter < (0x\w+)/g)].map(m => [0, m[1] - 1]),
  ...[...marker.matchAll(/letter == (0x\w+)/g)].map(m => [+m[1], +m[1]]),
  ...[...marker.matchAll(/letter >= (0x\w+) && letter <= (0x\w+)/g)].map(m => [+m[1], +m[2]]),
]), expand(MARKER_RANGES), "lv_text_is_marker()");

if (failures.length) {
  for (const f of failures) console.error(`FAIL ${f}`);
  process.exit(1);
}
console.log(`ok — ${passed} tables match LVGL at ${lvgl}`);
