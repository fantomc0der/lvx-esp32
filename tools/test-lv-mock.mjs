// test-lv-mock.mjs: the fake board's own tests.
//
//   node tools/test-lv-mock.mjs
//
// Every PC-side test of an app believes what lv-mock.mjs tells it, so the parts
// that stand in for the board's behaviour (when timers fire, what raises
// `change`, how storage fails) are pinned down here.

import { readFileSync } from "node:fs";
import { makeLv, makeFs, makeSys, makeWifi, makeFetch, makeConsole, MADE_OF_PARTS, ALIGNS, RAISES, READS, PLAIN, START_BACKLIGHT, WORDS, CODE_PAGE, shortName } from "./lv-mock.mjs";
import { docBlocks } from "./doc-blocks.mjs";
import { deriveModel } from "./widget-methods.mjs";

let passed = 0;
const failures = [];

function eq(actual, expected, what) {
  const a = JSON.stringify(actual), b = JSON.stringify(expected);
  if (a !== b) throw new Error(`${what || "value"}:\n  expected: ${b}\n  actual:   ${a}`);
}

function throws(fn, type, text) {
  try { fn(); } catch (e) {
    if (e instanceof type && e.message.includes(text)) return;
    throw new Error(`expected ${type.name} "${text}", got ${e}`);
  }
  throw new Error(`expected ${type.name} "${text}", nothing was thrown`);
}

async function rejects(promise, type, text) {
  let error = null;
  try { await promise; } catch (e) { error = e; }
  throws(() => { if (error) throw error; }, type, text);
}

const tests = [];
const it = (name, fn) => tests.push([name, fn]);

function find(w, match, out = []) {
  for (const k of w.kids) { if (match(k)) out.push(k); find(k, match, out); }
  return out;
}

// The dashboard as the card holds it. It sizes itself from lv.size(), measures
// a column in an effect, polls on a timer, and feeds a chart.
function runVitals(options, sys) {
  const env = makeLv(options);
  new Function("lv", "sys", "wifi", "console", readFileSync("app/apps/vitals.js", "utf8"))(
    env.lv, sys ?? makeSys({ uptime: env.uptime }), makeWifi(), { log() {}, error: console.error });
  return { ...env, one: match => find(env.screen, match)[0] };
}

// ---------------------------------------------------------------- misuse

it("target() takes a textarea or null, and only on a keyboard", () => {
  const { lv } = makeLv();
  const s = lv.screen();
  const kb = lv.keyboard(s), ta = lv.textarea(s), gone = lv.textarea(s);
  gone.delete();
  const needs = "target() needs an lv.textarea, or null to detach";
  eq(kb.target(ta) === kb, true, "a textarea");
  eq(kb.target(null) === kb, true, "null");
  throws(() => kb.target(lv.label(s)), TypeError, needs);
  throws(() => kb.target(), TypeError, needs);
  throws(() => kb.target(undefined), TypeError, "LvWidget object expected");
  throws(() => kb.target({ tag: "textarea" }), TypeError, "LvWidget object expected");
  throws(() => kb.target(gone), TypeError, "widget has been deleted");
  throws(() => ta.target(ta), TypeError, "target() only works on lv.keyboard widgets");
  kb.delete();
  throws(() => kb.target(ta), TypeError, "widget has been deleted");
});

it("a maker refuses a parent that has been deleted, once it has read the props", () => {
  const { lv, stats } = makeLv();
  const gone = lv.obj(lv.screen()), going = lv.obj(lv.screen());
  gone.delete();
  const made = stats.created;
  throws(() => lv.label(gone), TypeError, "widget has been deleted");
  throws(() => lv.label(going, { get text() { going.delete(); return "x"; } }), TypeError, "widget has been deleted");
  eq(stats.created, made, "widgets made");
});

it("clean() refuses the widgets the firmware does and empties the rest", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8");
  const refused = [...deriveModel(c).refusedByMethod.get("clean")].sort();
  eq([...MADE_OF_PARTS].sort(), refused, "the mock's list");
  const { lv } = makeLv();
  const box = lv.obj(lv.screen());
  for (const tag of refused)
    throws(() => lv[tag](box).clean(), TypeError, "clean() would delete the parts this widget is made of");
  eq(box.clean().kids.length, 0, "children left");
});

it("a maker refuses the parents the firmware does", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8");
  const { classOfTag, refusedParents } = deriveModel(c);
  const { lv, stats } = makeLv();
  for (const tag of classOfTag.keys()) {
    const parent = lv[tag](lv.screen());
    const made = stats.created;
    if (refusedParents.has(classOfTag.get(tag))) {
      throws(() => lv.label(parent), TypeError, `an lv.${tag} cannot have other widgets inside it`);
      eq([parent.kids.length, stats.created], [0, made], `what an lv.${tag} was given`);
    } else {
      eq(lv.label(parent).parent === parent, true, `an lv.${tag} as a parent`);
    }
  }
  eq(lv.label(lv.tabview(lv.screen()).addTab("a")).index(), 0, "a label in a tab");
});

// What lv_obj_move_to_index() does with each, for the middle one of three.
it("index(n) counts back from the end and ignores what is out of range", () => {
  for (const [n, order, moves] of [
    [0, "bac", 1], [1, "abc", 0], [2, "acb", 1], [3, "abc", 0], [4, "abc", 0], [99, "abc", 0],
    [-1, "acb", 1], [-2, "abc", 0], [-3, "bac", 1], [-4, "abc", 0], [-99, "abc", 0],
    [2.9, "acb", 1], ["2", "acb", 1], [NaN, "bac", 1], [null, "bac", 1], [undefined, "bac", 1], [2 ** 32 + 2, "acb", 1],
  ]) {
    const { lv, screen, stats } = makeLv();
    const [, b] = ["a", "b", "c"].map(text => lv.label(screen, { text }));
    eq(b.index(n) === b, true, `index(${n}) returns the widget`);
    eq([screen.kids.map(k => k.props.text).join(""), stats.moves], [order, moves], `index(${n})`);
    eq(b.index(), order.indexOf("b"), `index() after index(${n})`);
    eq(Object.keys(b.props), ["text"], "and leaves the props alone");
  }
  const { lv } = makeLv();
  eq([lv.screen().index(), lv.screen().index(0).index()], [-1, -1], "the screen");
  eq([lv.screen() === lv.screen(), lv.obj(lv.screen()).index()], [false, 0], "another handle on every call, to the one screen");
  lv.screen().clean();
  const l = lv.label(lv.screen());
  throws(() => l.index(Symbol("no")), TypeError, "convert");
  throws(() => l.index({ valueOf() { l.delete(); return 0; } }), TypeError, "widget has been deleted");
});

it("the screen cannot be hidden, and what is on it can", () => {
  const { lv, screen, fire } = makeLv(), heard = [];
  const b = lv.button(screen, {}).on("press", () => heard.push("press")).on("release", () => heard.push("release"));
  fire(b, "press");
  eq(lv.screen().set({ hidden: true, bg: "#101418" }).index(), -1, "it is taken");
  eq(Object.keys(screen.props), ["bg"], "and ignored, but for what came with it");
  fire(b, "release");
  eq(heard, ["press", "release"], "a finger on it goes on");
  lv.screen().set({ hidden: false });
  eq(Object.keys(screen.props), ["bg"], "false is ignored too");
  b.set({ hidden: true });
  throws(() => fire(b, "click"), Error, "a finger cannot reach this button");
});

const shown = ({ dump, shownTab }, tv) =>
  dump().split("\n").slice(1, -1).map(s => s.match(/name="(.*)"/)[1]).join("") + " " + (shownTab(tv)?.id ?? null);

it("a deleted tab page takes its tab along, and another is shown only for the one that was", () => {
  // Three tabs: the active one, the deleted one, and the page and place shown after.
  for (const [active, gone, page, at] of [
    [0, 0, 1, 0], [0, 1, 0, 0], [0, 2, 0, 0],
    [1, 0, 1, 0], [1, 1, 2, 1], [1, 2, 1, 1],
    [2, 0, 2, 1], [2, 1, 2, 1], [2, 2, 1, 1],
  ]) {
    const env = makeLv();
    const tv = env.lv.tabview(env.screen), pages = ["a", "b", "c"].map(n => tv.addTab(n));
    env.goToTab(tv, active);
    let heard = 0;
    tv.on("change", () => heard++);
    pages[gone].delete();
    const what = `tab ${active} active, ${gone} deleted`;
    eq(shown(env, tv), `${"abc".replace("abc"[gone], "")} ${pages[page].id}`, what);
    eq([tv.kids.indexOf(pages[page]), heard], [at, 0], `${what}: its place, and changes`);
    env.goToTab(tv, 1 - at);
    eq(heard, 1, `${what}: a person still goes to the other`);
  }
});

it("a tabview can lose its last tab and be given another", () => {
  const env = makeLv();
  const tv = env.lv.tabview(env.screen);
  eq(env.shownTab(tv), null, "a new one shows nothing");
  tv.addTab("a").delete();
  eq(env.shownTab(tv), null, "and one that has lost its only tab");
  const b = tv.addTab("b");
  eq(shown(env, tv), `b ${b.id}`);
});

it("moving a tab page leaves the tabs where they are", () => {
  const env = makeLv();
  const tv = env.lv.tabview(env.screen), [a, b, c] = ["a", "b", "c"].map(n => tv.addTab(n));
  c.index(0);
  eq(shown(env, tv), `abc ${c.id}`, "the first tab shows the page moved there");
  a.delete();
  eq(shown(env, tv), `ac ${c.id}`, "and a page takes along the tab it was under");
  eq(b.index(), 1);
});

it("a tabview's value is the tab it shows, held to those there are", () => {
  const env = makeLv();
  const make = (props, names) => {
    const tv = env.lv.tabview(env.screen, props);
    tv.on("change", () => { throw new Error("nobody touched it"); });
    for (const n of names) tv.addTab(n);
    return tv;
  };
  for (const [value, want] of [[0, 0], [1, 1], [2, 2], [9, 2], [-3, 0], [1.9, 1], ["1", 1], ["x", 0], [null, 0]]) {
    const tv = make({}, "abc");
    eq([tv.value(), tv.value(value).value(), env.shownTab(tv) === tv.kids[want]], [0, want, true], `value(${value})`);
    eq(make({}, "abc").value(1).set({ value }).value(), value === null ? 1 : want, `set({ value: ${value} })`);
  }
  eq([make({ value: 1 }, "abc").value(), make({ value: 5 }, "abc").value()], [1, 2], "given before there are tabs");
  const later = (tv, ...names) => { for (const n of names) tv.addTab(n); return tv.value(); };
  eq(later(make({ value: 3 }, "ab"), "c", "d", "e"), 3, "and reached when its tab comes");
  eq(later(make({ value: 3 }, "ab").value(1), "c", "d"), 1, "unless a script says another");
  eq(later(make({ value: 3 }, "ab").set({ value: 0 }), "c", "d"), 0, "in either way");
  const less = make({ value: 3 }, "abc");
  less.kids[0].delete();
  eq(later(less, "d", "e"), 1, "or a tab goes");
  const picked = env.lv.tabview(env.screen, { value: 3 });
  later(picked, "a", "b");
  env.goToTab(picked, 0);
  eq(later(picked, "c", "d"), 0, "or a person picks one");
});

it("a field holds maxLength characters, whichever way they came", () => {
  const { lv, change } = makeLv();
  for (const password of [false, true]) {
    const field = props => lv.textarea(lv.screen(), { password, ...props });
    const got = [
      field({ maxLength: 4, value: "longer" }), field({ value: "longer", maxLength: 4 }),
      field({ maxLength: 4 }).value("longer"), field({ maxLength: 4 }).set({ value: "longer" }),
      field({ value: "longer" }).set({ maxLength: 4 }), field({ maxLength: 4, value: "longer" }).set({ maxLength: 9 }),
    ].map(w => w.value());
    eq(got, Array(6).fill("long"), `password ${password}`);
    eq(field({ maxLength: 4 }).value("°•°•°").value(), "°•°•", "characters, not bytes");
    eq([0, -1].map(maxLength => field({ maxLength, value: "longer" }).value()), ["longer", "longer"], "no limit");
    eq(field({ maxLength: 4, oneLine: true, value: "a\nbcdef" }).value(), "abcd", "a line break takes no room in one line");
    eq(field({ oneLine: true, value: "a\nb" }).value(), "a\nb", "and stays when there is no limit");
    eq([9, 3, 2, 0, -1].map(maxLength => field({ oneLine: true, value: "a\nb" }).set({ maxLength }).value()),
       ["a\nb", "a\nb", "ab", "a\nb", "a\nb"], "or a later one that cuts nothing");
    const typed = field({ maxLength: 3 });
    change(typed, "abcd");
    eq(typed.value(), "abc", "typed");
  }
});

it("flexAlign turns flex on, but not for a widget that was told none", () => {
  const { lv, flow } = makeLv();
  const flows = (w, ...sets) => [flow(w), ...sets.map(p => flow(w.set(p)))].join();
  const at = { flexAlign: "center" };
  const obj = props => lv.obj(lv.screen(), props);
  eq(flows(obj(), { bg: 0 }, at, { flex: "column" }, at, { flex: "none" }, at, { flex: "row" }),
     "none,none,row,column,column,none,none,row");
  eq([obj(at), obj({ flex: "none", ...at }), obj({ ...at, flex: "column-wrap" })].map(flow), ["row", "none", "column-wrap"], "made with both");
  eq(flows(obj({ flex: "row" }), { flex: "diagonal" }, { flex: null }), "row,row,row", "a word it does not know, or none");
  const list = lv.list(lv.screen()), tabs = lv.tabview(lv.screen());
  eq([list, list.add("a"), tabs, tabs.addTab("a")].map(w => flows(w, at)),
     ["column,column", "row,row", "column,column", "none,row"], "the ones LVGL gives a layout");
});

it("a tab nobody can go to", () => {
  const { lv, goToTab, shownTab, screen } = makeLv();
  const tv = lv.tabview(screen), heard = [];
  tv.on("change", (...args) => heard.push(args.slice(1)));
  tv.addTab("a");
  tv.addTab("b");
  goToTab(tv, 0);
  eq(heard, [], "the one shown raises nothing");
  goToTab(tv, 1, 7, 9);
  eq(heard, [[7, 9]], "another says where it was touched");
  throws(() => goToTab(tv, 2), Error, "this tabview has no tab 2");
  const box = lv.obj(screen);
  lv.label(box);
  throws(() => goToTab(box, 0), Error, "this obj has no tab 0");
  throws(() => shownTab(screen), Error, "a screen has no tabs");
  tv.delete();
  throws(() => goToTab(tv, 0), TypeError, "widget has been deleted");
});

it("a getter that throws leaves the widget as it was", () => {
  const { lv, screen, patches, stats } = makeLv();
  const l = lv.label(screen, { text: "before" });
  const props = { text: "after", get pad() { throw new Error("no"); } };
  const sets = stats.sets;
  throws(() => l.set(props), Error, "no");
  eq([l.props.text, patches.length, stats.sets - sets], ["before", 0, 0]);
  throws(() => lv.label(screen, props), Error, "no");
  eq(screen.kids.length, 1, "and makes no widget");
});

it("a getter that deletes the widget makes set() throw", () => {
  const { lv, screen } = makeLv();
  const l = lv.label(screen, { text: "before" });
  throws(() => l.set({ text: "after", get pad() { l.delete(); return 3; } }), TypeError, "widget has been deleted");
  eq(l.props.text, "before");
});

// Each prop whose conversion can run script, with every kind of widget that has it, a value
// that runs `by` as it is converted, and what a Symbol there does: throw or nothing.
const conversions = () => {
  const { lv } = makeLv(), out = [];
  const inside = { pair: v => [0, v], options: v => ["a", v],
                   flex_align: v => ({ 0: "end", get 1() { return `${v}`; } }) };   // an entry is not converted
  for (const [kind, props] of Object.entries(READS)) for (const [key, how] of Object.entries(props)) {
    if (PLAIN.includes(how)) continue;
    for (const tag of Object.keys(lv).filter(t => t === kind || (!kind && !["screen", "size", "textWidth", "timer", "symbol"].includes(t)))) {
      if (key === "value" && !["slider", "bar", "arc", "roller", "dropdown", "tabview", "textarea"].includes(tag)) continue;
      out.push([tag, key, inside[how] ?? (v => v)]);
    }
  }
  return out;
};

it("a value whose conversion throws, or is a Symbol, leaves the widget as it was, or unmade", () => {
  const no = { toString() { throw new Error("no"); }, valueOf() { throw new Error("no"); } };
  const all = conversions();
  eq(all.length > 200, true, `only ${all.length} of them`);
  for (const [tag, key, holding] of all) {
    const { lv, screen, stats } = makeLv();
    const w = lv[tag](screen, { hidden: false }), before = JSON.stringify(w.props), sets = stats.sets;
    for (const [bad, type, why] of [[no, Error, "no"], [Symbol("s"), TypeError, "Symbol"]]) {
      const props = { hidden: true, [key]: holding(bad), scroll: false };
      throws(() => w.set(props), type, why);
      throws(() => lv[tag](screen, props), type, why);
      eq([JSON.stringify(w.props), stats.sets - sets, screen.kids.length], [before, 0, 1], `${tag} ${key} ${why}`);
    }
  }
});

it("a value whose conversion deletes the widget makes set() throw, and nothing is written", () => {
  for (const [tag, key, holding] of conversions()) {
    const { lv, screen } = makeLv();
    const w = lv[tag](screen, { hidden: false }), before = JSON.stringify(w.props);
    const gone = { toString() { w.delete(); return "1"; }, valueOf() { w.delete(); return 1; } };
    throws(() => w.set({ hidden: true, [key]: holding(gone) }), TypeError, "widget has been deleted");
    eq(JSON.stringify(w.props), before, `${tag} ${key}`);
  }
});

it("a value() or a push() whose conversion throws or deletes the widget writes nothing", () => {
  const act = (w, v) => w.tag === "chart" ? w.push(v) : w.value(v);
  for (const tag of ["slider", "textarea", "roller", "tabview", "chart"]) {
    const { lv, screen } = makeLv();
    const w = lv[tag](screen), before = JSON.stringify([w.props, w.pushed, w.active]);
    throws(() => act(w, Symbol("s")), TypeError, "Symbol");
    const gone = { toString() { w.delete(); return "1"; }, valueOf() { w.delete(); return 1; } };
    throws(() => act(w, gone), TypeError, "widget has been deleted");
    eq(JSON.stringify([w.props, w.pushed, w.active]), before, tag);
  }
});

it("an object is what it is converted to, and a Symbol that the board does not convert does nothing", () => {
  const { lv, screen, flow } = makeLv();
  const is = v => ({ toString: () => String(v), valueOf: () => v });
  const w = lv.obj(screen, { align: is("center"), flex: is("column"), w: is(7), text: is("t") });
  eq([w.props.align, flow(w), w.props.w, w.props.text], ["center", "column", 7, "t"]);
  eq(lv.roller(screen, { options: { length: 2, 0: is("a"), 1: 5 }, value: is(1) }).props.value, 1, "options that are no array");
  eq(lv.arc(screen, { range: [is(5), 9] }).value(), 5, "an end of a range");
  const s = Symbol("s");
  eq(flow(lv.obj(screen, { flexAlign: s, range: s, hidden: s, bg: s })), "row");
  eq(lv.dropdown(screen, { options: s }).rows.length, 3, "options");
  eq(lv.switch(screen, { value: s }).value(), true, "a boolean");
});

it("a flexAlign that is no string is read by its entries 0 and 1, in that order, and they are not converted", () => {
  const { lv, screen, flow } = makeLv();
  const read = [], w = lv.obj(screen);
  const at = { get 0() { read.push(0); return "end"; }, get 1() { read.push(1); return "center"; }, get 2() { read.push(2); return "start"; },
               get length() { read.push("length"); return 3; }, toString() { read.push("toString"); return "start"; } };
  w.set({ flexAlign: at });
  eq([read, w.props.flexAlign, flow(w)], [[0, 1], ["end", "center"], "row"]);
  const no = { toString() { throw new Error("converted"); } };
  w.set({ flexAlign: [no, Symbol("s")] });
  eq(w.set({ flexAlign: "between" }).props.flexAlign, "between", "a string");
});

it("a prop that is not in the props is looked for in what they inherit from", () => {
  const { lv, screen } = makeLv();
  const props = Object.create(Object.defineProperty({}, "pad", { get() { return this.more; } }), { more: { value: 4 } });
  eq(lv.obj(screen, props).props.pad, 4, "made");
  eq(lv.obj(screen).set(props).props.pad, 4, "and set");
  const turned = Object.create(Object.defineProperty({}, "rotation", { value: 90 }));
  const hidden = Object.create(Object.defineProperty({}, "hidden", { value: true }));
  eq(lv.obj(screen, hidden).props.hidden, true, "one that is not converted");
  eq([lv.arc(screen, turned).props.rotation, "rotation" in lv.obj(screen, turned).props], [90, false], "one of an arc's");
  eq(lv.obj(screen, Object.assign(Object.create(null), { w: 5 })).props, { w: 5 }, "or nowhere");
});

it("a range that is a number, a boolean or a Symbol is from 0 to 0, and so are the angles", () => {
  const { lv, screen } = makeLv();
  for (const range of [50, true, Symbol("s")]) {
    for (const tag of ["slider", "bar", "arc"]) {
      eq(lv[tag](screen, { range, value: 5 }).value(), 0, tag);
      const w = lv[tag](screen, { value: 5 });
      w.set({ range });
      eq(w.value(), 0, tag + " with .set()");
    }
    eq(lv.arc(screen, { angles: range }).props.angles, [0, 0], "angles");
  }
});

it("a list's add() makes a row without a label if it is given nothing, and one with a label for all else", () => {
  const { lv, screen } = makeLv();
  const list = lv.list(screen);
  for (const args of [[], [""], ["a"], [undefined], [null], [5]]) list.add(...args);
  eq(list.kids.map(row => row.kids.map(k => k.props.text)), [[], [""], ["a"], ["undefined"], ["null"], ["5"]]);
  const [row] = list.kids;
  eq(lv.label(row, { text: "x" }).index(), 0, "so the first in it is the first");
  row.set({ text: "y" });
  eq([row.kids.length, row.kids[0].props.text], [1, "y"], "and has the text");
  throws(() => list.add(Symbol("s")), TypeError, "Symbol");
  eq(list.kids.length, 6);
});

it("textWidth() takes what the board takes, and estimates", () => {
  const { lv } = makeLv();
  eq([lv.textWidth(""), lv.textWidth("ab"), lv.textWidth(12), lv.textWidth("a\nabcd\r\nab")], [0, 16, 16, 32]);
  eq([lv.textWidth("a", { font: 40 }), lv.textWidth("a", { font: 99 }), lv.textWidth("a", { font: "28" }), lv.textWidth("a", { font: null })], [24, 8, 17, 8]);
  eq(lv.textWidth("11:11", { fixedDigits: true }), lv.textWidth("00:00"), "fixedDigits is taken, and every character is as wide here anyway");
  throws(() => lv.textWidth(), TypeError, "textWidth(text, props) needs a text");
  for (const props of [40, null, "28", true]) throws(() => lv.textWidth("a", props), TypeError, "needs an object, as in { font: 28 }");
  throws(() => lv.textWidth(Symbol("s")), TypeError, "Symbol");
  throws(() => lv.textWidth("a", { font: Symbol("s") }), TypeError, "Symbol");
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8");
  for (const [, font] of c.match(/ \*font_by_size\([^]*?\n\}/)[0].matchAll(/case (\d+):/g)) eq(lv.textWidth("a", { font: +font }), Math.round(font * 0.6), font);
  for (const says of ["textWidth(text, props) needs a text", "textWidth(text, props) needs an object, as in { font: 28 }"]) eq(c.includes(says), true, says);
});

it("the props that are asked for are the ones in the C, in that order, each read the same way", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8");
  const body = c.match(/static bool read_props\([^]*?\n\}\n/)[0];
  const found = {};
  let tags = [""];
  for (const line of body.split("\n")) {
    const kinds = [...line.matchAll(/&lv_(\w+)_class/g)].map(([, tag]) => tag === "list_button" ? "row" : tag);
    if (line.startsWith("  if (cls ==")) tags = kinds;
    else if (line.startsWith("      cls ==")) tags.push(...kinds);
    else if (line.startsWith("  in.") || line === "  }") tags = [""];
    const read = line.match(/\bin\.(\w+)\("(\w+)"/);
    if (read) for (const tag of tags) (found[tag] ??= {})[read[2]] = read[1];
  }
  const byKind = reads => Object.keys(reads).sort().map(kind => [kind, Object.entries(reads[kind])]);
  eq(byKind(READS), byKind(found));
});

it("what is read, how often and in what order is what the host test finds on the board's code", () => {
  saysWhatTheHostTestWants("kReadOrder");
});

it("what a call converts, refuses and returns is what the host test finds on the board's code", () => {
  saysWhatTheHostTestWants("kArguments");
});

// Runs a script of test_props.cpp, which the host build runs on the board's code, on the fake lv.
function saysWhatTheHostTestWants(name) {
  const script = HOST_TEST.match(new RegExp(`const char \\*${name} = R"JS\\(([^]*?)\\)JS";`))?.[1];
  const wanted = HOST_TEST.match(new RegExp(`expect_output\\("[^"]*", ${name}, "([^"]*)"\\);`))?.[1];
  if (!script || !wanted) throw new Error(`could not find ${name} in test_props.cpp`);
  const said = [];
  new Function("lv", "console", script)(makeLv().lv, { log: line => said.push(line) });
  eq(said, [wanted]);
}

// The fakes without what only a test calls.
function modules() {
  const { files, dirs, unmount, fail, ...fs } = makeFs(), { nextApp, clockSet, ...sys } = makeSys(), { deliver, ...wifi } = makeWifi();
  return { fs, sys, wifi, unmount, clockSet, deliver };
}

it("what fs, sys, wifi, fetch and console make of a call is what the host test finds on the board's code", async () => {
  const script = WIFI_TEST.match(/const char \*kModules = R"JS\(([^]*?)\)JS";/)?.[1];
  if (!script) throw new Error("could not find kModules in test_wifi.cpp");
  for (const storage of [true, false]) {
    const { fs, sys, wifi, unmount, clockSet, deliver } = modules(), printed = [];
    if (!storage) unmount();
    clockSet(1798761600000);
    const said = () => printed.filter(line => line.startsWith("modules="));
    new Function("fs", "sys", "wifi", "fetch", "console", script)(
      fs, sys, wifi, makeFetch(url => ({ status: +(/^http:\/\/status\/(.*)/.exec(url)?.[1] ?? 200), body: url === "http://large/" ? "x".repeat(128 * 1024 + 1) : url }), wifi), makeConsole(line => printed.push(line)));
    for (let i = 0; i < 100 && !said().length; i++) { deliver(); await new Promise(r => setImmediate(r)); }
    eq(said(), ["modules=true all as it says"], storage ? "with storage" : "without");
  }
});

it("a console prints what the host test finds on the board's code", () => {
  for (const [call, line] of hostTable("kPrinted", WIFI_TEST)) {
    const printed = [];
    new Function("console", call)(makeConsole(text => printed.push(text)));
    eq(printed, [line], call);
  }
});

it("fs and wifi have what the board's have, and what only a test calls", () => {
  const { fs, wifi } = modules();
  for (const [name, on, fake] of [["fs", "o", fs], ["wifi", "wifi", wifi]]) {
    const c = readFileSync(`firmware/lvgl-js-bindings/src/bindings_${name}.cpp`, "utf8");
    eq(Object.keys(fake).sort(), [...c.matchAll(new RegExp(`JS_SetPropertyStr\\(ctx, ${on}, "(\\w+)", JS_NewCFunction`, "g"))].map(m => m[1]).sort(), name);
  }
});

it("a widget of one board is none to another", () => {
  const a = makeLv(), b = makeLv();
  for (const parent of [a.lv.screen(), a.lv.obj(a.lv.screen())]) throws(() => b.lv.label(parent), TypeError, "LvWidget object expected");
  const field = a.lv.textarea(a.lv.screen());
  throws(() => b.lv.keyboard(b.lv.screen()).target(field), TypeError, "LvWidget object expected");
  a.lv.keyboard(a.lv.screen()).target(field);
  eq([a.dump(), b.dump()], ["obj\ntextarea\nkeyboard\n", "keyboard\n"], "nothing was made");
});

it("the board decides which of two conversions runs first, and not the order they are written in", () => {
  const { lv, screen } = makeLv();
  const ran = [];
  const both = (w, act) => ({ get pad() { ran.push("pad"); act(w, "pad"); return 1; }, get text() { ran.push("text"); act(w, "text"); return "t"; } });
  const w = lv.label(screen);
  w.set(both(w, () => {}));
  eq(ran.splice(0), ["text", "pad"], "text is read before pad");
  const fail = (_, key) => { throw new Error(`no ${key}`); };
  throws(() => w.set(both(w, fail)), Error, "no text");
  throws(() => lv.label(screen, both(w, fail)), Error, "no text");
  eq(ran.splice(0), ["text", "text"], "and nothing after one that throws");
  throws(() => w.set(both(w, w => w.delete())), TypeError, "widget has been deleted");
  eq(ran, ["text", "pad"], "the one for text took the widget down, and the one for pad found it gone");
});

it("what the board does not ask for is kept without running a getter", () => {
  const { lv, screen } = makeLv();
  const ran = [], props = { more: 1, get odd() { ran.push("odd"); return 2; }, pad: 2, w: 5, rotation: 3, none: null };
  eq(lv.obj(screen, props).props, { more: 1, pad: 2, w: 5, rotation: 3 }, "in the order the app wrote them");
  const from = Object.create(Object.defineProperty({ odd: 3 }, "w", { value: 7 }), { x: { value: 6, enumerable: true } });
  eq(lv.obj(screen, from).props, { x: 6, w: 7 }, "and then what it inherits, if the board asks for it");
  eq(Object.keys(lv.arc(screen, { range: null, angles: undefined, flexAlign: null }).props), [], "null and undefined are not given");
  const chart = { get seriesColor() { ran.push("seriesColor"); return 0; } };
  lv.chart(screen).set(chart);
  eq(ran, [], "one of a maker's own in .set()");
  lv.chart(screen, chart);
  eq(ran.splice(0), ["seriesColor"], "and in the maker");
  Object.defineProperty(Object.prototype, "pad", { configurable: true, get() { ran.push("pad"); } });
  Object.defineProperty(Object.prototype, "more", { configurable: true, enumerable: true, get() { ran.push("more"); } });
  try {
    lv.list(screen).add("a");
    lv.tabview(screen).addTab("a");
    eq(ran, [], "a row and a tab are made without props");
    eq([undefined, null, 5, "a\0b"].map(name => lv.tabview(screen).addTab(name).props.name), ["undefined", "null", "5", "a"], "with what the name comes to");
    const list = lv.list(screen);
    eq([undefined, null, 5, "a\0b"].map(text => list.add(text).kids[0].props.text), ["undefined", "null", "5", "a"], "as with the text of a row");
    lv.obj(screen, {});
    eq(ran, ["pad"]);
  } finally {
    delete Object.prototype.pad;
    delete Object.prototype.more;
  }
});

// An app's own prop can have a name that every object inherits, and so can a word it gives.
const INHERITED = Object.getOwnPropertyNames(Object.prototype);

it("a prop whose name every object inherits is one like any other that the board does not ask for", () => {
  const { lv, screen, patches } = makeLv();
  eq(INHERITED.includes("toString") && INHERITED.includes("__proto__"), true, "the names");
  for (const name of INHERITED) {
    const own = value => Object.defineProperty({}, name, { enumerable: true, value });
    for (const tag of ["obj", "slider", "roller", "textarea", "row"]) {
      const w = tag === "row" ? lv.list(screen).add() : lv[tag](screen), had = Object.keys(w.props);
      w.set(own(7));
      eq([Object.keys(w.props), w.props[name]], [[...had, name], 7], `${tag}: ${name}`);
      eq(patches.at(-1).keys, [name], `${tag}: ${name}, in the patches`);
    }
    eq(lv.obj(screen, own(7)).props[name], 7, `${name}: made with it`);
    eq(Object.keys(lv.obj(screen, own(null)).props), [], `${name}: null`);
    let ran = 0;
    const got = Object.defineProperty({}, name, { enumerable: true, get() { ran++; return 1; } });
    eq([Object.keys(lv.obj(screen, got).props), ran], [[], 0], `${name}: a getter`);
  }
  eq(Object.keys(lv.obj(screen, JSON.parse('{"__proto__":{"pad":5},"w":3}')).props), ["__proto__", "w"], "and it passes nothing on");
  eq(lv.obj(screen, JSON.parse('{"__proto__":{"pad":5}}')).props.pad, undefined, "a pad in a __proto__ of one's own");
});

it("a word that every object inherits is none of a prop's", () => {
  const { lv, screen, flow } = makeLv();
  const given = { align: "center", font: 20, textAlign: "right", longMode: "dots" };
  for (const name of INHERITED) {
    const w = lv.label(screen, { ...given, flex: "column" });
    w.set({ align: name, font: name, textAlign: name, longMode: name, flex: name });
    eq([Object.keys(given).map(k => w.props[k]), flow(w)], [Object.values(given), "column"], name);
    throws(() => w.on(name, () => {}), TypeError, "unknown event");
  }
});

it("a Proxy is asked for its props and for nothing else, and what was read is kept", () => {
  const { lv, screen, patches } = makeLv();
  const asked = [];
  const watched = target => new Proxy(target, new Proxy({}, { get: (_, trap) => { asked.push(trap); } }));
  const props = { text: "a", pad: 2, more: 1, hidden: null };
  const w = lv.label(screen, watched(props));
  eq([...new Set(asked.splice(0))], ["get"], "a maker");
  eq(w.props, { text: "a", pad: 2 }, "what it was made with");
  w.set(watched({ text: "b", w: 5, more: 1 }));
  eq([...new Set(asked.splice(0))], ["get"], ".set()");
  eq([w.props, patches], [{ text: "b", pad: 2, w: 5 }, [{ tag: "label", keys: ["text", "w"] }]], "in the board's order");
  const heir = Object.create(watched({ pad: 3 }), { more: { value: 1, enumerable: true } });
  eq(lv.obj(screen, heir).props, { more: 1, pad: 3 }, "one that is inherited from");
  eq([...new Set(asked)], ["get"], "which is asked for nothing else either");
});

it("a .set() of what is no object changes nothing", () => {
  const { lv, screen, patches } = makeLv();
  const roller = lv.roller(screen, { value: 2 }), before = JSON.stringify(roller.props);
  for (const props of [[], [undefined], [null], [5], ["text"], [true], [Symbol("s")], [() => {}]]) {
    roller.set(...props);
    eq([JSON.stringify(roller.props), patches.pop()], [before, { tag: "roller", keys: [] }], String(props[0]));
  }
  eq(Object.keys(lv.obj(screen, "text").props), [], "nor does it give a new one any");
});

it("the screen gives back the handle that was asked, to a handler too", () => {
  const { lv, screen, fire } = makeLv();
  const s = lv.screen(), heard = [];
  s.on("click", (...args) => heard.push([args[0] === s, ...args.slice(1)]));
  fire(screen, "click", 3, 4);
  eq(heard, [[true, 3, 4]]);
  eq([s.set({ pad: 1 }) === s, s.set({}) === lv.screen(), screen.props.pad], [true, false, 1]);
  const b = lv.button(s);
  b.on("click", w => heard.push(w === b));
  fire(b, "click");
  eq(heard[1], true, "as any other widget");
});

// ---------------------------------------------------------------- the panel

it("the panel is 320x172 unless a test picks another", () => {
  eq(makeLv().lv.size(), { w: 320, h: 172 });
  eq(makeLv({ size: { w: 480, h: 320 } }).lv.size(), { w: 480, h: 320 });
});

it("an app lays itself out for the size it is given", () => {
  const points = options => runVitals(options).one(w => w.tag === "chart").props.points;
  eq(points(), 40, "chart points on the default panel");
  eq(points({ size: { w: 480, h: 320 } }), 60, "chart points on a wider one");
});

it("lv.symbol holds one character for each name", () => {
  const { symbol } = makeLv().lv;
  eq(symbol.ok, "\uF00C");
  eq(symbol.play, "\uF04B");
  eq(symbol.sd_card, "\uF7C2");
  eq(Object.values(symbol).filter(s => typeof s !== "string" || s.length !== 1), [], "the others");
});

it("a label or checkbox given no text shows LVGL's placeholder", () => {
  const { lv, dump } = makeLv();
  lv.label(lv.screen());
  lv.checkbox(lv.screen(), {});
  lv.label(lv.screen(), { text: "" });
  lv.button(lv.screen());
  eq(dump(), 'label "Text"\ncheckbox "Check box"\nlabel ""\nbutton\n');
});

it("a button's text goes into the first label inside it, or a new one", () => {
  const { lv, stats } = makeLv();
  const bare = lv.button(lv.screen(), { text: "a" });
  eq(bare.kids.map(k => [k.tag, k.props.text]), [["label", "a"]], "a bare button grows a label");
  const own = lv.button(lv.screen());
  lv.arc(own);
  const label = lv.label(own, { text: "mine" });
  const created = stats.created;
  own.set({ text: "b" });
  eq([label.props.text, stats.created - created], ["b", 0], "and one that has a label uses it");
});

it("a list row's text goes into the label the list gave it", () => {
  const { lv, stats, dump } = makeLv();
  const row = lv.list(lv.screen()).add("a");
  const created = stats.created;
  row.set({ text: "b" });
  eq(row.kids.map(k => [k.tag, k.props.text]), [["label", "b"]], "the label");
  eq(stats.created - created, 0, "widgets made");
  eq(dump(), 'list\n  row "b"\n', "the tree");
});

it("bounds are the panel's until a test says otherwise, per widget", () => {
  const { lv, setBounds } = makeLv({ bounds: w => (w.tag === "arc" ? { w: 50 } : undefined) });
  const a = lv.obj(lv.screen()), b = lv.obj(lv.screen()), arc = lv.arc(lv.screen());
  setBounds(a, { x: 10, y: 20, w: 30, h: 40 });
  eq(a.bounds(), { x: 10, y: 20, w: 30, h: 40 }, "the widget that was set");
  eq(b.bounds(), { x: 0, y: 0, w: 320, h: 172 }, "its sibling");
  eq(arc.bounds(), { x: 0, y: 0, w: 50, h: 172 }, "one answered by the bounds option");
  setBounds(arc, { w: 60 });
  eq(arc.bounds().w, 60, "setBounds() over the option");
  setBounds(arc, null);
  eq(arc.bounds().w, 50, "and back to it");
});

it("x, y and align each keep the other two", () => {
  const { lv } = makeLv();
  const place = ({ props: { x, y, align } }) => [x, y, align];
  const a = lv.obj(lv.screen(), { x: 5, y: 20 });
  for (const [props, want] of [
    [{ x: 9 }, [9, 20, undefined]], [{ y: 0 }, [9, 0, undefined]], [{ align: "center" }, [9, 0, "center"]],
    [{ x: 7, y: null }, [7, 0, "center"]], [{ x: undefined, y: 3 }, [7, 3, "center"]], [{ align: "top-mid", x: 1 }, [1, 3, "top-mid"]],
    [{ align: "nowhere", y: 3 }, [1, 3, "top-mid"]], [{ align: "", x: 2 }, [2, 3, "top-mid"]], [{ align: false }, [2, 3, "top-mid"]],
  ])
    eq(place(a.set(props)), want, JSON.stringify(props));
  eq(place(lv.obj(lv.screen(), { y: 4 })), [undefined, 4, undefined], "a new one");
  eq(place(lv.obj(lv.screen(), { y: 4, align: "nowhere" })), [undefined, 4, undefined], "one made with a name there is not");
});

it("a component that measures after mounting corrects itself", async () => {
  const arcWidth = async options => {
    const app = runVitals(options);
    await app.advance(0);
    return app.one(w => w.tag === "arc").props.w;
  };
  eq(await arcWidth(), 80, "the estimate, when the column has room for it");
  eq(await arcWidth({ bounds: w => (w.props.w === "40%" ? { w: 50 } : null) }), 50, "a narrow column");
});

// ---------------------------------------------------------------- time

it("advance() fires each timer on its own period", async () => {
  const { lv, advance, uptime } = makeLv();
  const at = { fast: [], slow: [] };
  const start = uptime();
  lv.timer(50, () => at.fast.push(uptime() - start));
  lv.timer(120, () => at.slow.push(uptime() - start));
  await advance(49);
  eq(at, { fast: [], slow: [] }, "before either is due");
  await advance(1);
  eq(at, { fast: [50], slow: [] }, "due exactly at the end");
  await advance(200);
  eq(at, { fast: [50, 100, 150, 200, 250], slow: [120, 240] });
  eq(uptime() - start, 250, "the clock");
});

it("a timer period has a 10 ms floor", async () => {
  const { lv, advance, timers } = makeLv();
  let zero = 0, none = 0;
  lv.timer(0, () => { zero++; });
  lv.timer(undefined, () => { none++; });
  // Before advance(), which never returns if a period is 0 or NaN.
  eq([...timers].map(t => t.ms), [10, 10]);
  await advance(30);
  eq([zero, none], [3, 3]);
});

it("a timer period is held to 2^31 - 1 ms, not wrapped", async () => {
  const { lv, advance, timers } = makeLv();
  const fired = [];
  for (const ms of [30 * 86400000, 2 ** 32 + 20, Infinity]) lv.timer(ms, () => fired.push(ms));
  lv.timer(20.9, () => {});
  lv.timer(-(2 ** 32) + 50, () => {});
  eq([...timers].map(t => t.ms), [2 ** 31 - 1, 2 ** 31 - 1, 2 ** 31 - 1, 20, 10]);
  await advance(100);
  eq(fired, []);
});

it("timers due together fire newest first, from either call", async () => {
  const { lv, advance, tick } = makeLv();
  let order = "";
  for (const name of ["a", "b", "c"]) lv.timer(100, () => { order += name; });
  await advance(100);
  tick();
  eq(order, "cbacba");
});

it("a timer created by a callback runs its own period from there", async () => {
  const { lv, advance, uptime } = makeLv();
  const start = uptime(), at = [];
  const outer = lv.timer(100, () => {
    outer.stop();
    lv.timer(30, () => at.push(uptime() - start));
  });
  await advance(170);
  eq(at, [130, 160]);
});

it("a timer stopped by another's callback does not fire, even if it was due", async () => {
  const { lv, advance, timers } = makeLv();
  const fired = [];
  const older = lv.timer(100, () => fired.push("older"));
  lv.timer(100, () => fired.push("middle"));
  lv.timer(100, () => { fired.push("newest"); older.stop(); });
  await advance(100);
  eq(fired, ["newest", "middle"], "the one between still had its turn, once");
  eq(timers.size, 2);
});

it("a timer that a callback creates waits for the next pass, due or not", async () => {
  const { lv, advance, wait } = makeLv();
  const fired = [];
  lv.timer(100, () => fired.push("older"));
  lv.timer(100, () => {
    fired.push("newer");
    lv.timer(20, () => fired.push("created"));
    wait(20);   // slow enough that the timer it made is due before "older" is reached
  });
  await advance(100);
  eq(fired, ["newer", "older"]);
  await advance(0);
  eq(fired, ["newer", "older", "created"]);
});

it("a pass begins no other callback after 100 ms, and those that waited come first", async () => {
  const { lv, advance, wait, timers } = makeLv();
  let fired = "";
  // The app's jobs run between two passes.
  const between = () => { if (!fired.endsWith("|")) fired += "|"; };
  for (const name of ["a", "b", "c", "d", "e"])
    lv.timer(10, () => { fired += name; Promise.resolve().then(between); wait(60); });
  await advance(10);
  eq(fired, "ed|", "the first");
  await advance(0);
  eq(fired, "ed|cb|a|", "the round");
  [...timers][1].stop();
  await advance(0);
  await advance(0);
  eq(fired.slice(0, 14), "ed|cb|a|ed|ca|", "the next one, without the one that was stopped");
});

it("a timer made while others wait for their turn comes after them", async () => {
  const { lv, advance, wait } = makeLv();
  let fired = "";
  for (const name of ["a", "b", "c", "d"]) {
    lv.timer(10, () => {
      fired += name;
      if (name === "d") lv.timer(10, () => { fired += "n"; }, { once: true });
      wait(60);
    }, { once: true });
  }
  await advance(10);
  await advance(0);
  await advance(0);
  eq(fired, "dcban");
});

it("a timer made between two passes has its turn in the next, as the newest", async () => {
  const { lv, advance } = makeLv();
  let fired = "";
  lv.timer(10, () => { fired += "a"; });
  await advance(10);
  lv.timer(10, () => { fired += "b"; });
  await advance(10);
  eq(fired, "aba");
});

it("many timers that are always due are called as often as one another", async () => {
  const { lv, advance, wait } = makeLv();
  const ran = Array(12).fill(0);
  for (let i = 0; i < 12; i++) lv.timer(10, () => { ran[i]++; wait(30); });
  await advance(12 * 30 * 10);
  eq([Math.min(...ran) >= 9, Math.max(...ran) - Math.min(...ran) <= 1], [true, true], String(ran));
});

it("a chain that makes its next timer first leaves the others their turn", async () => {
  const { lv, advance, wait } = makeLv();
  let other = 0, links = 0;
  lv.timer(10, () => { other++; });
  const step = () => { links++; lv.timer(10, step, { once: true }); wait(30); };
  step();
  await advance(1000);
  eq([other >= 30, links >= 30], [true, true], `${other} and ${links}`);
});

it("a stalled timer fires once and does not catch up", async () => {
  const { lv, advance, wait, uptime } = makeLv();
  const start = uptime(), at = [];
  lv.timer(100, () => at.push(uptime() - start));
  wait(350);
  eq(at, [], "nothing runs during the stall");
  await advance(150);
  eq(at, [350, 450], "once for the stall, then a period later");
  eq(uptime() - start, 500);
});

// Runs src(env, at), which pushes to `at`, lets `ms` pass, and compares. now() is the
// time since the start. The cases are those of test_ownership.cpp.
async function timersComeOutAs(what, src, ms, want) {
  const env = makeLv();
  const start = env.uptime(), at = [];
  src({ ...env, now: () => env.uptime() - start }, at);
  await env.advance(ms);
  eq(at, want, what);
  return env;
}
const once = { once: true };

it("a one-shot timer fires once", async () => {
  const { timers } = await timersComeOutAs("plain", ({ lv, now }, at) => {
    lv.timer(50, () => at.push(now()), once);
  }, 500, [50]);
  eq(timers.size, 0);
  await timersComeOutAs("what counts as once", ({ lv }, at) => {
    lv.timer(50, () => at.push("a"), { once: [1] });
    lv.timer(50, () => at.push("b"), { once: 0 });
    lv.timer(50, () => at.push("c"), {});
    lv.timer(50, () => at.push("d"), undefined);
  }, 100, ["d", "c", "b", "a", "d", "c", "b"]);
  await timersComeOutAs("floor and ceiling", ({ lv, now }, at) => {
    for (const ms of [0, -5, NaN, 2 ** 31, Infinity]) lv.timer(ms, () => at.push(`${ms}:${now()}`), once);
  }, 100, ["NaN:10", "-5:10", "0:10"]);
  await timersComeOutAs("stopped in time", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()), once);
    t.stop();
    t.stop();
  }, 200, []);
  await timersComeOutAs("stopped after it fired", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()), once);
    lv.timer(100, () => { t.stop(); at.push("stopped"); }, once);
  }, 200, [50, "stopped"]);
  await timersComeOutAs("stops itself", ({ lv, now }, at) => {
    const t = lv.timer(50, () => { t.stop(); t.stop(); at.push(now()); }, once);
  }, 300, [50]);
  await timersComeOutAs("starts another", ({ lv, now }, at) => {
    lv.timer(50, () => { at.push(now()); lv.timer(30, () => at.push(now()), once); }, once);
  }, 300, [50, 80]);
});

it("a one-shot timer whose callback throws is over", async () => {
  const { lv, advance, timers } = makeLv();
  let ran = 0;
  lv.timer(10, () => { ran++; throw new TypeError("boom"); }, once);
  await rejects(advance(10), TypeError, "boom");
  await advance(100);
  eq([ran, timers.size], [1, 0]);
});

it("timer() refuses what the board refuses", () => {
  const { lv, timers } = makeLv();
  throws(() => lv.timer(50, "nope"), TypeError, "needs a function");
  for (const options of [true, null, 1, "once"]) throws(() => lv.timer(50, () => {}, options), TypeError, "needs an object");
  eq(timers.size, 0);
});

it("a timer can be started again", async () => {
  await timersComeOutAs("put off", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()), once);
    let n = 0;
    const user = lv.timer(20, () => { if (++n === 5) user.stop(); t.restart(); });
  }, 500, [150]);
  await timersComeOutAs("after it fired", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()), once);
    lv.timer(100, () => t.restart(), once);
  }, 500, [50, 150]);
  await timersComeOutAs("after it was stopped", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()), once);
    t.stop();
    lv.timer(100, () => t.restart(), once);
  }, 500, [150]);
  await timersComeOutAs("by itself", ({ lv, now }, at) => {
    const t = lv.timer(50, () => { at.push(now()); if (at.length < 3) t.restart(); }, once);
  }, 500, [50, 100, 150]);
  await timersComeOutAs("the last call in a callback counts", ({ lv }, at) => {
    const a = lv.timer(50, () => { at.push("a"); a.restart(); a.stop(); }, once);
    const b = lv.timer(50, () => { at.push("b"); b.stop(); if (at.length < 4) b.restart(); });
  }, 500, ["b", "a", "b", "b"]);
  await timersComeOutAs("a repeating one", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()));
    lv.timer(30, () => t.restart(), once);
  }, 200, [80, 130, 180]);
  await timersComeOutAs("a repeating one that was stopped", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()));
    t.stop();
    t.restart();
    t.restart();
  }, 120, [50, 100]);
  await timersComeOutAs("stopped from outside once it has fired", ({ lv, now }, at) => {
    const t = lv.timer(50, () => at.push(now()));
    const o = lv.timer(50, () => at.push("once"), once);
    lv.timer(120, () => { t.stop(); o.restart(); o.stop(); }, once);
  }, 500, ["once", 50, 100]);
  await timersComeOutAs("a slow one", ({ lv, now, wait }, at) => {
    const t = lv.timer(50, () => { at.push(now()); wait(20); if (at.length < 2) t.restart(); }, once);
  }, 300, [50, 120]);
});

it("a timer slower than its period that restarts itself leaves the others their turn", async () => {
  await timersComeOutAs("both", ({ lv, wait }, at) => {
    lv.timer(20, () => at.push("other"));
    const t = lv.timer(20, () => {
      at.push("slow");
      if (at.length > 5) return;
      t.stop();
      t.restart();
      wait(30);
    }, once);
  }, 20, ["slow", "other"]);
});

it("the debounce in the binding reference saves once, after the last change", async () => {
  const { lv, advance, change, screen } = makeLv();
  const code = docExample("#### Doing something once a person stops changing it");
  const written = [];
  let full = false;
  const fs = { write: (path, text) => !full && written.push([path, text]) > 0 };
  const sys = makeSys();
  new Function("lv", "fs", "sys", code)(lv, fs, sys);
  await advance(2000);
  eq(written, [], "nothing changed yet");
  const [slider] = find(screen, w => w.tag === "slider");
  for (const v of [10, 20, 30]) { change(slider, v); await advance(200); }
  eq(written, [], "still being dragged");
  await advance(400);
  eq(written, [["/settings.json", '{"level":30}']]);
  change(slider, 40);
  await advance(2000);
  eq(written.length, 2, "and again for a later change");
  change(slider, 50);
  full = true;
  await advance(2000);
  eq(written.length, 2, "the card refused it");
  full = false;
  sys.nextApp();
  eq(written[2], ["/settings.json", '{"level":50}'], "so it is still to be saved when the app is left");
});

it("the debounce in the binding reference saves at the exit what it has yet to save, and only that", async () => {
  for (const [how, wait, want] of [["at once", 0, 1], ["after the timer", 700, 0], ["with no change", null, 0]]) {
    const { lv, advance, change, screen } = makeLv();
    const code = docExample("#### Doing something once a person stops changing it");
    const written = [];
    const sys = makeSys();
    new Function("lv", "fs", "sys", code)(lv, { write: (path, text) => written.push(text) > 0 }, sys);
    if (wait !== null) { change(find(screen, w => w.tag === "slider")[0], 30); await advance(wait); }
    const before = written.length;
    sys.nextApp();
    eq(written.slice(before), Array(want).fill('{"level":30}'), `left ${how}`);
  }
});

// The `nth` block of JavaScript under a heading of the binding reference.
function docExample(heading, nth = 0) { return docBlocks("docs/binding-api.md", heading, "js")[nth]; }

it("a heading that is not in the document, or has no such block, is named", () => {
  throws(() => docExample("### Tapping"), Error, 'has no heading "### Tapping"');
  throws(() => docBlocks("docs/binding-api.md", "### Tapping or holding", "sh"), Error, 'no sh block under "### Tapping or holding"');
  eq(docBlocks("docs/binding-api.md", "### What a write promises", "js").length, 1, "those of the next section are not in it");
});

it("the clock in the binding reference shows five characters every second and has fixedDigits", async () => {
  const { lv, screen, timers, advance } = makeLv();
  new Function("lv", docExample("### A number that changes"))(lv);
  const [clock] = screen.kids, shown = [clock.props.text];
  for (let i = 0; i < 25 * 60 + 5; i++) { await advance(1000); shown.push(clock.props.text); }
  eq([shown[0], shown[1], shown[60], shown[1500], shown.at(-1)], ["25:00", "24:59", "24:00", "00:00", "00:00"]);
  eq(shown.every(text => /^\d\d:\d\d$/.test(text)), true, "five characters each time");
  eq([clock.props.fixedDigits, timers.size], [true, 0], "and it ends");
});

it("the rows in the binding reference have three columns each and no caption", () => {
  const { lv, screen } = makeLv();
  new Function("lv", docExample("### A row with columns"))(lv);
  const [list] = screen.kids;
  eq(list.kids.map(row => row.kids.map(k => k.props.text)),
     [["09:05", "Focus", "25:00"], ["09:30", "Break", "5:00"], ["11:11", "A long name for some work", "1:15"]]);
  for (const row of list.kids) eq(row.kids.map(k => [k.props.w, k.props.textAlign]), [["25%", undefined], ["45%", undefined], ["30%", "right"]]);
});

it("the tap-or-hold example in the binding reference does one or the other", () => {
  const { lv, fire, screen } = makeLv();
  const said = [];
  new Function("lv", "console", docExample("### Tapping or holding"))(lv, { log: text => said.push(text) });
  const [row] = screen.kids;
  const touch = (...events) => { said.length = 0; for (const e of events) fire(row, e); return said.join(); };
  eq(touch("press", "release", "click"), "tapped");
  eq(touch("press", "longpress", "release", "click"), "held");
  eq(touch("press", "longpress", "release"), "held", "one that goes on to scroll");
  eq(touch("press", "release", "click"), "tapped", "and the next tap counts");
});

it("the long hold in the binding reference wants the finger down and in place all the way", async () => {
  const { lv, fire, screen, advance } = makeLv();
  new Function("lv", docExample("### Tapping or holding", 1))(lv);
  const [button] = screen.kids;
  const erased = () => button.props.text === "Erased";
  await advance(5000);
  eq(erased(), false, "nothing is held yet");
  fire(button, "press", 50, 50);
  await advance(1400);
  fire(button, "release", 50, 50);
  await advance(5000);
  eq(erased(), false, "let go too early");
  fire(button, "press", 50, 50);
  await advance(1000);
  fire(button, "pressing", 50, 90);
  await advance(5000);
  eq(erased(), false, "slid away");
  fire(button, "release", 50, 90);
  fire(button, "press", 150, 90);
  fire(button, "pressing", 160, 95);
  await advance(1499);
  eq(erased(), false, "not yet");
  await advance(1);
  eq(erased(), true, "held");
});

it("promises run between one timer pass and the next", async () => {
  const { lv, advance } = makeLv();
  const log = [];
  lv.timer(10, () => { log.push("timer"); Promise.resolve().then(() => log.push("job")); });
  await advance(20);
  eq(log, ["timer", "job", "timer", "job"]);
});

it("advance() refuses to overlap itself or to take a nonsense duration", async () => {
  const { lv, advance, wait, uptime } = makeLv();
  const start = uptime();
  const first = advance(50);
  await rejects(advance(50), Error, "already running");
  await first;
  await rejects(advance(), RangeError, "undefined");
  await rejects(advance(-1), RangeError, "-1");
  throws(() => wait(NaN), RangeError, "NaN");
  eq(uptime() - start, 50);

  const t = lv.timer(10, () => { throw new TypeError("boom"); });
  await rejects(advance(10), TypeError, "boom");
  t.stop();
  await advance(10);   // a failed advance does not count as still running
});

it("tick() fires everything once, due or not, and leaves the clock alone", async () => {
  const { lv, tick, advance, uptime } = makeLv();
  const start = uptime();
  let slow = 0;
  lv.timer(60000, () => { slow++; });
  await advance(30000);
  tick();
  eq([slow, uptime() - start], [1, 30000]);
  await advance(59999);
  eq(slow, 1, "the period starts again from the tick");
  await advance(1);
  eq(slow, 2);
});

it("tick() passes over a timer that has fired or that another stops", () => {
  const { lv, tick } = makeLv();
  const at = [];
  const older = lv.timer(50, () => at.push("older"));
  lv.timer(50, () => { at.push("newer"); older.stop(); }, once);
  tick();
  tick();
  eq(at, ["newer"]);
});

it("sys.uptime() can follow the clock, and is frozen without it", async () => {
  const { advance, uptime } = makeLv();
  const live = makeSys({ uptime }), frozen = makeSys();
  eq(live.uptime(), frozen.uptime(), "both start in the same place");
  await advance(1500);
  eq(live.uptime() - frozen.uptime(), 1500);
});

it("sys.backlight() reads the level in force", () => {
  const sys = makeSys();
  eq(sys.backlight(), START_BACKLIGHT, "before any was set");
  for (const [set, reads] of [[30, 30], [0, 0], [62.7, 62], [-5, 0], [999, 100], [Infinity, 100]]) {
    eq(sys.backlight(set), undefined, `backlight(${set}) returns nothing`);
    eq(sys.backlight(), reads, `after backlight(${set})`);
  }
  for (const bad of [undefined, null, true, "80", NaN, {}]) {
    throws(() => sys.backlight(bad), TypeError, "needs a number");
  }
  eq(sys.backlight(), 100, "a refused level changes nothing");
});

it("sys has what the board's has, and its readings the same fields", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_sys.cpp", "utf8");
  const named = (text, call) => [...text.matchAll(new RegExp(`${call}"(\\w+)"`, "g"))].map(m => m[1]).sort();
  const sys = makeSys();
  const { nextApp, clockSet, ...board } = sys;   // what only a test calls
  eq(Object.keys(board).sort(), named(c, "JS_SetPropertyStr\\(ctx, sys, "));
  for (const name of ["heap", "gc", "info"]) {
    const [, body] = c.match(new RegExp(`static JSValue js_sys_${name}\\([^]*?\\{\\n([^]*?)\\n\\}`));
    eq(Object.keys(sys[name]()).sort(), named(body, "o\\.set\\("), `sys.${name}()`);
  }
});

it("sys.info() has the versions as the board says them", () => {
  const read = path => readFileSync(path, "utf8");
  const c = read("firmware/lvgl-js-bindings/src/bindings_sys.cpp");
  const [, format, args] = c.match(/snprintf\(lvgl_ver, sizeof\(lvgl_ver\), "([^"]+)", ([^)]+)\);/);
  // The host build and the board's have the same LVGL, and only the former names it in a file.
  const [, MAJOR, MINOR, PATCH] = read("firmware/host-test/CMakeLists.txt").match(/GIT_TAG v(\d+)\.(\d+)\.(\d+)/);
  const lvgl = args.split(", ").reduce((s, name) => s.replace("%d", { MAJOR, MINOR, PATCH }[name.replace("LVGL_VERSION_", "")]), format);
  const engine = read("firmware/quickjs-ng/src/quickjs.h");
  const part = name => engine.match(new RegExp(`#define QJS_VERSION_${name} "?([^"\\s]*)`))[1];
  const quickjs = [part("MAJOR"), part("MINOR"), part("PATCH")].join(".") + part("SUFFIX");
  const info = makeSys().info();
  eq([info.lvgl, info.quickjs], [lvgl, quickjs]);
});

it("the leak check in the binding reference counts what the rounds after the first one leave", async () => {
  for (const [left, want] of [[0, "0 bytes, 0 objects, 0 blocks"], [2, "320 bytes, 40 objects, 60 blocks"]]) {
    const { lv, advance, timers } = makeLv();
    const said = [];
    let rounds = 0;
    const kept = () => 7 + left * rounds;   // the first round leaves some for good
    const sys = makeSys({ gc: () => ({ bytes: 8 * kept(), objects: kept(), blocks: 1.5 * kept() }) });
    new Function("lv", "sys", "console", "showDetails", "showHome", docExample("### Looking for a leak"))(
      lv, sys, { log: text => said.push(text) }, () => {}, () => { rounds++; });
    await advance(5000);
    eq([said, rounds, timers.size], [[`after 20 rounds: ${want}`], 21, 0]);
  }
});

it("the next app starts at the board's level", () => {
  const sys = makeSys();
  sys.backlight(5);
  sys.nextApp();
  eq(sys.backlight(), START_BACKLIGHT);
  const board = "firmware/boards/waveshare-s3-touch-147/waveshare-s3-touch-147.ino";
  const [, level] = readFileSync(board, "utf8").match(/cfg\.backlight = (\d+);/) ?? [];
  eq(START_BACKLIGHT, Number(level), "the level in the board sketch");
});

it("exit handlers run at the switch, the newest first and once each", () => {
  const sys = makeSys();
  const log = [];
  const said = name => (...args) => { log.push(name + args.length); };
  const twice = said("twice");
  const offs = [said("a"), twice, said("b"), twice].map(fn => sys.onExit(fn));
  sys.onExit(() => { log.push("adds"); sys.onExit(said("added")); });
  eq([offs[1](), offs[1]()], [undefined, undefined], "a handler is taken back once");
  sys.backlight(5);
  sys.onExit(() => { log.push(sys.backlight()); offs[2](); });
  eq(log, [], "nothing runs before");
  sys.nextApp();
  eq(log, [5, "adds", "added0", "twice0", "a0"]);
  offs[0]();
  sys.nextApp();
  eq(log.length, 5, "nor after");
  for (const bad of [undefined, null, "f", {}]) throws(() => sys.onExit(bad), TypeError, "onExit(fn) needs a function");
});

it("an exit handler that throws keeps neither the others nor the next app from their turn", () => {
  const sys = makeSys();
  const log = [];
  sys.onExit(() => log.push("a"));
  sys.onExit(() => { throw new RangeError("first"); });
  sys.onExit(() => { throw new TypeError("last in, so first"); });
  sys.backlight(5);
  throws(() => sys.nextApp(), TypeError, "last in");
  eq([log, sys.backlight()], [["a"], START_BACKLIGHT]);
});

it("an exit handler cannot launch, and the app after it can", () => {
  const launched = [];
  const sys = makeSys({ launch: path => { launched.push(path); } });
  sys.onExit(() => sys.launch("/late.js"));
  sys.launch("/a.js");
  sys.nextApp();
  sys.launch("/b.js");
  eq(launched, ["/a.js", "/b.js"]);
});

it("launch() is given the path as the board takes it, and a pin is there for the next app", () => {
  const launched = [];
  const sys = makeSys({ launch: path => { launched.push(path); return true; } });
  eq([sys.launch({ toString: () => "/a.js" }), sys.launch(5)], [undefined, undefined], "nothing is returned");
  eq(launched, ["/a.js", "5"]);
  let late;
  sys.onExit(() => { try { sys.launch("x".repeat(128)); } catch (e) { late = e.message; } });
  sys.pin("/a.js");
  sys.nextApp();
  eq([late, sys.pinned()], ["launch(name) takes a path of at most 127 bytes, and this one has 128", "/a.js"], "one that is too long is refused at the exit too");
});

it("the dashboard's backlight slider starts at the level in force", () => {
  const sys = makeSys();
  sys.backlight(35);
  const slider = runVitals({}, sys).one(w => w.tag === "slider");
  eq(slider.value(), 35);
});

it("the clock and its timers carry on past 2^32 ms", async () => {
  const { lv, advance, wait, uptime } = makeLv();
  const wrap = 2 ** 32, at = [];
  wait(wrap - 250 - uptime());
  const endAt = uptime() + 400;
  lv.timer(100, () => at.push(uptime() - wrap));
  await advance(500);
  eq(at, [-150, -50, 50, 150, 250]);
  eq([uptime(), endAt - uptime()], [wrap + 250, -100]);
});

it("an app's clock and its timers advance together", async () => {
  const app = runVitals();
  const uptime = () => app.one(w => w.tag === "label" && /^up /.test(w.props.text)).props.text;
  await app.advance(499);
  eq(uptime(), "up 0s  ", "before the first readout");
  await app.advance(1);
  eq(uptime(), "up 2m 5s  4.02V", "the first");
  await app.advance(10000);
  eq(uptime(), "up 2m 15s  4.02V", "ten seconds on");
  eq(app.one(w => w.tag === "chart").pushed, Array(21).fill(210), "one sample per readout");
});

// ---------------------------------------------------------------- widgets

it("a chart keeps what it was given, as the integers the C layer takes", () => {
  const { lv } = makeLv();
  const chart = lv.chart(lv.screen(), { points: 2 });
  chart.push(1).push(2.9).push(-3);
  eq(chart.pushed, [1, 2, -3]);
  throws(() => lv.label(lv.screen()).push(1), TypeError, "push() only works on lv.chart widgets");
});

it("a chart's points are held to what the board allows", () => {
  const { lv } = makeLv();
  const counts = [-1, 0, 1, 2.9, 1023, 1024, 1025, 2 ** 30, 2 ** 31 - 1];
  const held = [1, 1, 1, 2, 1023, 1024, 1024, 1024, 1024];
  eq(counts.map(points => lv.chart(lv.screen(), { points }).props.points), held);
  eq(counts.map(points => lv.chart(lv.screen(), { points: 8 }).set({ points }).props.points), held, "later");
});

it("a range is held to the width the board allows, from its first end", () => {
  const { lv } = makeLv();
  for (const tag of ["slider", "bar", "arc"]) {
    const top = (range, value) => lv[tag](lv.screen(), { range, value }).value();
    eq([top([0, 2 ** 24], 2 ** 24), top([5, 4000005], 9e6), top([-(2 ** 31), 2 ** 31 - 1], 0)],
       [4000000, 4000005, 4000000 - 2 ** 31], tag);
    const low = range => top(range, -(2 ** 31));
    eq([low([5e6, 0]), low([2 ** 31 - 1, 0])], [1e6, 2 ** 31 - 1 - 4e6], `${tag}: the other way round`);
  }
});

// A table of test_props.cpp, which the host build tries on the board's code: a row for each of
// its own, with the strings as they are and the rest as numbers. `source` is another text with one.
const HOST_TEST = readFileSync("firmware/host-test/tests/test_props.cpp", "utf8");
const WIFI_TEST = readFileSync("firmware/host-test/tests/test_wifi.cpp", "utf8");
function hostTable(name, source = HOST_TEST) {
  const where = source === HOST_TEST ? "test_props.cpp" : "the text given";
  const { length } = [...source.matchAll(new RegExp(`\\b${name}\\s*\\[[^\\]]*\\]\\s*=?\\s*\\{`, "g"))];
  if (length > 1) throw new Error(`${where} has ${length} tables called ${name}[]`);
  const body = source.match(new RegExp(`\\b${name}\\[\\] = \\{\\n([\\s\\S]*?)\\};\\n`))?.[1].replace(/\/\/.*/g, "");
  const rows = [...(body ?? "").matchAll(/\{((?:"[^"]*"|[^"{}])*)\}/g)]
    .map(([, row]) => row.match(/"[^"]*"|-?\d+/g).map(cell => JSON.parse(cell)));
  if (!rows.length || rows.length !== body.split('{"').length - 1) throw new Error(`could not read ${name}[] in ${where}`);
  return rows;
}

it("a table of the host test is read only if it is the one of its name", () => {
  const long = "const Row kOne[] = {\n    {\"a\", 1}, {\"b\", 2},  // two\n};\n";
  eq(hostTable("kOne", long), [["a", 1], ["b", 2]]);
  eq(hostTable("kOne", `${long}for (auto &r : kOne) use(kOne[0]);\nconst Row kOneMore[] = {{"c", 3}};\n`), [["a", 1], ["b", 2]], "other names");
  for (const again of ["const Row kOne[] = {{1, 2}, {3, 4}};", "const Row kOne[2] = {{1, 2}, {3, 4}};", "const Row kOne[]{{1, 2}};",
                       "const Row kOne[] =\n    {{1, 2}};", long])
    for (const source of [long + again, `${again}\n${long}`])
      throws(() => hostTable("kOne", source), Error, "the text given has 2 tables called kOne[]");
  throws(() => hostTable("kOne", "const Row kOne[] = {{1, 2}};\n"), Error, "could not read kOne[] in the text given");
  throws(() => hostTable("kNone"), Error, "could not read kNone[] in test_props.cpp");
});

const js = (text, lv) => new Function("lv", "s", `return ${text};`)(lv, lv?.screen());

it("a range and the value in it are converted as the board does", () => {
  const { lv } = makeLv();
  for (const tag of ["slider", "bar", "arc"])
    for (const [range, value, held] of hostTable("kWide"))
      eq(lv[tag](lv.screen(), { range: js(range), value: js(value) }).value(), held, `${tag}: ${range}, ${value}`);
});

it("a value past 32 bits is the nearest in them, on every kind that has a number for one", () => {
  const { lv } = makeLv();
  const rows = hostTable("kPast32");
  for (const [widget, given, reads] of rows) {
    eq(js(widget, lv).set({ value: js(given) }).value(), reads, `${widget}, set to ${given}`);
    eq(js(widget, lv).value(js(given)).value(), reads, `${widget}, .value(${given})`);
  }
  const tabs = lv.tabview(lv.screen(), { value: 3e9 });
  for (const name of "abc") tabs.addTab(name);
  eq(tabs.value(), 2, "a tabview made with one, before its tabs");
  eq(["slider", "bar", "arc", "roller", "dropdown", "tabview"].filter(tag => !rows.some(([w]) => w.includes(`lv.${tag}(`))),
     [], "kinds with no row");
});

it("so is a pushed one, a brightness and a number of points or rows", () => {
  const { lv, lamp } = makeLv();
  for (const [given, drawn] of hostTable("kPushed")) {
    const chart = lv.chart(lv.screen());
    js(`c => c.push(${given})`)(chart);
    eq(chart.pushed, [drawn === "_" ? 2 ** 31 - 1 : +drawn], `push(${given})`);
  }
  const chart = lv.chart(lv.screen());
  for (const n of [5n, 3000000000n, Symbol()]) throws(() => chart.push(n), TypeError, "Cannot convert");
  eq(chart.pushed, [], "what cannot be a number is not pushed");
  for (const [given, lit] of hostTable("kLamps"))
    eq(lamp(lv.led(lv.screen(), { brightness: js(given) })), lit, `brightness ${given}`);
  for (const [given, held] of hostTable("kCases"))
    eq(lv.chart(lv.screen(), { points: js(given) }).props.points, held, `points ${given}`);
  for (const [given, rows] of hostTable("kRows")) {
    eq(lv.roller(lv.screen(), { visibleRows: js(given) }).props.visibleRows, rows, `visibleRows ${given}`);
    eq(lv.roller(lv.screen(), { visibleRows: 4 }).set({ visibleRows: js(given) }).props.visibleRows, rows, `visibleRows ${given}, later`);
  }
  eq("visibleRows" in lv.roller(lv.screen(), { value: 1 }).props, false, "one that is not given");
});

it("a value that is not given is 0 or the nearest to it", () => {
  const { lv } = makeLv();
  for (const tag of ["slider", "bar", "arc"]) {
    eq(lv[tag](lv.screen()).value(), 0, tag);
    for (const [range, reads] of hostTable("kRanges")) {
      eq(lv[tag](lv.screen(), { range: js(range) }).value(), reads, `${tag}: ${range}`);
      eq(lv[tag](lv.screen()).set({ range: js(range) }).value(), reads, `${tag}: ${range} later`);
    }
  }
});

it("an arc's width is held to what the board draws, and goes back to the theme's", () => {
  const { lv } = makeLv();
  for (const [given, held] of hostTable("kRings")) {
    const arc = lv.arc(lv.screen(), { arcWidth: js(given) });
    eq(arc.props.arcWidth, held, given);
    eq(arc.set({ arcWidth: "theme" }).set({ value: 1 }).props.arcWidth, "theme", `${given}, then the theme's`);
    eq(arc.set({ arcWidth: js(given) }).set({ value: 2 }).props.arcWidth, held, `${given}, later`);
    eq(lv.spinner(lv.screen(), { arcWidth: js(given) }).props.arcWidth, held, `${given}, a spinner's`);
  }
  eq("arcWidth" in lv.arc(lv.screen(), { value: 1 }).props, false, "one that is not given");
});

it("a gap and an opacity are held to what the board draws, and go back to the theme's", () => {
  const { lv } = makeLv();
  // 0 to 255 on the board, and -1 for one that is ignored.
  const level = n => n === undefined ? -1 : Math.round(n * 255);
  for (const [table, key, as] of [["kGaps", "gap", n => n], ["kOpacities", "opacity", level]])
    for (const [given, held] of hostTable(table)) {
      const v = js(given), w = lv.box(lv.screen(), { [key]: v });
      eq(as(w.props[key]), held, `${key}: ${given}`);
      eq(w.set({ [key]: "theme" }).set({ pad: 1 }).props[key], "theme", `${key}: ${given}, then the theme's`);
      eq(as(w.set({ [key]: 0.4 }).set({ [key]: v }).props[key]), held < 0 ? 102 : held, `${key}: ${given}, later`);
    }
  eq(Object.keys(lv.box(lv.screen()).props).filter(k => ["gap", "opacity"].includes(k)), [], "one that is not given");
});

it("a border, a padding and a radius are held to what the board can draw", () => {
  const { lv } = makeLv();
  for (const [table, key] of [["kBorders", "border"], ["kPads", "pad"], ["kRadii", "radius"]])
    for (const [given, held] of hostTable(table)) {
      const v = js(given);
      eq(lv.box(lv.screen(), { [key]: v }).props[key], held, `${key}: ${given}`);
      eq(lv.box(lv.screen(), { [key]: 4 }).set({ [key]: v }).props[key], held, `${key}: ${given}, later`);
    }
  eq(Object.keys(lv.box(lv.screen()).props).filter(k => ["border", "pad", "radius"].includes(k)), [], "one that is not given");
});

it("a word that is none of a prop's is ignored", () => {
  const { lv } = makeLv();
  for (const [key, words] of Object.entries(WORDS)) {
    const w = lv.label(lv.screen(), { [key]: "nowhere" });
    eq(key in w.props, false, `${key}: a new one`);
    for (const word of words) for (const none of ["nowhere", "", false, {}, null]) eq(w.set({ [key]: word }).set({ [key]: none }).props[key], word, `${key}: ${none}`);
  }
});

it("the color of a part stays as it is for what is no color", () => {
  const { lv } = makeLv();
  for (const key of ["indicatorColor", "knobColor", "trackColor", "bg"]) {
    const w = lv.slider(lv.screen(), { [key]: false });
    eq(key in w.props, false, `${key}: a new one`);
    for (const color of ["#ff8800", 0, "theme"])
      for (const none of [false, true, {}, null, undefined]) eq(w.set({ [key]: color }).set({ [key]: none }).props[key], color, `${key}: ${none}`);
  }
});

it("an arc's angles are brought within a turn or two, by whole turns", () => {
  const { lv } = makeLv();
  const once = a => a > 360 ? a - 360 : a;   // which LVGL does as they are set
  for (const [angles, start, end] of hostTable("kTurns"))
    eq(lv.arc(lv.screen(), { angles: js(angles) }).props.angles.map(once), [start, end], angles);
});

it("on() takes the names that the board takes, on any widget, and needs a function", () => {
  const { lv, stats } = makeLv();
  const label = lv.label(lv.screen()), hear = () => {};
  const gone = lv.label(lv.screen());
  gone.delete();
  for (const name of Object.keys(RAISES)) eq(label.on(name, hear) === label, true, name);
  const had = stats.handlers;
  for (const name of ["tap", "Click", "", "toString", undefined, null, 1]) {
    throws(() => label.on(name, hear), TypeError, "unknown event (click/");
    throws(() => lv.screen().on(name, hear), TypeError, "unknown event (click/");
    throws(() => gone.on(name, hear), TypeError, "unknown event (click/");
  }
  throws(() => gone.on("click", hear), TypeError, "widget has been deleted");
  for (const fn of [undefined, null, "f", {}]) throws(() => label.on("click", fn), TypeError, "on(event, fn) needs a function");
  throws(() => label.on("tap"), TypeError, "on(event, fn) needs a function");
  eq(stats.handlers, had, "none of those was added");
});

it("fire() raises only what this kind of widget raises on the board", () => {
  const { lv, fire } = makeLv();
  const heard = [];
  const list = lv.list(lv.screen()), tabs = lv.tabview(lv.screen());
  const made = { row: list.add("row"), tab: tabs.addTab("tab"), list, tabview: tabs, screen: lv.screen() };
  for (const tag of ["obj", "button", "label", "slider", "switch", "arc", "chart", "textarea", "keyboard", "bar", "checkbox",
                     "roller", "dropdown", "spinner", "led", "box"]) made[tag] = lv[tag](lv.screen(), { clickable: true });
  for (const [tag, w] of Object.entries(made)) {
    for (const event of ["change", "ready", "cancel"]) {
      w.on(event, () => heard.push(event));
      if (RAISES[event].includes(tag)) fire(w, event);
      else throws(() => fire(w, event), Error, `a ${tag} never raises "${event}"`);
      eq(heard.splice(0), RAISES[event].includes(tag) ? [event] : [], `${tag}: ${event}`);
    }
    fire(w, "press");
    fire(w, "click");
  }
  throws(() => fire(list, "tap"), Error, "unknown event (click/");
});

it("the limits are the ones in the C", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8"), mock = readFileSync("tools/lv-mock.mjs", "utf8");
  for (const [inC, here] of [["kMaxChartPoints", "MAX_CHART_POINTS"], ["kMaxRangeSpan", "MAX_RANGE_SPAN"],
                              ["kMaxArcWidth", "MAX_ARC_WIDTH"], ["kMaxGap", "MAX_GAP"], ["kMaxEdge", "MAX_EDGE"]]) {
    const limit = c.match(new RegExp(`constexpr int32_t ${inC} = (\\d+);`))?.[1];
    if (!limit) throw new Error(`could not find ${inC} in bindings_lv.cpp`);
    eq(mock.match(new RegExp(`const ${here} = (\\d+);`))?.[1], limit, here);
  }
});

it("the share of a pass is the one in the C", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/jsvm_core.cpp", "utf8"), mock = readFileSync("tools/lv-mock.mjs", "utf8");
  eq(mock.match(/const TIMER_SHARE_MS = (\d+);/)[1], c.match(/uint32_t kTimerShareMs = (\d+);/)[1]);
});

it("the names an align can have are the ones in the C", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8");
  const table = c.match(/ kAligns\[\] = \{\n([\s\S]*?)\n\};/)[1];
  const names = [...table.matchAll(/\{"([^"]*)", LV_ALIGN_\w+\}/g)].map(([, name]) => name);
  eq(names.length, table.split("\n").length, "a name on each line of the table");
  eq([...ALIGNS].sort(), names.sort());
});

it("the words that textAlign and longMode can have are the ones in the C", () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8");
  for (const [key, table] of [["textAlign", "kTextAligns"], ["longMode", "kLongModes"]]) {
    const rows = c.match(new RegExp(` ${table}\\[\\] = \\{\\n([\\s\\S]*?)\\n\\};`))[1];
    const names = [...rows.matchAll(/\{"([^"]*)", \w+\}/g)].map(([, name]) => name);
    eq(names.length, rows.split("\n").length, `${key}: a name on each line of the table`);
    eq(WORDS[key].filter(word => word !== "theme").sort(), names.sort(), key);
  }
});

it("nothing done from code raises change, on any widget", () => {
  const { lv, change, goToTab } = makeLv();
  const heard = [];
  for (const tag of ["slider", "switch", "arc", "bar", "checkbox", "roller", "dropdown", "led", "textarea", "tabview"]) {
    const w = lv[tag](lv.screen(), { value: 0 });
    if (tag === "tabview") for (const name of "abc") w.addTab(name);
    w.on("change", () => heard.push(tag));
    w.value(1);
    w.set({ value: 2, pad: 3 });
    w.set({ text: "a", options: ["a"], range: [5, 9], maxLength: 1 });
    eq(heard, [], `${tag}: so far`);
    if (tag === "bar" || tag === "led") continue;
    tag === "tabview" ? goToTab(w, 0) : change(w, 0);
    eq(heard.splice(0), [tag], `${tag}: changed by a person`);
  }
});

it("a handler that writes the value back is not called again", () => {
  const { lv, change } = makeLv();
  for (const tag of ["slider", "textarea"]) {
    const w = lv[tag](lv.screen());
    const heard = [];
    w.on("change", () => { heard.push(w.value()); w.value(1).set({ value: 2 }); });
    change(w, 7);
    eq([heard.map(Number), Number(w.value())], [[7], 2], tag);
  }
});

it("value() returns what the board does, whatever was written", () => {
  const { lv } = makeLv();
  const values = (tag, props, ...written) => {
    const w = lv[tag](lv.screen(), props);
    return [w.value(), ...written.map(v => w.value(v).value()), ...written.map(v => w.set({ value: v }).value())];
  };
  for (const tag of ["switch", "checkbox"]) eq(values(tag, {}, 1, 0), [false, true, false, true, false], tag);
  eq(values("textarea", {}, 5), ["", "5", "5"], "textarea");
  for (const tag of ["slider", "bar", "arc"]) {
    eq(values(tag, {}, 4.7, 150, -3), [0, 4, 100, 0, 4, 100, 0], tag);
    eq(values(tag, { range: [10, 5] }, 7, 20, 1), [5, 7, 10, 5, 7, 10, 5], `${tag}, in a range`);
    const w = lv[tag](lv.screen(), { value: 80 });
    eq([w.set({ range: [0, 50] }).value(), w.set({ range: [0, 100] }).value()], [50, 50],
       `${tag}: a range cuts the value for good`);
    eq(w.set({ value: 150, range: [0, 200] }).value(), 150, `${tag}: a range goes before the value beside it`);
  }
  eq(lv.slider(lv.screen()).value(150).set({ range: [0, 200] }).value(), 100, "a value is cut when it is written");
  eq(["slider", "textarea", "switch", "roller"].map(t => lv[t](lv.screen(), { value: 1 }).value(undefined).value()),
     [0, "undefined", false, 0], "undefined, which is not the same as no argument");
  eq(values("obj", {}, 5)[1], undefined, "a widget without a value");
});

it("a picker keeps the option it has selected when it is given others", () => {
  const { lv, change } = makeLv();
  for (const tag of ["roller", "dropdown"]) {
    const after = (old, value, props) => lv[tag](lv.screen(), { options: old, value }).set(props).value();
    const old = ["a", "b", "c"];
    eq(after(old, 2, { options: ["a", "b", "c", "d"] }), 2, `${tag}: on the same row`);
    eq(after(old, 1, { options: ["x", "y", "b"] }), 2, `${tag}: on another`);
    eq(after(old, 1, { options: ["b", "b", "x"] }), 1, `${tag}: twice, one of them where it was`);
    eq(after(old, 2, { options: ["x", "c", "y", "c"] }), 1, `${tag}: twice, neither of them there`);
    eq(after(old, 1, { options: ["x", "y", "z"] }), 1, `${tag}: gone, so the row stays`);
    eq(after(old, 2, { options: ["x", "y"] }), 1, `${tag}: gone, and the row too`);
    eq(after(old, 2, { options: "x\ny\nz\nc" }), 3, `${tag}: options in one string`);
    eq(after(old, 2, { options: [] }), 0, `${tag}: an empty list`);
    eq(after([], 0, { options: ["a", ""] }), 0, `${tag}: after an empty list`);
    eq(after(["a", ""], 1, { options: ["x", "y", ""] }), 2, `${tag}: an empty option is one like any other`);
    eq(after(old, 2, { options: 5 }), 2, `${tag}: no list at all`);
    eq(after(old, 2, { options: ["c", "a"], value: 1 }), 1, `${tag}: a value decides`);
    eq(after(old, 2, { options: ["c", "a"], value: 9 }), 1, `${tag}: and is held to the list`);
    eq(after(old, 2, { value: -1 }), 0, `${tag}: at both ends`);
    eq(after(old, 0, { value: "1.9" }), 1, `${tag}: as the integer the C layer takes`);
    eq(after(old, 1, {}), 1, `${tag}: nothing given`);

    const w = lv[tag](lv.screen(), { options: ["none", "Option 1"], infinite: true });
    eq(w.value(), 0, `${tag}: LVGL's placeholder is not looked for`);
    eq(w.value(9).value(), 1, `${tag}: .value(n) is held to the list too`);
    change(w, 0);
    eq(w.set({ options: ["Option 1", "none"] }).value(), 1, `${tag}: what a person picked is kept`);
    eq(w.props.infinite, true, `${tag}: and so is the mode`);
    eq(lv[tag](lv.screen()).value(), 0, `${tag}: one given no props`);
  }
  eq([lv.roller(lv.screen(), { value: 9 }).value(), lv.dropdown(lv.screen(), { value: 9 }).value()], [4, 2],
     "LVGL starts them with this many options");
});

it("a dropdown's list opens and closes as a script says, and an event comes only of a person", () => {
  const { lv, fire, change } = makeLv();
  const heard = [];
  const make = (at, name, props) => {
    const w = lv.dropdown(at, { options: ["a", "b", "c"], ...props });
    for (const e of ["ready", "cancel", "change"]) w.on(e, () => heard.push(name + e));
    return w;
  };
  const d = make(lv.screen(), ""), other = make(lv.screen(), "other ");
  eq([d.isOpen(), d.open() === d, d.isOpen(), d.open().isOpen(), d.close() === d, d.isOpen(), d.close().isOpen()],
     [false, true, true, true, true, false, false]);
  d.open();
  eq([other.open().isOpen(), d.isOpen()], [true, false], "one at a time");
  eq([d.close().isOpen(), other.isOpen()], [false, true], "closing one that is closed leaves the other");
  eq(heard.splice(0), [], "none of which is heard");

  fire(d, "ready");
  eq([d.isOpen(), other.isOpen()], [true, false], "a person opens it");
  change(d, 2);
  eq([d.isOpen(), d.value()], [false, 2], "and picks");
  d.open();
  fire(other, "cancel");
  eq(d.isOpen(), true, "another's cancel is not its own");
  fire(d, "cancel");
  eq(d.isOpen(), false, "or goes elsewhere");
  eq(heard.splice(0), ["ready", "change", "other cancel", "cancel"]);

  for (const tag of ["label", "roller", "obj"])
    for (const method of ["open", "close", "isOpen"])
      throws(() => lv[tag](lv.screen())[method](), TypeError, `${method}() only works on lv.dropdown widgets`);
  d.open().delete();
  throws(() => d.isOpen(), TypeError, "deleted");
  const box = lv.obj(lv.screen());
  make(box, "").open();
  box.clean();
  eq(other.open().isOpen(), true, "after one that went with what it was in");
});

it("a dropdown that is out of sight or disabled has no open list", () => {
  const start = () => {
    const { lv } = makeLv();
    const box = lv.obj(lv.screen()), t = lv.tabview(box);
    const [first, p] = ["a", "b", "c"].map(name => t.addTab(name));
    const heard = [];
    const d = lv.dropdown(p, { options: ["a", "b"] });
    for (const e of ["ready", "cancel", "change"]) d.on(e, () => heard.push(e));
    t.value(1);
    return { lv, box, t, first, p, d, heard };
  };
  const ways = [
    ["hidden", s => s.d.set({ hidden: true }), s => s.d.set({ hidden: false })],
    ["in something hidden", s => s.box.set({ hidden: true }), s => s.box.set({ hidden: false })],
    ["disabled", s => s.d.set({ disabled: true }), s => s.d.set({ disabled: false })],
    ["on another tab", s => s.t.value(0), s => s.t.value(1)],
    ["on another tab, by a prop", s => s.t.set({ value: 2 }), s => s.t.set({ value: 1 })],
    ["on a tab that is moved", s => s.p.index(2), s => s.p.index(1)],
  ];
  for (const [name, away, back] of ways) {
    const s = start();
    eq(s.d.open().isOpen(), true, `${name}: open`);
    away(s);
    eq(s.d.isOpen(), false, `${name}: closed`);
    eq(s.d.open().isOpen(), false, `${name}: and stays so`);
    back(s);
    eq([s.d.isOpen(), s.d.open().isOpen()], [false, true], `${name}: until it is opened again`);
    eq(s.heard, [], `${name}: nothing is heard`);
  }
  const s = start();
  s.d.open();
  s.t.value(3);
  eq(s.d.isOpen(), false, "the last tab, for now");
  s.t.value(1);
  s.d.open();
  s.first.delete();
  eq([s.t.value(), s.d.isOpen()], [0, true], "its tab is still shown when one before it has gone");
  s.lv.label(s.p, { hidden: true });
  eq(s.d.isOpen(), true, "something else is hidden");
});

it("an led is as bright as it was set to be while it is on, and dark while it is off", () => {
  const { lv, lamp } = makeLv();
  const led = lv.led(lv.screen());
  const now = () => [led.value(), lamp(led)];
  eq(now(), [true, 255], "a new one");
  eq([led.set({ brightness: 120 }), now()][1], [true, 120]);
  eq([led.value(false), now()][1], [false, 0]);
  eq([led.value(true), now()][1], [true, 120], "the brightness is kept");
  eq([led.set({ value: false }).set({ brightness: 200 }), now()][1], [false, 0], "brightness does not turn it on");
  eq([led.set({ value: "yes" }), now()][1], [true, 200], "a truthy value does");
  eq([led.set({ brightness: 300 }), now()][1], [true, 255]);
  eq([led.set({ brightness: -5 }), now()][1], [true, 0], "on, and dark");
  for (const props of [{ value: false, brightness: 200 }, { brightness: 200, value: false }]) {
    const off = lv.led(lv.screen(), props);
    eq([off.value(), lamp(off)], [false, 0], "both at once");
    eq(lamp(off.value(true)), 200);
  }
  throws(() => lamp(lv.bar(lv.screen())), Error, "a bar is not a lamp");
  led.delete();
  throws(() => lamp(led), TypeError, "widget has been deleted");
});

it("a value changed by a person is set first, then raises change with the touch point", () => {
  const { lv, change } = makeLv();
  const slider = lv.slider(lv.screen(), { value: 5 });
  const seen = [];
  slider.on("change", (w, x, y) => seen.push([w.value(), x, y]));
  change(slider, 40, 7, 8);
  eq(seen, [[40, 7, 8]]);
});

it("only a widget that can be touched can be changed by a person", () => {
  const { lv, change } = makeLv();
  throws(() => change(lv.bar(lv.screen()), 1), Error, "nobody can change this bar");
  throws(() => change(lv.arc(lv.screen(), { knob: false }), 1), Error, "nobody can change this arc");
  const gone = lv.slider(lv.screen());
  gone.delete();
  throws(() => change(gone, 1), TypeError, "widget has been deleted");
});

it("a finger reaches what is clickable and shown, and nothing else", () => {
  const { lv, fire, change, goToTab } = makeLv();
  const box = lv.obj(lv.screen());
  const no = (fn, what) => throws(fn, Error, `cannot reach this ${what}`);
  for (const event of ["press", "pressing", "longpress", "click"]) {
    let heard = 0;
    const label = lv.label(box).on(event, () => heard++), button = lv.button(box).on(event, () => heard++);
    no(() => fire(label, event), "label");
    fire(label.set({ clickable: true }), event);
    fire(button, event);
    no(() => fire(button.set({ clickable: false }), event), "button");
    button.set({ clickable: true });
    for (const w of [button, box]) {
      w.set({ hidden: true });
      no(() => fire(button, event), "button");
      w.set({ hidden: false });
    }
    fire(button, event);
    eq(heard, 3, event);
  }
  no(() => fire(lv.spinner(box), "press"), "spinner");
  no(() => fire(lv.arc(box, { knob: false }), "press"), "arc");

  const slider = lv.slider(box, { clickable: false });
  throws(() => change(slider, 1), Error, "nobody can change this slider");
  eq(change(slider.set({ clickable: true }), 1), undefined);
  box.set({ hidden: true });
  throws(() => change(slider, 2), Error, "nobody can change this slider");
  eq(slider.value(), 1, "and it stays");

  // A keyboard types into a field that no finger can reach.
  const field = lv.textarea(box, { clickable: false });
  change(field, "typed");
  eq(field.value(), "typed");

  // What is disabled takes no finger and no key. On any other kind that does nothing.
  box.set({ hidden: false, disabled: true });
  fire(box, "press");
  for (const tag of ["button", "slider", "switch", "arc", "checkbox", "roller", "dropdown", "textarea"]) {
    const w = lv[tag](box, { options: ["a", "b"], disabled: true }), was = w.value();
    no(() => fire(w, "press"), tag);
    if (tag !== "button") throws(() => change(w, 1), Error, `nobody can change this ${tag}`);
    eq(w.value(), was, `${tag} keeps its value`);
    fire(w.set({ disabled: false }), "press");
    if (tag !== "button") eq(change(w, 1), undefined, tag);
  }
  no(() => fire(lv.list(box).add("row").set({ disabled: true }), "press"), "row");

  const tabs = lv.tabview(lv.screen(), { clickable: false });
  tabs.addTab("a");
  tabs.addTab("b");
  goToTab(tabs, 1);   // its tab buttons are widgets of LVGL's own, which stay clickable
  tabs.set({ hidden: true });
  no(() => goToTab(tabs, 0), "tabview");
});

it("each press has one release, ahead of the click, whatever became of the widget", () => {
  const { lv, fire } = makeLv();
  const heard = [];
  const hear = (w, name) => {
    for (const e of ["press", "release", "click"]) w.on(e, (at, x, y) => heard.push([name, e, x, y].join(" ")));
    return w;
  };
  const take = () => heard.splice(0);
  const a = hear(lv.button(lv.screen()), "a"), b = hear(lv.button(lv.screen()), "b");
  const none = w => throws(() => fire(w, "release"), Error, "there is no press on this");

  none(a);
  fire(a, "press", 1, 1);
  none(b);
  fire(a, "release", 2, 2);
  none(a);
  fire(a, "click", 2, 2);
  eq(take(), ["a press 1 1", "a release 2 2", "a click 2 2"], "said by the test");

  fire(a, "press", 1, 1);
  fire(a, "click", 2, 2);
  fire(a, "press", 3, 3);
  fire(b, "press", 4, 4);
  eq(take(), ["a press 1 1", "a release 2 2", "a click 2 2", "a press 3 3", "a release 4 4", "b press 4 4"], "or left out");

  b.set({ clickable: false }).set({ clickable: true, hidden: true }).index(0);
  lv.label(b, { text: "new" });
  eq(take(), [], "none inside a call that a script makes");
  fire(b, "release", 5, 5);
  eq(take(), ["b release 5 5"], "of a hidden widget");
  b.set({ hidden: false });

  fire(a, "press");
  a.delete();
  none(a);
  fire(b, "press", 6, 6);
  eq(take(), ["a press 0 0", "b press 6 6"], "none for a deleted one");

  b.on("release", () => b.set({ clickable: false }));
  fire(b, "click", 7, 7);
  eq(take(), ["b release 7 7"], "a handler of it can call off the click");
  const c = hear(lv.button(lv.screen()), "c").on("release", () => c.delete());
  fire(c, "press");
  fire(c, "click");
  eq(take(), ["c press 0 0", "c release 0 0"], "by deleting the widget too");

  hear(lv.screen(), "screen");
  fire(lv.screen(), "press");
  fire(lv.screen(), "release");
  eq(take(), ["screen press 0 0", "screen release 0 0"], "the screen, by any handle");
});

it("a person can change an arc while it has a knob and is clickable", () => {
  const { lv, change } = makeLv();
  const arc = lv.arc(lv.screen(), { value: 1 });
  let changes = 0;
  arc.on("change", () => changes++);
  const steps = [
    [{}, true],
    [{ knob: false }, false],
    [{ clickable: true }, false],
    [{ knob: null }, false],
    [{ knob: true }, true],
    [{ clickable: false }, false],
    [{ knob: false }, false],
    [{ knob: true }, false],
    [{ clickable: true }, true],
    [{ knob: 0 }, false],
    [{ knob: 1 }, true],
  ];
  steps.forEach(([props, can], i) => {
    const what = `after ${JSON.stringify(props)}, step ${i}`;
    arc.set(props).value(0);
    changes = 0;
    if (can) change(arc, 9);
    else throws(() => change(arc, 9), Error, "nobody can change this arc");
    eq([changes, arc.value()], can ? [1, 9] : [0, 0], what);
  });
});

// ---------------------------------------------------------------- storage

it("remove() is true for a file that was there and false for anything else", () => {
  const fs = makeFs({ "/d/a": "1" });
  eq([fs.remove("/d/a"), fs.exists("/d/a")], [true, false], "an existing file");
  eq(fs.remove("/d/a"), false, "a missing file");
  eq(fs.remove("/none/a"), false, "a missing directory");
});

it("writing into a missing directory returns false until mkdir() makes it", () => {
  const fs = makeFs();
  eq([fs.write("/d/a", "1"), fs.append("/d/a", "1")], [false, false], "no directory");
  eq([fs.files, fs.isDir("/d")], [{}, false], "nothing was created");
  fs.mkdir("/d");
  eq([fs.write("/d/a", "1"), fs.append("/d/b", "2"), fs.append("/d/b", "3")], [true, true, true], "once it exists");
  eq(fs.files, { "/d/a": "1", "/d/b": "23" }, "append() created its file");
  eq([fs.write("/top", "4"), fs.write("flash:/top", "5")], [true, true], "either root is always there");
});

it("directories are made one level at a time and removed when they are empty, as on the board", () => {
  const fs = makeFs({ "/f": "1" });
  eq([fs.mkdir("/d/e"), fs.dirs], [false, {}], "the one above is missing");
  eq([fs.mkdir("/d"), fs.mkdir("/d/e"), fs.mkdir("/d")], [true, true, true], "one after the other, and again");
  eq([fs.list("/d"), fs.exists("/d"), fs.isDir("/")], [["e"], true, true]);
  eq([fs.mkdir("/f"), fs.write("/d", "x"), fs.append("/d", "x")], [false, false, false], "a file is no directory, nor the other way round");
  eq([fs.remove("/d"), fs.remove("/d/e"), fs.list("/d"), fs.remove("/d"), fs.exists("/d")], [false, true, [], true, false]);
});

it("write(), append(), rename() and mkdir() refuse the names of an upload, as on the board", () => {
  const fs = makeFs({ "/a": "1" });
  for (const p of ["/x.upload-new", "/x.upload-over", "/x.UPLOAD-new", "/x.upload-over/", "/x.upload-new. ", "flash:/x.upload-new"])
    for (const call of [() => fs.write(p, "2"), () => fs.append(p, "2"), () => fs.rename("/a", p), () => fs.mkdir(p)]) throws(call, TypeError, "the firmware's");
  eq(fs.files, { "/a": "1" }, "nothing was written or moved");
  eq(fs.write("/x.upload-new.js", ""), true, "one that only looks like it");
});

it("a letter has the one in a short name that the board's table gives it", () => {
  const table = [...readFileSync("firmware/lvgl-js-bindings/src/fat_path.cpp", "utf8").match(/kUpper\[128\] = \{([^}]*)\}/)[1].matchAll(/0x(..)/g)].map(m => parseInt(m[1], 16));
  eq([table.length, [...CODE_PAGE].length], [128, 128], "both are the upper half of the page");
  for (const [i, c] of [...CODE_PAGE].entries()) {
    const want = table[i] < 0x80 ? String.fromCharCode(table[i]) : CODE_PAGE[table[i] - 0x80];
    eq(shortName(c), want, `${i + 128}, ${c}`);
  }
});

it("the checks of fs and of its names that run on the board pass here as well", () => {
  const selftest = readFileSync("app/selftest.js", "utf8");
  const threw = fn => { try { fn(); return false; } catch { return true; } };
  for (const name of ["fs calls give back what the docs say", "a path that the filesystem would cut is refused, and the file it would be cut to is left alone",
                      "a name has 255 units and a path 1024 bytes, and case does not count", "a path with a slash at the end is that of a folder"]) {
    const fs = makeFs();
    const body = selftest.split(`check("${name}", () => {\n`)[1].split("\n});")[0];
    eq([new Function("fs", "threw", `{ ${body} }`)(fs, threw), fs.files, fs.dirs], [true, {}, {}], name);
  }
});

it("size() counts bytes, and rename() stays on one filesystem and keeps the listings right", () => {
  const fs = makeFs({ "/d/a": "\u00e9", "flash:/c": "3" }, { "/e": [] });
  eq([fs.size("/d/a"), fs.size("/none")], [2, null]);
  eq([fs.rename("/d/a", "flash:/a"), fs.rename("flash:/c", "/c")], [false, false], "across the two");
  eq([fs.rename("/d/a", "/e/b"), fs.list("/d"), fs.list("/e"), fs.read("/e/b")], [true, [], ["b"], "\u00e9"]);
  eq([fs.rename("flash:/c", "flash:/d"), fs.read("flash:/d")], [true, "3"], "within the flash");
});

it("a name is FAT's: in either case, and kept as it was first written", () => {
  const fs = makeFs({ "/Logs/A.txt": "1" }, { "/apps": ["x.js"] });
  eq([fs.read("/logs/a.TXT"), fs.write("/LOGS//a.txt.", "2"), fs.append("/LOGS\\b", "3")], ["1", true, true]);
  eq([fs.files, fs.list("/logs/")], [{ "/Logs/A.txt": "2", "/Logs/b": "3" }, ["A.txt", "b"]]);
  eq([fs.rename("/logs/A.txt", "/logs/a.txt"), fs.list("/Logs").sort(), fs.read("/Logs/A.txt")], [true, ["a.txt", "b"], "2"], "a new case");
  eq([fs.write("/\u00e9", "4"), fs.exists("/\u00c9"), fs.write("/\ud800", ""), fs.write("/\ud83d\ude00", "")], [true, true, false, true], "beyond ASCII");
  const undo = fs.fail("read", { path: "/LOGS/B" });
  eq([fs.read("/logs/b"), fs.read("/logs/a.txt")], [null, "2"], "a failure is that of a file, however it is written");
  undo();
  eq(fs.list("/apps/"), ["x.js"], "a listing that the test gave");
});

it("a call that is to fail is refused first for what the board refuses, and converts its text", () => {
  const fs = makeFs({ "/a": "1" });
  const ran = [], text = { toString() { ran.push("text"); return "new"; } };
  for (const name of ["read", "write", "rename"]) fs.fail(name);
  throws(() => fs.read("a"), TypeError, "path must be absolute");
  throws(() => fs.write("/x.upload-new", text), TypeError, "the firmware's");
  throws(() => fs.rename("/a"), TypeError, "needs two paths");
  eq([fs.write("/a", text), ran, fs.files], [false, ["text"], { "/a": "1" }]);
  throws(() => fs.write("/a", Symbol("s")), TypeError, "Symbol");
  throws(() => fs.fail("toString"), Error, 'no fs call named "toString"');
});

it("either root lists what is in it", () => {
  const fs = makeFs({ "/a": "1", "/d/b": "2", "flash:/c": "3" });
  eq([fs.list("/").sort(), fs.list("flash:/")], [["a", "d"], ["c"]]);
});

it("the two copies in the binding reference always leave one to load", () => {
  const files = {};
  const make = write => new Function("fs", docExample("### What a write promises") + "\nreturn { save, load };")({ ...makeFs(files), write });
  const whole = (path, text) => { files[path] = text; return true; };
  eq(make(whole).load(), null, "nothing saved yet");
  make(whole).save({ n: 1 });
  // The power goes in the middle of the first write, and then of the second.
  for (const [cut, want] of [[1, 1], [2, 3]]) {
    let writes = 0;
    const { save } = make((path, text) => {
      if (++writes < cut) return whole(path, text);
      files[path] = text.slice(0, 4);
      throw new Error("power cut");
    });
    throws(() => save({ n: cut + 1 }), Error, "power cut");
    eq(make(whole).load(), { n: want }, `cut short in write ${cut}`);
    make(whole).save({ n: 1 });
  }
  eq(make(() => false).save({ n: 1 }), false, "a write that is refused");
});

it("the log in the binding reference stays small and keeps the latest lines", () => {
  const code = docExample("### A log that stays small") + "\nreturn { log, history };";
  const fs = makeFs();
  const { log, history } = new Function("fs", code)(fs);
  const MAX = 16 * 1024;
  eq(history(), [], "nothing logged yet");
  const line = i => String(i).padStart(98, "0") + "\u00e9";   // 101 bytes with its line break
  for (let i = 0; i < 1000; i++) {
    eq(log(line(i)), true);
    const sizes = Object.keys(fs.files).map(path => fs.size(path));
    eq(sizes.every(n => n < MAX + 101), true, `${sizes} after ${i}`);
    const got = history();
    eq(got.length >= Math.min(i + 1, MAX / 101), true, `only ${got.length} lines after ${i}`);
    eq(got, Array.from(got, (_, k) => line(i - got.length + 1 + k)), "the latest, in order");
  }
  eq([log("x".repeat(20000)), log("next"), history().map(l => l.length).slice(-2)], [true, true, [20000, 4]], "a line over the limit");
  const undo = fs.fail("append");
  eq(log("refused"), false);
  undo();
  log("y".repeat(20000));
  fs.fail("remove");
  eq([log("refused"), history().map(l => l.length).slice(-2)], [false, [4, 20000]], "the full file cannot take the place of the old one");
});

it("sys.time() is null until the clock is set, and then goes on with the uptime", async () => {
  const { advance, uptime } = makeLv();
  const sys = makeSys({ uptime });
  eq(sys.time(), null, "at first");
  await advance(5000);
  eq(sys.time(), null, "and not by itself");
  sys.clockSet(1798761600000);
  eq(sys.time(), 1798761600000);
  await advance(60000);
  eq(sys.time(), 1798761660000, "a minute on");
  sys.nextApp();
  eq(sys.time(), 1798761660000, "in the next app");
});

it("sys.timezone() takes the zones that the board takes, and keeps the one it had otherwise", () => {
  const cpp = readFileSync("firmware/host-test/tests/test_modules.cpp", "utf8");
  const [, table] = cpp.match(/ kZones\[\] = \{\n([^]*?)\n\};/);
  const rows = [...table.matchAll(/^    \{"(.*)", (true|false)\},$/gm)];
  eq([rows.length, rows.length > 40], [table.split("\n").length, true], "every row is read");
  const sys = makeSys();
  eq(sys.timezone(), null, "none at first");
  for (const [, zone, valid] of rows) {
    sys.timezone("UTC0");
    if (valid === "true") eq([sys.timezone(zone), sys.timezone()], [true, zone]);
    else {
      throws(() => sys.timezone(zone), TypeError, "POSIX time zone");
      eq(sys.timezone(), "UTC0", `after ${zone}`);
    }
  }
  throws(() => sys.timezone("CET-1\n"), TypeError, "timezone(tz) needs a POSIX time zone");
  sys.nextApp();
  eq([sys.timezone(), sys.timezone(null), sys.timezone()], ["UTC0", true, null], "the next app has it, and can clear it");
});

it("sys.utcOffset() says what the board says, and leaves the zone alone", () => {
  const cpp = readFileSync("firmware/host-test/tests/test_modules.cpp", "utf8");
  const [, table] = cpp.match(/ kOffsets\[\] = \{\n([^]*?)\n\};/);
  const rows = [...table.matchAll(/^    \{"(.*)", "(.*)", (-?\d+)\},$/gm)];
  eq([rows.length, rows.length > 30], [table.split("\n").length, true], "every row is read");
  const sys = makeSys();
  for (const [, zone, from, minutes] of rows) eq(sys.utcOffset(zone, Date.parse(from)), +minutes, `${zone} at ${from}`);
  const summer = "CET-1CEST,M3.5.0,M10.5.0/3", change = Date.UTC(2026, 2, 29, 1);
  eq([sys.utcOffset(null, 0), sys.utcOffset("AAA0:00:30", 0), sys.utcOffset(summer, 8.64e15), sys.utcOffset(summer, -8.64e15),
    sys.utcOffset(summer, change - 0.5)], [0, -0.5, 120, 120, 60]);
  for (const bad of [Infinity, -Infinity, 8.64e15 + 1, -8.64e15 - 1])
    throws(() => sys.utcOffset("CET-1", bad), TypeError, "milliseconds since 1970");
  eq(sys.timezone(), null);
});

it("the clock of another city in the binding reference has its time and leaves the board's zone", async () => {
  const env = makeLv(), sys = makeSys({ uptime: env.uptime });
  new Function("lv", "sys", docExample("#### Another place's time"))(env.lv, sys);
  const [label] = env.screen.kids;
  await env.advance(9000);
  eq(label.props.text, "--:--", "no answer yet");
  sys.clockSet(Date.UTC(2026, 6, 1, 13, 5));
  await env.advance(1000);
  eq([label.props.text, sys.timezone()], ["09:05", null], "in summer");
  sys.clockSet(Date.UTC(2026, 11, 31, 1, 5));
  await env.advance(1000);
  eq(label.props.text, "20:05", "in winter, and on the day before");
});

it("the clock in the binding reference shows the time once there is one", async () => {
  const env = makeLv(), sys = makeSys({ uptime: env.uptime });
  new Function("lv", "sys", docExample("### What time it is"))(env.lv, sys);
  const [label] = env.screen.kids;
  await env.advance(9000);
  eq(label.props.text, "--:--", "no answer yet");
  const nine = new Date(2026, 11, 31, 9, 5).getTime();
  sys.clockSet(nine);
  await env.advance(1000);
  eq(label.props.text, "09:05");
  await env.advance(60000);
  eq(label.props.text, "09:06", "a minute on");
});

it("a file the test starts with has its directories, and they outlive it", () => {
  const fs = makeFs({ "/d/e/a": "1" });
  eq([fs.isDir("/d/e"), fs.list("/d/e"), fs.list("/d")], [true, ["a"], ["e"]]);
  fs.remove("/d/e/a");
  eq(fs.list("/d/e"), [], "after the only file in it is removed");
  eq([fs.write("/d/e/b", "2"), fs.list("/d/e")], [true, ["b"]], "and a new one is listed");
});

it("a refused call returns what the board returns and changes nothing", () => {
  const fs = makeFs({ "/a": "old" }, { "/d": ["x"] });
  const undo = ["read", "write", "append", "exists", "remove", "mkdir", "isDir", "list", "size", "rename"].map(m => fs.fail(m));
  eq([fs.read("/a"), fs.write("/a", "new"), fs.append("/a", "+"), fs.exists("/a"), fs.remove("/a"),
      fs.mkdir("/e"), fs.isDir("/d"), fs.list("/d"), fs.size("/a"), fs.rename("/a", "/b")],
     [null, false, false, true, false, false, false, null, null, false]);
  eq([fs.files, fs.dirs], [{ "/a": "old" }, { "/d": ["x"] }], "what is stored");
  for (const f of undo) f();
  eq([fs.write("/a", "new"), fs.read("/a"), fs.list("/d")], [true, "new", ["x"]], "once undone");
});

it("a file that cannot be opened is still there, as on the board", () => {
  const fs = makeFs({ "/a": "1", "/b": "2" }, { "/d": [] });
  const mend = fs.fail("open", { path: "/a" });
  eq([fs.read("/a"), fs.size("/a"), fs.write("/a", "3"), fs.append("/a", "3"), fs.rename("/a", "/c")], [null, null, false, false, false]);
  eq([fs.exists("/a"), fs.isDir("/a"), fs.list("/a"), fs.list("/")], [true, false, null, ["a", "b", "d"]]);
  eq([fs.read("/b"), fs.files["/a"]], ["2", "1"], "another file, and what is stored");
  eq([fs.remove("/a"), fs.exists("/a")], [true, false], "remove() opens nothing");
  mend();
  fs.fail("open");
  eq([fs.read("/b"), fs.exists("/none"), fs.write("/new", "1"), fs.list("/d")], [null, false, true, []], "without a path it is every file that is there");
});

it("a failure can be one path's, can throw, and the latest wins", () => {
  const fs = makeFs({ "/a": "1", "/b": "2" });
  fs.fail("read", { path: "/a", error: new RangeError("too big") });
  throws(() => fs.read("/a"), RangeError, "too big");
  eq(fs.read("/b"), "2", "another path");
  const undo = fs.fail("read");
  eq(fs.read("/a"), null, "a later failure for every path");
  undo();
  throws(() => fs.read("/a"), RangeError, "too big");
  throws(() => fs.fail("wirte"), Error, 'no fs call named "wirte"');
});

it("a write that fails can have stored a part of the text", () => {
  const fs = makeFs({ "/a": "old", "/b": "old" });
  const undo = [fs.fail("write", { part: 2 }), fs.fail("append", { part: 1 })];
  eq([fs.write("/a", "text"), fs.read("/a"), fs.append("/b", "+-"), fs.read("/b")], [false, "te", false, "old+"]);
  eq([fs.write("/new", "text"), fs.list("/").sort(), fs.write("/d/a", "text"), fs.exists("/d/a")], [false, ["a", "b", "new"], false, false], "a new file, and one that cannot be made");
  for (const f of undo) f();
  const mend = fs.fail("write", { part: 0, error: new Error("power cut") });
  throws(() => fs.write("/a", "text"), Error, "power cut");
  eq(fs.read("/a"), "", "emptied, and the power gone");
  mend();
  eq([fs.write("/a", "text"), fs.read("/a")], [true, "text"], "once undone");
  throws(() => fs.fail("rename", { part: 1 }), Error, "rename() stores no part of a text");
});

it("the file in the binding reference that is replaced as a whole always leaves one text to read", () => {
  const code = docExample("### A file that is replaced as a whole");
  eq(readFileSync("app/src/tasks.jsx", "utf8").includes("\n" + code), true, "the tasks app has the same two functions");
  const P = "/s.txt", BESIDE = P + ".new", cut = new Error("power cut");
  const start = files => {
    const fs = makeFs(files);
    return { fs, files, ...new Function("fs", code + "\nreturn { readWhole, replaceFile };")(fs) };
  };
  // Saves "new" over what is there with one call failing. Returns the answer, what is there
  // then, what the next start reads, and what is there after that.
  const use = (files, ...failure) => {
    const { fs, replaceFile } = start(files);
    if (failure.length) fs.fail(...failure);
    let said;
    try { said = replaceFile(P, "new"); } catch (e) { if (e !== cut) throw e; said = "cut"; }
    const then = { ...files };
    return [said, then, start(files).readWhole(P), files];
  };
  const old = () => ({ [P]: "old" }), whole = { [P]: "new" };
  eq(use(old()), [true, whole, "new", whole], "a save that works leaves one file");
  eq(use({}), [true, whole, "new", whole], "the first one");
  for (const part of [undefined, 0, 2]) {
    eq(use(old(), "write", { part }), [false, old(), "old", old()], `a write that fails after ${part}`);
    eq(use({}, "write", { part }), [false, {}, null, {}], `the first one that fails after ${part}`);
  }
  eq(use(old(), "remove", { path: P }), [false, { [P]: "old", [BESIDE]: "new" }, "old", old()], "an old file that does not go");
  eq(use(old(), "rename"), [false, { [BESIDE]: "new" }, "new", whole], "a rename that fails");
  eq(use(old(), "write", { part: 2, error: cut }), ["cut", { [P]: "old", [BESIDE]: "ne" }, "old", old()], "the power goes in the write");
  eq(use(old(), "remove", { error: cut }), ["cut", { [P]: "old", [BESIDE]: "new" }, "old", old()], "before the old file goes");
  eq(use(old(), "rename", { error: cut }), ["cut", { [BESIDE]: "new" }, "new", whole], "before the new one has its name");

  // The one beside the path is the only copy, and stays that until it has its name.
  const only = () => ({ [BESIDE]: "only" });
  eq(use(only()), [true, whole, "new", whole], "a save after a rename that failed");
  eq(use(only(), "write", { part: 2 }), [false, { [P]: "only" }, "only", { [P]: "only" }], "and one that fails as well");
  eq(use(only(), "rename"), [false, only(), "only", { [P]: "only" }], "and one that cannot give it its name");
  const { fs, files, readWhole } = start(only());
  fs.fail("rename");
  eq([readWhole(P), files], [null, only()], "nor does a start that cannot lose it");
  const shut = start({ [P]: "old", [BESIDE]: "new" });
  shut.fs.fail("read");
  eq([shut.readWhole(P), shut.files], [null, { [P]: "old", [BESIDE]: "new" }], "a file that cannot be read costs nothing");
});

it("a read over the firmware's cap throws, counted in bytes", () => {
  const src = readFileSync("firmware/lvgl-js-bindings/src/bindings_fs.cpp", "utf8");
  const cap = Number(src.match(/kMaxRead = (\d+) \* 1024;/)[1]) * 1024;
  const fs = makeFs({ "/full": "x".repeat(cap), "/over": "x".repeat(cap + 1), "/wide": "é".repeat(cap / 2 + 1) });
  eq(fs.read("/full").length, cap, "a file exactly at the cap");
  throws(() => fs.read("/over"), RangeError, `file larger than the ${cap} byte read limit`);
  throws(() => fs.read("/wide"), RangeError, "read limit");
});

it("with nothing mounted, available() says so and every call throws", () => {
  const fs = makeFs({ "/a": "1" });
  eq(fs.available(), true);
  fs.unmount();
  eq(fs.available(), false);
  for (const m of ["read", "write", "append", "exists", "remove", "mkdir", "isDir", "list", "size", "rename"])
    throws(() => fs[m]("/a", ""), TypeError, "no filesystem mounted");
});

// ---------------------------------------------------------------- the network

it("a radio hands each scan a list of its own, one scan for each deliver(), or null for one that fails", () => {
  const nets = [{ ssid: "a", rssi: -40, open: true, more: 1 }], wifi = makeWifi(nets), heard = [];
  const again = list => { heard.push(JSON.stringify(list)); list.length = 0; wifi.scan(again); };
  wifi.scan(again);
  eq(heard, [], "not at once");
  wifi.deliver();
  eq(heard.length, 1, "the next one waits for its own tick");
  wifi.deliver();
  eq([heard, nets.length], [Array(2).fill('[{"ssid":"a","rssi":-40,"open":true}]'), 1]);
  const broken = makeWifi(null);
  broken.scan(list => heard.push(list));
  broken.deliver();
  broken.deliver();
  eq(heard.slice(2), [null], "once");
});

it("a radio joins what it is given, and joins nothing once that is forgotten", () => {
  const wifi = makeWifi();
  const now = () => { const { connected, ssid, ip, rssi, saved } = wifi.status(); return [connected, ssid, ip, rssi, saved]; };
  eq(now(), [true, "home", "10.0.0.4", -52, true], "at first");
  wifi.save("other", "secret");
  eq(now(), [true, "other", "10.0.0.4", -52, true]);
  wifi.forget();
  eq([now(), wifi.connect(), now()], [[false, "", "", 0, false], false, [false, "", "", 0, false]]);
});

it("fetch() rejects as the board does when there is no good answer, and is free by then", async () => {
  const c = readFileSync("firmware/lvgl-js-bindings/src/bindings_wifi.cpp", "utf8");
  const most = Number(c.match(/kMaxBody = (\d+) \* 1024;/)[1]) * 1024;
  const room = Number(c.match(/char g_fetch_url\[(\d+)\];/)[1]);
  throws(() => makeFetch(() => null)("x".repeat(room)), TypeError, `at most ${room - 1} bytes, and this one has ${room}`);
  const answers = { "http://none/": null, "http://refused/": { status: -1 }, "http://empty/": { status: 204 }, "http://gone/": { status: 404, body: "gone" },
                    "https://full/": { status: 299, body: "x".repeat(most) }, "http://over/": { status: 200, body: "\u00e9".repeat(most / 2) + "x" },
                    "http://moved/": { status: 300, body: "" } };
  const asked = [], fetch = makeFetch(url => { asked.push(url); return answers[url]; });
  const said = [];
  for (const url of [...Object.keys(answers), "ftp://a/", "a", "HTTP://a/"])
    await fetch(url).then(({ status, ok, body }) => said.push([status, ok, body.length]), e => {
      said.push([e.name, ...Object.entries(e).flat()]);
      return fetch("http://empty/");
    });
  const failed = (message, status) => ["Error", "message", message, "status", status];
  eq(said, [failed("request failed", -1), failed("request failed", -1), [204, true, 0], [404, false, 4], [299, true, most],
            failed("response too large", -1001), [300, false, 0], ...Array(3).fill(failed("bad url", -1000))]);
  eq(asked.filter(url => !(url in answers)), [], "a bad url reaches no server");
  for (const [name, code] of [["kErrBadUrl", -1000], ["kErrTooLarge", -1001]]) eq(c.includes(`${name} = ${code};`), true, name);
});

// ---------------------------------------------------------------- run

for (const [name, fn] of tests) {
  try { await fn(); passed++; } catch (e) { failures.push([name, e]); }
}

if (failures.length) {
  for (const [name, e] of failures) {
    console.error(`FAIL  ${name}`);
    console.error("      " + String(e.message).split("\n").join("\n      "));
  }
  console.error(`\n${failures.length} failed, ${passed} passed`);
  process.exit(1);
}
console.log(`ok — ${passed} lv-mock tests passed`);
