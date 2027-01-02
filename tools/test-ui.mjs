// test-ui.mjs — the reconciler's tests, run on the PC.
//
//   node tools/test-ui.mjs
//
// app/selftest.js remains the real test of the binding layer, because only the
// board can run it. This covers the part that is pure JavaScript: given a tree
// and then a different tree, does app/lib/ui.js make the right `lv` calls? The
// interesting assertions are about what it did *not* do — a re-render that
// creates no widgets, a reorder that moves rather than rebuilds, a handler
// swapped without a second .on().
//
// It loads app/lib/ui.js as text and evaluates it with a fake `lv` in scope,
// which is the same thing the board does with the real one.

import { readFileSync } from "node:fs";
import { setFlagsFromString } from "node:v8";
import { runInNewContext } from "node:vm";
import { transformJsx } from "./jsx.mjs";
import { makeLv, makeFs, makeSys, makeWifi, MADE_WITHOUT, MADE_FLEX, MADE_ALIGN } from "./lv-mock.mjs";
import { docBlocks } from "./doc-blocks.mjs";
import { deriveModel } from "./widget-methods.mjs";
import { derivePropModel } from "./widget-props.mjs";

let passed = 0, failed = 0;
const failures = [];

function test(name, fn) {
  return Promise.resolve()
    .then(fn)
    .then(() => { passed++; })
    .catch(e => { failed++; failures.push([name, e]); });
}

function eq(actual, expected, what) {
  const a = typeof actual === "string" ? actual : JSON.stringify(actual);
  const b = typeof expected === "string" ? expected : JSON.stringify(expected);
  if (a !== b) throw new Error(`${what || "value"}:\n  expected: ${b}\n  actual:   ${a}`);
}

function ok(cond, what) {
  if (!cond) throw new Error(what || "expected true");
}

// A fresh runtime per test: the module keeps global scheduling state, and one
// test's pending render must not land in the next one.
function fresh() {
  const env = makeLv();
  const src = readFileSync("app/lib/ui.js", "utf8");
  const load = new Function("lv", "console", src + "\n;return UI;");
  return { ...env, ui: load(env.lv, console) };
}

// A parent for a tree, on the same board, that nothing done to the screen reaches. It is
// in another widget because the runtime takes one without an .index() for the screen.
function elsewhere(lv) {
  const around = lv.obj(lv.screen());
  lv.screen().kids.pop();
  return lv.obj(around);
}

// The runtime with a `sys` it can hear the exit from. sys.nextApp() leaves the app.
function leavable(over) {
  const env = makeLv(), sys = makeSys(over);
  const load = new Function("lv", "sys", "console", readFileSync("app/lib/ui.js", "utf8") + "\n;return UI;");
  return { ...env, sys, ui: load(env.lv, sys, console) };
}

const settle = () => new Promise(r => setImmediate(r));

// ---------------------------------------------------------------- tests

const tests = [];
const it = (name, fn) => tests.push([name, fn]);

it("mounts a tree in declaration order", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  render([
    h("label", { text: "one" }),
    h("obj", null, h("label", { text: "two" })),
  ]);
  eq(dump(), 'label "one"\nobj\n  label "two"\n');
});

it("empties the root before mounting, so it owns the ordering", () => {
  const { ui, lv, dump } = fresh();
  lv.label(lv.screen(), { text: "left over" });
  ui.render(ui.h("label", { text: "mine" }));
  eq(dump(), 'label "mine"\n');
});

it("text children become the text prop", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  render(h("button", null, "Scan"));
  eq(dump(), 'button "Scan"\n');
});

it("a bare string where a widget belongs becomes a label", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  render(h("obj", null, "hello"));
  eq(dump(), 'obj\n  label "hello"\n');
});

it("re-render patches props instead of recreating widgets", async () => {
  const { ui, stats, dump } = fresh();
  const { h, render, useState } = ui;
  let bump;
  function App() {
    const [n, setN] = useState(0);
    bump = () => setN(n + 1);
    return h("obj", { w: 100 }, h("label", { text: "count " + n, color: "#fff" }));
  }
  render(h(App));
  const created = stats.created;
  bump();
  await settle();
  eq(dump(), 'obj\n  label "count 1"\n');
  eq(stats.created, created, "widgets created by the re-render");
  eq(stats.deleted, 0, "widgets deleted by the re-render");
});

it("only changed props reach .set()", async () => {
  const { ui, patches } = fresh();
  const { h, render, useState } = ui;
  let bump;
  function App() {
    const [n, setN] = useState(0);
    bump = () => setN(n + 1);
    // Everything but value is identical every render, including a fresh array
    // literal for range — which is a different object each time and would be
    // rewritten on every render by an identity comparison.
    return h("slider", { w: 100, h: 20, range: [0, 100], value: n });
  }
  render(h(App));
  patches.length = 0;
  bump();
  await settle();
  eq(patches, [{ tag: "slider", keys: ["value"] }], "the props sent to the widget");
});

it("a label rewrites its text and nothing else", async () => {
  const { ui, patches } = fresh();
  const { h, render, useState } = ui;
  let bump;
  function App() {
    const [n, setN] = useState(0);
    bump = () => setN(n + 1);
    return h("label", { color: "#F0F4F8", font: 20, align: "center" }, "count " + n);
  }
  render(h(App));
  patches.length = 0;
  bump();
  await settle();
  eq(patches, [{ tag: "label", keys: ["text"] }], "the props sent to the widget");
});

it("an unchanged state write renders nothing", async () => {
  const { ui, stats } = fresh();
  const { h, render, useState } = ui;
  let write;
  function App() {
    const [n, setN] = useState(7);
    write = () => setN(7);
    return h("label", { text: String(n) });
  }
  render(h(App));
  const before = stats.sets;
  write();
  await settle();
  eq(stats.sets, before, ".set() calls after writing the same value");
});

it("a handler is registered once and swapped by identity", async () => {
  const { ui, stats, screen, fire } = fresh();
  const { h, render, useState } = ui;
  const seen = [];
  let bump;
  function App() {
    const [n, setN] = useState(0);
    bump = () => setN(n + 1);
    // A different closure every render — the case that would leak an .on() per
    // render if the runtime bound the prop directly.
    return h("button", { text: "go", onClick: () => seen.push(n) });
  }
  render(h(App));
  const handlers = stats.handlers;
  bump();
  await settle();
  bump();
  await settle();
  eq(stats.handlers, handlers, ".on() registrations after two re-renders");
  fire(screen.kids[0], "click");
  eq(seen, [2], "the handler that fired");
});

it("dropping a handler prop stops the callback", async () => {
  const { ui, screen, fire } = fresh();
  const { h, render, useState } = ui;
  const seen = [];
  let disable;
  function App() {
    const [on, setOn] = useState(true);
    disable = () => setOn(false);
    return h("button", on ? { text: "go", onClick: () => seen.push(1) } : { text: "go" });
  }
  render(h(App));
  fire(screen.kids[0], "click");
  disable();
  await settle();
  fire(screen.kids[0], "click");
  eq(seen, [1], "clicks that reached the handler");
});

it("the widgets added to the binding layer are reachable as tags", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  render([
    h("bar", { range: [0, 100], value: 40 }),
    h("checkbox", null, "Enable"),
    h("roller", { options: ["one", "two"], value: 1 }),
    h("dropdown", { options: ["a", "b"] }),
    h("spinner", { duration: 800 }),
    h("led", { color: "#4CAF50", value: true }),
    h("box", { gap: 4 }, h("label", null, "in it")),
  ]);
  eq(dump(), 'bar\ncheckbox "Enable"\nroller\ndropdown\nspinner\nled\nbox\n  label "in it"\n');
});

it("an options array is compared by contents, not identity", async () => {
  const { ui, patches } = fresh();
  const { h, render, useState } = ui;
  let pick;
  function App() {
    const [n, setN] = useState(0);
    pick = () => setN(1);
    // A fresh array literal every render, as any real app would write it.
    return h("roller", { options: ["red", "green", "blue"], value: n });
  }
  render(h(App));
  patches.length = 0;
  pick();
  await settle();
  eq(patches, [{ tag: "roller", keys: ["value"] }], "only the selection was rewritten");
});

it("a picker given new options ends on the row its value prop says", async () => {
  for (const tag of ["roller", "dropdown"]) {
    const { ui, patches, screen } = fresh();
    const { h, render } = ui;
    const old = ["a", "b", "c"];
    const root = render(h(tag, { options: old, value: 1 }));
    const w = screen.kids[0];
    const update = props => { patches.length = 0; root.update(h(tag, props)); return w.value(); };

    eq(update({ options: ["x", "a", "b"], value: 1 }), 1, `${tag}: though "b" is further down now`);
    eq(patches, [{ tag, keys: ["options", "value"] }], `${tag}: both went in one call`);
    eq(update({ options: ["x"], value: 1 }), 0, `${tag}: a shorter list holds it to the last row`);
    eq(update({ options: old, value: 1 }), 1, `${tag}: and a longer one brings it back`);
    w.value(2);
    eq(update({ options: old.slice(), value: 1 }), 2, `${tag}: equal options send nothing`);
    eq(patches, [], `${tag}: nothing went`);
    eq(update({ options: null, value: 1 }), 2, `${tag}: so do none`);
    eq(patches, [], `${tag}: and nothing went`);
    eq(update({ options: ["c", "b", "a"], value: 1 }), 1, `${tag}: other options go back to the prop`);
  }
});

it("a picker without a value prop keeps the option a person picked", async () => {
  for (const tag of ["roller", "dropdown"]) {
    const { ui, patches, screen, change } = fresh();
    const { h, render } = ui;
    const root = render(h(tag, { options: ["a", "b", "c"], infinite: true }));
    change(screen.kids[0], 2);
    patches.length = 0;
    root.update(h(tag, { options: ["x", "c"], infinite: true }));
    eq(patches, [{ tag, keys: ["options"] }], `${tag}: only the options went`);
    eq(screen.kids[0].value(), 1, `${tag}: "c" is still selected`);
  }
});

it("an arc's knob comes and goes between renders, on the same widget", async () => {
  const { ui, patches, stats, screen, change } = fresh();
  const { h, render } = ui;
  const values = [];
  const arc = props => h("arc", { value: 5, onChange: e => values.push(e.value), ...props });
  const root = render(arc({ knob: true }));
  const w = screen.kids[0];
  const draggable = () => { try { change(w, 7); return true; } catch { return false; } };
  const after = props => {
    patches.length = 0;
    root.update(arc(props));
    return [patches.map(p => p.keys.join()).join(), draggable()];
  };
  eq(after({ knob: false }), ["knob", false], "taken off");
  eq(after({ knob: false }), ["", false], "not sent again");
  eq(after({ knob: true }), ["knob", true], "put back");
  eq(after({ knob: false }), ["knob", false], "taken off again");
  eq(after({}), ["knob", true], "back when the prop is gone, as on an arc that never had it");
  eq(after({ clickable: false, knob: false }), ["clickable,knob", false], "neither");
  eq(after({ clickable: false }), ["knob", false], "a knob, on an arc that is not clickable");
  eq(after({}), ["clickable", true], "and both");
  eq(values, [7, 7, 7], "each drag was heard once");
  eq([stats.created, stats.deleted, screen.kids[0] === w], [1, 0, true], "one arc all along");
});

it("an led's value and brightness can change one at a time", async () => {
  const { ui, patches, screen, lamp } = fresh();
  const { h, render, useState } = ui;
  let show;
  function App() {
    const [s, setS] = useState({ on: true, level: 120 });
    show = (on, level) => setS({ on, level });
    return h("led", { value: s.on, brightness: s.level });
  }
  render(h(App));
  const led = screen.kids[0];
  const after = async (on, level) => {
    patches.length = 0;
    show(on, level);
    await settle();
    return [patches.map(p => p.keys.join()).join(), led.value(), lamp(led)];
  };
  eq(await after(false, 120), ["value", false, 0], "turned off");
  eq(await after(true, 120), ["value", true, 120], "turned on again, at the brightness it had");
  eq(await after(true, 40), ["brightness", true, 40], "dimmed while on");
  eq(await after(false, 40), ["value", false, 0], "off again");
  eq(await after(false, 200), ["brightness", false, 0], "brightness changed while off");
  eq(await after(true, 200), ["value", true, 200], "and there once on");
});

it("a change event carries the widget's value", () => {
  const { ui, screen, fire } = fresh();
  const { h, render } = ui;
  let got = null;
  render(h("slider", { value: 42, onChange: e => { got = e.value; } }));
  fire(screen.kids[0], "change");
  eq(got, 42, "the value on the event");
});

it("a render that writes the value back does not call onChange", async () => {
  for (const [tag, first, typed, shown] of [["slider", 0, 41, 40], ["roller", 0, 2, 1], ["dropdown", 0, 2, 1],
                                            ["arc", 0, 41, 40], ["textarea", "", "ab", "AB"]]) {
    const { ui, patches, screen, change } = fresh();
    const { h, render, useState } = ui;
    const heard = [];
    let write;
    function App() {
      const [v, set] = useState(first);
      write = set;
      return h(tag, { value: v, onChange: e => { heard.push(e.value); set(shown); } });
    }
    render(h(App));
    const w = screen.kids[0];
    patches.length = 0;
    change(w, typed);
    await settle();
    eq([w.value(), patches], [shown, [{ tag, keys: ["value"] }]], `${tag}: the render wrote it`);
    write(first);
    await settle();
    eq([w.value(), patches.length], [first, 2], `${tag}: and again, for a write from outside`);
    eq(heard, [typed], `${tag}: only the person was heard`);
  }
});

it("removing a child deletes exactly that widget", async () => {
  const { ui, stats, dump } = fresh();
  const { h, render, useState } = ui;
  let hide;
  function App() {
    const [show, setShow] = useState(true);
    hide = () => setShow(false);
    return h("obj", null,
      h("label", { text: "a" }),
      show && h("label", { text: "b" }),
      h("label", { text: "c" }));
  }
  render(h(App));
  const deleted = stats.deleted;
  hide();
  await settle();
  eq(dump(), 'obj\n  label "a"\n  label "c"\n');
  eq(stats.deleted - deleted, 1, "widgets deleted");
});

it("a child appearing in the middle lands in the right place", async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  let show;
  function App() {
    const [on, setOn] = useState(false);
    show = () => setOn(true);
    return h("obj", null,
      h("label", { text: "a" }),
      on && h("label", { text: "b" }),
      h("label", { text: "c" }));
  }
  render(h(App));
  eq(dump(), 'obj\n  label "a"\n  label "c"\n');
  show();
  await settle();
  eq(dump(), 'obj\n  label "a"\n  label "b"\n  label "c"\n', "declaration order after the insert");
});

it("keyed children reorder by moving, not rebuilding", async () => {
  const { ui, stats, dump } = fresh();
  const { h, render, useState } = ui;
  let reverse;
  function App() {
    const [order, setOrder] = useState(["a", "b", "c"]);
    reverse = () => setOrder(["c", "b", "a"]);
    return h("obj", null, ...order.map(k => h("label", { key: k, text: k })));
  }
  render(h(App));
  const created = stats.created, deleted = stats.deleted;
  reverse();
  await settle();
  eq(dump(), 'obj\n  label "c"\n  label "b"\n  label "a"\n');
  eq(stats.created, created, "widgets created by the reorder");
  eq(stats.deleted, deleted, "widgets deleted by the reorder");
  ok(stats.moves > 0, "expected at least one .index() move");
});

it("a keyed insert at the front keeps the existing widgets", async () => {
  const { ui, stats, screen, dump } = fresh();
  const { h, render, useState } = ui;
  let unshift;
  function App() {
    const [items, setItems] = useState(["b", "c"]);
    unshift = () => setItems(["a", "b", "c"]);
    return h("obj", null, ...items.map(k => h("label", { key: k, text: k })));
  }
  render(h(App));
  const wasB = screen.kids[0].kids[0].id;
  const created = stats.created;
  unshift();
  await settle();
  eq(dump(), 'obj\n  label "a"\n  label "b"\n  label "c"\n');
  eq(stats.created - created, 1, "widgets created for one new row");
  eq(screen.kids[0].kids[1].id, wasB, "the surviving widget is the same one");
});

it("changing an element's type replaces it in place", async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  let swap;
  function App() {
    const [big, setBig] = useState(false);
    swap = () => setBig(true);
    return h("obj", null,
      h("label", { text: "top" }),
      big ? h("arc", { value: 1 }) : h("slider", { value: 1 }),
      h("label", { text: "bottom" }));
  }
  render(h(App));
  swap();
  await settle();
  eq(dump(), 'obj\n  label "top"\n  arc\n  label "bottom"\n');
});

it("a removed prop reverts to its neutral value", async () => {
  const { ui, screen } = fresh();
  const { h, render, useState } = ui;
  let show;
  function App() {
    const [busy, setBusy] = useState(true);
    show = () => setBusy(false);
    return h("label", busy ? { text: "x", hidden: true } : { text: "x" });
  }
  render(h(App));
  eq(screen.kids[0].props.hidden, true, "hidden while busy");
  show();
  await settle();
  eq(screen.kids[0].props.hidden, false, "hidden after the prop went away");
});

// The runtime's own tables, so that a prop or a tag that joins them is tested here with no
// new case.
const { RESET, PARENT_MADE, NEVER_FALSE } =
  new Function(readFileSync("app/lib/ui.js", "utf8") + "\n;return { RESET, PARENT_MADE, NEVER_FALSE };")();

// Every maker the C layer has, and the tags that a parent makes.
const BINDINGS = readFileSync("firmware/lvgl-js-bindings/src/bindings_lv.cpp", "utf8");
const MODEL = deriveModel(BINDINGS);
const ALL_TAGS = [...MODEL.classOfTag.keys(), ...Object.keys(PARENT_MADE)];

// Mounts <tag> with the props, inside the parent it needs. `w` is its widget, and
// update() renders it with others.
function mountTag(tag, props) {
  const env = fresh();
  const { h, render } = env.ui;
  const under = PARENT_MADE[tag];
  const tree = p => under ? h(under, null, h(tag, { name: "n", ...p })) : h(tag, p);
  const root = render(tree(props));
  const w = under ? env.screen.kids[0].kids[0] : env.screen.kids[0];
  env.patches.length = 0;
  return { ...env, w, update: p => { env.patches.length = 0; root.update(tree(p)); } };
}

// The ways for a prop not to be there.
const GONE = { "left out": () => ({}), "null": k => ({ [k]: null }), "undefined": k => ({ [k]: undefined }) };

const valuesOf = k => k === "flex" ? ["row", "column", "none"] : k === "flexAlign" ? ["center", ["end", "center"], "start"] :
  k === "align" ? ["center", "bottom-mid", "top-left"] : k === "arcWidth" || k === "gap" ? [5, 0, 20] :
  k === "textAlign" ? ["center", "left"] : k === "longMode" ? ["dots", "clip"] : k === "opacity" ? [0.5, 0, 1] :
  k === "disabled" ? [true, false] :
  RESET[k] === "theme" ? ["#ff8800", 0x00ff00] :
  ({ boolean: [true, false], number: [2, 9], object: [[2, 9], [0, 40]] })[typeof RESET[k]];

it("a prop that goes is back to what that kind of widget is made with, however it goes", () => {
  // For a pair that this kind does not take the mock has the object that was sent.
  const shown = (w, k) => Object(w.props[k]) === w.props[k] ? [w.props[k][0], w.props[k][1]] : w.props[k];
  for (const k in RESET) for (const tag of ALL_TAGS) {
    const made = k === "flex" ? MADE_FLEX[tag] ?? "none" : k === "align" ? MADE_ALIGN[tag] ?? "top-left" : MADE_WITHOUT[k]?.includes(tag) ? false : RESET[k];
    for (const [first, none] of Object.entries(GONE)) {
      const { w, patches, update } = mountTag(tag, none(k));
      ok(w.props[k] == null, `${k} on ${tag}, mounted ${first}`);
      for (const value of valuesOf(k)) for (const [how, gone] of Object.entries(GONE)) {
        const name = `${k} on ${tag}, mounted ${first}, ${value}, then ${how}`;
        update({ [k]: value });
        eq(shown(w, k), value, `${name}: given`);
        update(gone(k));
        eq([shown(w, k), patches.length], [made, 1], name);
        for (const [again, still] of Object.entries(GONE)) {
          update(still(k));
          eq(patches, [], `${name}, then ${again}`);
        }
      }
    }
  }
});

it("a prop whose name every object inherits has nothing to go back to", () => {
  eq([RESET, NEVER_FALSE].map(table => "toString" in table), [false, false], "the tables");
  // The tables asked before those say no to this one only because what it inherits is 0.
  Object.defineProperty(Object.prototype, "inherited", { configurable: true, writable: true, value: 0 });
  try {
    for (const k of ["toString", "inherited"]) for (const tag of ["label", "slider"])
      for (const [how, gone] of Object.entries({ "left out": {}, "null": { [k]: null }, "undefined": { [k]: undefined } })) {
        const { patches, update } = mountTag(tag, { [k]: 7 });
        update({ pad: 1, ...gone });
        eq(patches, [{ tag, keys: ["pad"] }], `${k} on ${tag}, ${how}`);
      }
  } finally {
    delete Object.prototype.inherited;
  }
});

// Whether a prop that each method of PropReader in bindings_lv.cpp reads takes a word, a
// pair, or a value that can go back to the theme's, which false is not to stand for. It is not about what
// the method makes of a false: pair() reads one as [0, 0], while color() and options(), which
// have nothing to go back to, ignore it.
const REFUSES_FALSE = { word: true, pair: true, flex_align: true, number: false, held_number: false, flag: false, text: false,
                        value: false, size: false, color: false, options: false, theme_color: true, theme_number: true, theme_fill: true,
                        theme_word: true, theme_fraction: true };

it("NEVER_FALSE has the props that the C layer reads as a word, a pair or something of the theme's, and no others", () => {
  const { readAs } = derivePropModel(BINDINGS, MODEL);
  eq([...new Set(readAs.values())].filter(as => !(as in REFUSES_FALSE)), [], "ways to read a prop that are not in REFUSES_FALSE");
  eq(Object.keys(NEVER_FALSE).sort(), [...readAs.keys()].filter(k => REFUSES_FALSE[readAs.get(k)]).sort(), "the props");
});

it("a prop goes back to the theme's if the C layer has a word for that, and no other does", () => {
  const { readAs } = derivePropModel(BINDINGS, MODEL);
  eq(Object.keys(RESET).filter(k => RESET[k] === "theme").sort(), [...readAs.keys()].filter(k => readAs.get(k).startsWith("theme_")).sort());
});

it("a prop with nothing to go back to keeps its last value, however it goes", () => {
  for (const [tag, k, a, b] of [
    ["obj", "borderColor", "#111111", "#222222"], ["label", "color", 1, 2], ["label", "font", 14, 20], ["obj", "w", 10, "50%"],
    ["obj", "pad", 4, 0], ["obj", "border", 2, 0],
    ["bar", "value", 3, 0], ["led", "value", false, true], ["roller", "visibleRows", 2, 3],
    ["dropdown", "options", ["a"], ["b", "c"]], ["tabview", "bar", 30, 40],
  ])
    for (const [how, gone] of Object.entries(GONE)) {
      const name = `${k} on ${tag}, ${how}`;
      const { w, patches, update } = mountTag(tag, gone(k));
      for (const value of [a, b, a]) {
        update({ [k]: value });
        eq(w.props[k], value, `${name}: given`);
        update(gone(k));
        eq([w.props[k], patches], [value, []], name);
      }
    }
});

it("false is no value for a prop that takes a word, a pair or \"theme\", and 0 for any other number", () => {
  for (const [tag, k, value, made] of [
    ["obj", "flex", "row", "none"], ["list", "flex", "row", "column"], ["obj", "flexAlign", "center", "start"],
    ["slider", "range", [0, 10], [0, 100]], ["arc", "angles", [0, 270], [135, 45]], ["chart", "divs", [1, 1], [3, 5]],
    ["obj", "align", "center", "top-left"], ["keyboard", "align", "center", "bottom-mid"],
    ["bar", "indicatorColor", "#ff8800", "theme"], ["switch", "knobColor", 0, "theme"],
    ["arc", "arcWidth", 0, "theme"], ["spinner", "trackColor", 0, "theme"], ["obj", "bg", "none", "theme"],
    ["box", "opacity", 0, "theme"], ["box", "gap", 0, "theme"], ["label", "textAlign", "left", "theme"],
    ["label", "longMode", "dots", "wrap"],
  ]) {
    const name = `${k} on ${tag}`;
    const { w, patches, update, flow } = mountTag(tag, { [k]: false });
    ok(!(k in w.props), `${name}: not given to a new widget`);
    eq(flow(w), MADE_FLEX[tag] ?? "none", `${name}: which is laid out as if without it`);
    for (const none of [false, null, false]) {
      update({ [k]: none });
      eq(patches, [], `${name}: ${none} is no change`);
    }
    update({ [k]: value });
    eq(w.props[k], value, `${name}: given`);
    update({ [k]: false });
    eq(w.props[k], made, `${name}: gone`);
    eq(flow(w), MADE_FLEX[tag] ?? "none", `${name}: and the layout`);
  }
  // The fake lv keeps what it was sent, but for the two that it holds to limits as the board does.
  for (const [k, sent] of [["pad", 0], ["border", 0], ["x", false], ["maxLength", false], ["brightness", false]]) {
    const { w, update } = mountTag("obj", { [k]: 5 });
    update({ [k]: false });
    eq(w.props[k], sent, `${k} is sent, for the board to take as 0`);
  }
  const { flow, w, update } = mountTag("obj", { flex: "column", flexAlign: "center" });
  update({ flex: false, flexAlign: "center" });
  eq(flow(w), "row", "a flexAlign with a flex of false is one without a flex");
  update({ flex: false, flexAlign: "end" });
  eq(flow(w), "row", "and so is another");
  update({ flex: false });
  eq(flow(w), "none", "and one that goes takes the flex it turned on along");
});

it("a range that goes brings back the value it had cut", () => {
  for (const tag of ["slider", "arc", "bar"]) for (const none of [{}, { range: null }, { range: false }]) {
    const { w, update } = mountTag(tag, { value: 80, range: [0, 50] });
    eq(w.value(), 50, `${tag}: cut`);
    update({ value: 80, ...none });
    eq(w.value(), 80, `${tag}: ${JSON.stringify(none)}`);
  }
});

it("a value of null does not go along with a new range or new options", () => {
  for (const [tag, k, a, b] of [["bar", "range", [0, 10], [0, 20]], ["roller", "options", ["a"], ["b"]]]) {
    const { patches, update } = mountTag(tag, { [k]: a, value: null });
    update({ [k]: b, value: null });
    eq(patches, [{ tag, keys: [k] }], tag);
  }
});

it("without a flex prop a widget is laid out as a new one with the same props would be", () => {
  const states = [];
  for (const flex of [{}, { flex: null }, { flex: "row" }, { flex: "column" }, { flex: "none" }])
    for (const align of [{}, { flexAlign: null }, { flexAlign: "center" }, { flexAlign: ["end", "start"] }])
      states.push({ ...flex, ...align });
  for (const tag of ["obj", "button", "list", "row", "tabview", "tab"]) {
    const asNew = new Map(states.map(p => { const it = mountTag(tag, p); return [p, it.flow(it.w)]; }));
    for (const a of states) {
      const { w, flow, update } = mountTag(tag, a);
      eq(flow(w), asNew.get(a), `${tag}: ${JSON.stringify(a)}`);
      let was = a;
      for (const b of states) for (const c of states) for (const p of [b, c, a]) {
        update(p);
        eq(flow(w), asNew.get(p), `${tag}: ${JSON.stringify(was)}, then ${JSON.stringify(p)}`);
        was = p;
      }
    }
  }
});

it("onRelease ends what onPress began, though a render has hidden the widget", async () => {
  const { ui, screen, fire } = fresh();
  const { h, render, useState } = ui;
  const seen = [];
  function App() {
    const [down, setDown] = useState(false);
    seen.push(down);
    return h("button", { hidden: down, onPress: () => setDown(true), onClick: () => seen.push("click"),
                         onRelease: ({ target, type, x, y }) => { seen.push([target === screen.kids[0], type, x, y]); setDown(false); } });
  }
  render(h(App));
  const [w] = screen.kids;
  fire(w, "press", 1, 2);
  await settle();
  eq([w.props.hidden, seen], [true, [false, true]], "the render that hides it raises none");
  fire(w, "release", 3, 4);
  await settle();
  eq([seen, w.props.hidden], [[false, true, [true, "release", 3, 4], false], false]);
});

it("a handler, a ref or a key of null is none", () => {
  for (const none of [null, undefined]) {
    const heard = [], ref = { current: null };
    const { w, fire, screen, update } = mountTag("button", { onClick: none, ref: none, key: none });
    fire(w, "click");
    update({ onClick: () => heard.push("click"), ref });
    fire(w, "click");
    ok(ref.current === w, "the ref has it");
    update({ onClick: none, ref: none, key: none });
    fire(w, "click");
    eq([heard, ref.current, screen.kids[0] === w], [["click"], null, true], String(none));
  }
});

it("a row with nothing in it has an empty caption, and one with columns has none from the start", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  render(h("list", null, h("row"), h("row", null, null, false), h("row", null, h("label", { text: "a" })), h("row", { text: "" }, h("label"))));
  eq(screen.kids[0].kids.map(row => row.kids.map(k => [!!k.synthetic, k.props.text])),
     [[[true, ""]], [[true, ""]], [[false, "a"]], [[true, ""]]]);
});

it("a prop that takes a row down on its way to columns leaves nothing to empty", () => reporting(async errors => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const tree = render(h("list", null, h("row", null, "text")));
  tree.update(h("list", null, h("row", { pad: { valueOf() { tree.unmount(); return 1; } } }, h("label"))));
  eq([errors, screen.kids], [[], []]);
}));

it("the rows of the log in the docs move with their columns, and only what changed is written", () => {
  const env = fresh(), { ui, screen, stats } = env;
  const { Log } = docExample("### A row with columns", "Log", env);
  const entry = (id, took) => ({ id, at: `09:0${id}`, what: `Work ${id}`, took });
  const log = ids => ui.h(Log, { entries: ids.map(([id, took]) => entry(id, took)) });
  const tree = ui.render(log([[1, "25:00"], [2, "5:00"], [3, "1:15"]]));
  const [list] = screen.kids, rows = [...list.kids], cells = rows.map(row => [...row.kids]);
  eq(rows.map(row => row.kids.map(k => k.props.text)), [["09:01", "Work 1", "25:00"], ["09:02", "Work 2", "5:00"], ["09:03", "Work 3", "1:15"]]);
  const { created, sets } = stats;
  tree.update(log([[3, "1:15"], [1, "26:00"], [2, "5:00"]]));
  eq(list.kids.map(row => rows.indexOf(row)), [2, 0, 1], "the same rows, in their new order");
  eq(rows.every((row, i) => row.kids.every((k, n) => k === cells[i][n])), true, "each with its own columns");
  eq([stats.created - created, stats.sets - sets, cells[0][2].props.text], [0, 1, "26:00"], "and one text is written");
  tree.update(log([[2, "5:00"]]));
  eq(list.kids.map(row => row.kids.map(k => k.props.text)), [["09:02", "Work 2", "5:00"]]);
});

it("a row whose own update throws goes from a text to columns at the next render", () => reporting(async errors => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const at = (...kids) => h("list", null, h("row", null, ...kids)), columns = [h("label", { text: "a" }), h("label", { text: "b" })];
  const tree = render(at("text")), [row] = screen.kids[0].kids, clean = row.clean;
  row.clean = () => { throw new Error("nope"); };
  try { tree.update(at(...columns)); } catch (e) { errors.push(e.message); }
  eq(errors.length, 1, "it is reported");
  row.clean = clean;
  tree.update(at(...columns));
  eq(row.kids.map(k => [!!k.synthetic, k.props.text]), [[false, "a"], [false, "b"]]);
}));

it("list rows are made by the list and deleted individually", async () => {
  const { ui, stats, dump } = fresh();
  const { h, render, useState } = ui;
  let drop;
  function App() {
    const [rows, setRows] = useState(["one", "two", "three"]);
    drop = () => setRows(["one", "three"]);
    return h("list", { w: 100 }, ...rows.map(r => h("row", { key: r, text: r })));
  }
  render(h(App));
  eq(dump(), 'list\n  row "one"\n  row "two"\n  row "three"\n');
  const created = stats.created;
  drop();
  await settle();
  eq(dump(), 'list\n  row "one"\n  row "three"\n');
  eq(stats.created, created, "widgets created by removing a row");
});

it("tab contents update in place, and a new last tab joins the tabview there is", async () => {
  const { ui, screen, dump } = fresh();
  const { h, render, useState } = ui;
  let bump, addTab;
  function App() {
    const [n, setN] = useState(0);
    const [three, setThree] = useState(false);
    bump = () => setN(n + 1);
    addTab = () => setThree(true);
    return h("tabview", { bar: 30 },
      h("tab", { name: "A" }, h("label", { text: "n=" + n })),
      h("tab", { name: "B" }),
      three && h("tab", { name: "C" }));
  }
  render(h(App));
  const tabview = screen.kids[0].id;
  bump();
  await settle();
  eq(dump(), 'tabview\n  tab name="A"\n    label "n=1"\n  tab name="B"\n',
     "the tabview survived a content change");
  eq(screen.kids[0].id, tabview, "the same tabview widget");
  addTab();
  await settle();
  eq(screen.kids[0].id, tabview, "still the same tabview");
  eq(dump(), 'tabview\n  tab name="A"\n    label "n=1"\n  tab name="B"\n  tab name="C"\n');
});

// Each list is the tabs of one render, shown on the tab in brackets. A capital letter is
// the tab's name and key, a small one a tab with that name and no key. `kept` are the
// tabs of the second render that are the same widgets as before.
for (const [from, to, kept] of [
  // Tabs that go, and tabs that come after the rest: the tabview stays.
  ["A [B] C", "A [C]", "A C"],
  ["A B [C]", "A [C]", "A C"],
  ["A [B] C", "[A]", "A"],
  ["A B [C]", "A [B]", "A B"],
  ["[A] B C", "[B] C", "B C"],
  ["[A]", "", ""],
  ["", "[A] B", ""],
  ["A [B]", "A [B] C", "A B"],
  ["A [B] C", "A [C] D", "A C"],
  ["A [B]", "[A] D", "A"],
  ["A [B]", "[C] D", ""],
  // Without keys a tab is known by its place, so those after a gap are made again.
  ["a b [c]", "[a] c", "a"],
  ["a [b] c", "a [b]", "a b"],
  ["a [b]", "[a] c", "a"],
  // Anything else needs an order LVGL cannot give the tabs, so the tabview goes too.
  ["A [B]", "[B] A", "rebuilt"],
  ["A [C]", "[A] B C", "rebuilt"],
  ["A [B] C", "[D] B C", "rebuilt"],
  ["A [B] C", "[A] D C", "rebuilt"],
  ["a [b]", "[c] b", "rebuilt"],
]) {
  it(`tabs: ${from || "none"}, then ${to || "none"}`, () => {
    const { ui, screen, stats, goToTab, shownTab } = fresh();
    const { h, render } = ui;
    const names = list => list.replace(/[[\]]/g, "").split(" ").filter(Boolean);
    const changes = [];
    const at = list => h("tabview", { onChange: () => changes.push(list) },
      names(list).map(n => h("tab", { name: n, key: n < "a" ? n : null }, h("label", { text: "in " + n }))));
    const shown = () => {
      const tv = screen.kids[0];
      return tv.kids.map(k => k === shownTab(tv) ? `[${k.props.name}]` : k.props.name).join(" ");
    };
    const tree = render(at(from));
    const tabview = screen.kids[0], before = new Map(tabview.kids.map(k => [k.props.name, k]));
    const start = from.split(" ").findIndex(n => n[0] === "[");
    if (start > 0) goToTab(tabview, start);
    eq(shown(), from, "before");
    changes.length = 0;
    const created = stats.created;
    tree.update(at(to));
    eq(shown(), to, "after");
    eq(screen.kids[0].kids.map(k => k.kids[0].props.text), names(to).map(n => "in " + n), "what is in each");
    eq(screen.kids[0] === tabview, kept !== "rebuilt", "the same tabview");
    const same = kept === "rebuilt" ? "" : kept;
    eq(names(to).filter((n, i) => screen.kids[0].kids[i] === before.get(n)).join(" "), same, "the same tabs");
    eq(stats.created - created, 2 * (names(to).length - names(same).length) + (kept === "rebuilt" ? 1 : 0), "widgets made");
    eq(changes, [], "changes raised");
  });
}

it("a tab that a component stops rendering goes, and comes back after the others", async () => {
  const { ui, screen, dump, goToTab, shownTab } = fresh();
  const { h, render, useState } = ui;
  let show;
  function Maybe() {
    const [on, setOn] = useState(true);
    show = setOn;
    return on && h("tab", { name: "B" });
  }
  render(h("tabview", null, h("tab", { name: "A" }), h(Maybe), h("tab", { name: "C" })));
  const tabview = screen.kids[0], last = tabview.kids[2];
  goToTab(tabview, 2);
  show(false);
  await settle();
  eq(dump(), 'tabview\n  tab name="A"\n  tab name="C"\n', "without it");
  ok(shownTab(tabview) === last, "the tab shown stays");
  show(true);
  await settle();
  eq(dump(), 'tabview\n  tab name="A"\n  tab name="C"\n  tab name="B"\n', "with it again");
  ok(screen.kids[0] === tabview && shownTab(tabview) === last, "and still does");
});

it("effects run after mount and clean up on unmount", async () => {
  const { ui } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  function Child() {
    useEffect(() => {
      log.push("up");
      return () => log.push("down");
    }, []);
    return h("label", { text: "x" });
  }
  function App({ show }) {
    return h("obj", null, show && h(Child));
  }
  const tree = render(h(App, { show: true }));
  eq(log, ["up"], "after mount");
  tree.update(h(App, { show: false }));
  eq(log, ["up", "down"], "after the child went away");
});

it("an effect re-runs only when its deps change", async () => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const log = [];
  let setA, setB;
  function App() {
    const [a, sa] = useState(0);
    const [b, sb] = useState(0);
    setA = sa; setB = sb;
    useEffect(() => { log.push("a" + a); }, [a]);
    return h("label", { text: a + "/" + b });
  }
  render(h(App));
  eq(log, ["a0"]);
  setB(1);
  await settle();
  eq(log, ["a0"], "changing b left the a effect alone");
  setA(1);
  await settle();
  eq(log, ["a0", "a1"]);
});

it("useInterval stops its timer when the component goes away", async () => {
  const { ui, timers, tick } = fresh();
  const { h, render, useState, useInterval } = ui;
  let ticks = 0;
  let hide;
  function Ticker() {
    useInterval(() => { ticks++; }, 100);
    return h("label", { text: "t" });
  }
  function App() {
    const [on, setOn] = useState(true);
    hide = () => setOn(false);
    return h("obj", null, on && h(Ticker));
  }
  render(h(App));
  eq(timers.size, 1, "timers after mount");
  tick();
  eq(ticks, 1);
  hide();
  await settle();
  eq(timers.size, 0, "timers after unmount");
  tick();
  eq(ticks, 1, "the stopped timer did not fire");
});

it("useInterval calls the newest callback, not the one it started with", async () => {
  const { ui, tick } = fresh();
  const { h, render, useState, useInterval } = ui;
  const seen = [];
  let bump;
  function App() {
    const [n, setN] = useState(0);
    bump = () => setN(n + 1);
    useInterval(() => seen.push(n), 100);
    return h("label", { text: String(n) });
  }
  render(h(App));
  tick();
  bump();
  await settle();
  tick();
  eq(seen, [0, 1], "what the interval saw across a re-render");
});

it("refs point at the widget and are cleared on unmount", async () => {
  const { ui } = fresh();
  const { h, render, useRef, useState } = ui;
  let ref, hide;
  function App() {
    const [on, setOn] = useState(true);
    ref = useRef(null);
    hide = () => setOn(false);
    return h("obj", null, on && h("chart", { ref, points: 20 }));
  }
  render(h(App));
  ok(ref.current && ref.current.tag === "chart", "ref after mount");
  hide();
  await settle();
  eq(ref.current, null, "ref after unmount");
});

// One ref passed to a child and then to the child that replaces it. Whichever
// order the diff removes and adds in, the ref has to end on the widget that is
// mounted. Keys send the replacement through the keyed diff; without them the
// same trees go through the positional one.
for (const mode of ["keyed", "positional"]) {
  const key = k => (mode === "keyed" ? k : undefined);

  it(`an object ref shared across a ${mode} replacement ends on the new widget`, async () => {
    const { ui, dump } = fresh();
    const { h, render, useRef, useState } = ui;
    let ref, swap;
    function App() {
      const [swapped, setSwapped] = useState(false);
      ref = useRef(null);
      swap = () => setSwapped(true);
      return h("obj", null, swapped
        ? h("arc", { key: key("b"), ref })
        : h("label", { key: key("a"), ref, text: "t" }));
    }
    render(h(App));
    eq(ref.current && ref.current.tag, "label", "ref before the replacement");
    swap();
    await settle();
    eq(dump(), "obj\n  arc\n", "what is mounted");
    eq(ref.current && ref.current.tag, "arc", "ref after the replacement");
  });

  it(`a function ref shared across a ${mode} replacement is last called with the new widget`, async () => {
    const { ui, dump } = fresh();
    const { h, render, useState } = ui;
    const calls = [];
    const ref = w => calls.push(w ? w.tag : null);
    let swap;
    function App() {
      const [swapped, setSwapped] = useState(false);
      swap = () => setSwapped(true);
      return h("obj", null, swapped
        ? h("arc", { key: key("b"), ref })
        : h("label", { key: key("a"), ref, text: "t" }));
    }
    render(h(App));
    eq(calls, ["label"], "calls before the replacement");
    swap();
    await settle();
    eq(dump(), "obj\n  arc\n", "what is mounted");
    eq(calls, ["label", null, "arc"], "calls after the replacement");
  });
}

it("an object ref moved to an earlier sibling is not cleared by the one that gave it up", async () => {
  const { ui } = fresh();
  const { h, render, useRef, useState } = ui;
  let ref, move;
  function App() {
    const [moved, setMoved] = useState(false);
    ref = useRef(null);
    move = () => setMoved(true);
    return h("obj", null,
      h("label", { text: "first", ref: moved ? ref : undefined }),
      h("label", { text: "second", ref: moved ? undefined : ref }));
  }
  render(h(App));
  eq(ref.current && ref.current.props.text, "second", "ref before the move");
  move();
  await settle();
  eq(ref.current && ref.current.props.text, "first", "ref after the move");
});

it("an object ref taken over from a later sibling is not cleared when that sibling is removed", async () => {
  const { ui, dump } = fresh();
  const { h, render, useRef, useState } = ui;
  let ref, shrink;
  function App() {
    const [short, setShort] = useState(false);
    ref = useRef(null);
    shrink = () => setShort(true);
    return h("obj", null,
      h("label", { text: "first", ref: short ? ref : undefined }),
      !short && h("label", { text: "second", ref }));
  }
  render(h(App));
  eq(ref.current && ref.current.props.text, "second", "ref before the removal");
  shrink();
  await settle();
  eq(dump(), 'obj\n  label "first"\n', "what is mounted");
  eq(ref.current && ref.current.props.text, "first", "ref after the removal");
});

// The keyed diff deletes what is going away before it patches what stays. The
// owner must stop listing the deleted children at that point, because a sibling
// component that changes shape in the same render reorders the owner's widgets
// from inside its own diff.
it("a keyed replacement beside a component that changes shape in the same render", async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  const errors = [];
  const realError = console.error;
  console.error = (...a) => errors.push(a.join(" "));
  try {
    let flip;
    function Status({ on }) {
      return on ? h("label", { text: "on" }) : null;
    }
    function App() {
      const [on, setOn] = useState(false);
      flip = () => setOn(true);
      return h("obj", null,
        h(Status, { on }),
        on ? h("arc", { key: "b" }) : h("label", { key: "a", text: "A" }));
    }
    render(h(App));
    eq(dump(), 'obj\n  label "A"\n');
    flip();
    await settle();
    eq(errors, [], "nothing was reported");
    eq(dump(), 'obj\n  label "on"\n  arc\n');
  } finally {
    console.error = realError;
  }
});

// The same without keys, and with the replacement ahead of the component: the
// reorder from inside the component's diff has to include the new widget.
it("a positional replacement before a component that changes shape in the same render", async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  const errors = [];
  const realError = console.error;
  console.error = (...a) => errors.push(a.join(" "));
  try {
    let flip, flop;
    function Status({ on }) {
      return on ? h("label", { text: "on" }) : null;
    }
    function App() {
      const [on, setOn] = useState(false);
      flip = () => setOn(true);
      flop = () => setOn(false);
      return h("obj", null,
        on ? h("arc", null) : h("label", { text: "A" }),
        h(Status, { on }));
    }
    render(h(App));
    eq(dump(), 'obj\n  label "A"\n');
    flip();
    await settle();
    eq(errors, [], "nothing was reported");
    eq(dump(), 'obj\n  arc\n  label "on"\n');
    flop();
    await settle();
    eq(errors, [], "nothing was reported on the way back");
    eq(dump(), 'obj\n  label "A"\n', "and the owner was left in step with the screen");
  } finally {
    console.error = realError;
  }
});

it("a keyed replacement that throws does not leave the owner holding a deleted child", async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  const errors = [];
  const realError = console.error;
  console.error = (...a) => errors.push(a.join(" "));
  try {
    let go;
    function Fussy({ fail }) {
      if (fail) throw new Error("nope");
      return h("arc", null);
    }
    function App() {
      const [step, setStep] = useState(0);
      go = setStep;
      return h("obj", null, step === 0
        ? h("label", { key: "a", text: "A" })
        : h(Fussy, { key: "b", fail: step === 1 }));
    }
    render(h(App));
    go(1);
    await settle();
    eq(errors.length, 1, "the failed render was reported");
    ok(errors[0].includes("nope"), "with the component's own error");
    go(2);
    await settle();
    eq(errors.length, 1, "the next render went through");
    eq(dump(), "obj\n  arc\n", "and mounted the replacement");
  } finally {
    console.error = realError;
  }
});

it("a component that throws is reported and does not take the tree with it", async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  const errors = [];
  const realError = console.error;
  console.error = (...a) => errors.push(a.join(" "));
  try {
    let boom;
    function Bad() {
      const [fail, setFail] = useState(false);
      boom = () => setFail(true);
      if (fail) throw new Error("nope");
      return h("label", { text: "fine" });
    }
    render(h("obj", null, h(Bad)));
    boom();
    await settle();
    ok(errors.some(e => e.includes("nope")), "the failure was reported");
    eq(dump(), 'obj\n  label "fine"\n', "the widgets that did render are still there");
  } finally {
    console.error = realError;
  }
});

it("a component that sets state forever is stopped, not left spinning", async () => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const errors = [];
  const realError = console.error;
  console.error = (...a) => errors.push(a.join(" "));
  try {
    let renders = 0;
    function Runaway() {
      if (++renders > 1000) throw new Error("the guard never fired");
      const [n, setN] = useState(0);
      useEffect(() => { setN(n + 1); });
      return h("label", { text: String(n) });
    }
    render(h(Runaway));
    for (let i = 0; i < 100 && !errors.length; i++) await settle();
    ok(errors.some(e => e.includes("runaway")), "the loop was caught");
  } finally {
    console.error = realError;
  }
});

it("fragments and nested components keep declaration order", async () => {
  const { ui, dump } = fresh();
  const { h, Fragment, render, useState } = ui;
  let grow;
  function Pair({ n }) {
    return h(Fragment, null, h("label", { text: "x" + n }), h("label", { text: "y" + n }));
  }
  function App() {
    const [n, setN] = useState(0);
    grow = () => setN(1);
    return h("obj", null, h("label", { text: "head" }), h(Pair, { n }), h("label", { text: "tail" }));
  }
  render(h(App));
  eq(dump(), 'obj\n  label "head"\n  label "x0"\n  label "y0"\n  label "tail"\n');
  grow();
  await settle();
  eq(dump(), 'obj\n  label "head"\n  label "x1"\n  label "y1"\n  label "tail"\n');
});

it("unmount() takes the whole tree down", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  const tree = render(h("obj", null, h("label", { text: "a" })));
  tree.unmount();
  eq(dump(), "");
});

// ---------------------------------------------------------------- which child is which

// A tree of components that each show their name and the number they were mounted with,
// so that one that keeps its state keeps its number.
function numbered() {
  const env = fresh();
  const { h, render, useState } = env.ui;
  let mounts = 0;
  function A({ name }) {
    const [id] = useState(() => ++mounts);
    return h("label", { text: name + id });
  }
  // The same thing under another name, and so another component.
  const B = props => A(props);
  const shown = () => env.screen.kids.map(w => w.props.text).join(" ");
  return { ...env, h, A, B, shown, Fragment: env.ui.Fragment, tree: render(null) };
}

for (const nothing of [false, true, null, undefined]) {
  it(`a child that is ${nothing} holds no place, so the ones after it are matched one place off`, () => {
    const { h, A, B, tree, shown } = numbered();
    const at = on => tree.update([h(B, { name: "first" }), on ? h(A, { name: "extra" }) : nothing, h(B, { name: "last" })]);
    at(false);
    eq(shown(), "first1 last2");
    at(true);
    eq(shown(), "first1 extra3 last4", "the one after it was mounted again, the one before it was not");
    at(false);
    eq(shown(), "first1 last5", "and again when it went");
  });
}

it("a child that is 0 or an empty string is a label and holds a place", () => {
  const { h, A, B, tree, shown } = numbered();
  tree.update([0, "", h(B, { name: "last" })]);
  eq(shown(), "0  last1");
  tree.update([h(A, { name: "x" }), h(A, { name: "y" }), h(B, { name: "last" })]);
  eq(shown(), "x2 y3 last1");
});

it("a child that comes before one of its own type takes over that one's widget and state", () => {
  const { h, A, tree, shown, screen } = numbered();
  const at = on => tree.update([on && h(A, { name: "extra" }), h(A, { name: "last" })]);
  at(false);
  const was = screen.kids[0];
  at(true);
  eq(shown(), "extra1 last2");
  ok(screen.kids[0] === was, "the widget went along");
  at(false);
  eq(shown(), "last1");
});

it("a key on the child that comes and goes keeps the ones after it, keyed or not", () => {
  const { h, A, B, tree, shown } = numbered();
  const at = on => tree.update([on && h(A, { key: "extra", name: "extra" }), h(A, { name: "a" }), h(B, { name: "b" }), h(A, { key: "k", name: "k" })]);
  at(false);
  eq(shown(), "a1 b2 k3");
  at(true);
  eq(shown(), "extra4 a1 b2 k3");
  at(false);
  eq(shown(), "a1 b2 k3");
});

it("a fragment or a component holds its place whatever is inside it", () => {
  const { h, A, B, Fragment, tree, shown } = numbered();
  const Maybe = ({ on }) => on ? h(A, { name: "maybe" }) : null;
  const at = on => tree.update([h(Fragment, null, on && h(A, { name: "extra" })), h(Maybe, { on }), h(B, { name: "last" })]);
  at(false);
  eq(shown(), "last1");
  at(true);
  eq(shown(), "extra2 maybe3 last1");
  at(false);
  eq(shown(), "last1");
});

it("the entries of an array are siblings of what stands beside it, unless a fragment is around them", () => {
  const { h, A, B, Fragment, tree, shown } = numbered();
  const list = names => names.map(name => h(A, { name }));
  tree.update([list(["a"]), h(B, { name: "foot" })]);
  tree.update([list(["a", "b"]), h(B, { name: "foot" })]);
  eq(shown(), "a1 b3 foot4", "the one after the array was mounted again");
  tree.update([h(Fragment, null, list(["a"])), h(B, { name: "foot" })]);
  eq(shown(), "a5 foot6");
  tree.update([h(Fragment, null, list(["a", "b"])), h(B, { name: "foot" })]);
  eq(shown(), "a5 b7 foot6", "and with a fragment it was not");
});

it("so are the children that a wrapper passes on", () => {
  const { ui, h, A, B, tree, screen } = numbered();
  const Wrap = ({ children }) => fromJsx(ui, `<obj>{children}<B name="foot" /></obj>`, { children, B });
  const inside = () => screen.kids[0].kids.map(w => w.props.text).join(" ");
  tree.update(h(Wrap, null, h(A, { name: "a" }), h(A, { name: "b" })));
  eq(inside(), "a1 b2 foot3");
  tree.update(h(Wrap, null, h(A, { name: "a" }), h(A, { name: "b" }), h(A, { name: "c" })));
  eq(inside(), "a1 b2 c4 foot5");
});

const twice = (parent, child, key) => `[ui] ${parent} has more than one ${child} with the key "${key}"`;

it("two arrays side by side share one set of keys, and fragments around them keep them apart", () => reporting(async errors => {
  const { h, A, Fragment, tree, shown } = numbered();
  const list = names => [...names].map(name => h(A, { key: name, name }));
  tree.update([list("k"), list("k")]);
  eq([shown(), errors.splice(0)], ["k1 k2", [twice("the root", "<A>", "k")]]);
  tree.update([list(""), list("k")]);
  eq([shown(), errors], ["k1", []], "the second goes on in the place of the first");
  const apart = (a, b) => tree.update([h(Fragment, null, list(a)), h(Fragment, null, list(b))]);
  apart("k", "k");
  eq(shown(), "k3 k4");
  apart("", "k");
  eq([shown(), errors], ["k4", []], "with fragments");
}));

it("siblings with one type and one key are matched in order, and reported", () => reporting(async errors => {
  const { h, A, B, tree, stats, shown } = numbered();
  const at = names => tree.update([...names].map(name => h(A, { key: "k", name })));
  at("xyz");
  eq([shown(), errors.splice(0)], ["x1 y2 z3", [twice("the root", "<A>", "k")]], "all of them are mounted, with one report");
  const { created } = stats;
  at("xyz");
  eq([shown(), errors.splice(0)], ["x1 y2 z3", [twice("the root", "<A>", "k")]], "each stays, and the next render says so again");
  eq(stats.created, created, "widgets made by it");
  at("yz");
  eq(shown(), "y1 z2", "when one goes it is the last one's state that does");
  at("yzx");
  eq([shown(), stats.created], ["y1 z2 x4", created + 1], "and one more goes last");
  errors.length = 0;
  const two = () => tree.update([h(A, { key: "k", name: "a" }), h(B, { key: "k", name: "b" })]);
  two();
  const was = shown();
  two();
  eq([shown(), errors], [was, []], "one key on two types is two keys");
}));

it("a report of a key names the parent and the type, once for each key, from a mount and from an update", () => reporting(async errors => {
  const { ui, h, A, B, Fragment, tree } = numbered();
  const pair = (type, key = "k") => [1, 2, 3].map(() => h(type, { key, name: "n" }));
  const Both = () => [pair(A, "a"), pair(B, "a"), pair(A, "b"), "text", "text", 1, 1, h(A, { name: "none" }), h(A, { name: "none" })];
  const both = [twice("<Both>", "<A>", "a"), twice("<Both>", "<B>", "a"), twice("<Both>", "<A>", "b")];
  for (const [what, make, want] of [
    ["a component", () => h(Both), both],
    ["a tag", () => h("list", null, pair("row", 7)), [twice("<list>", "<row>", 7)]],
    ["a fragment", () => h(Fragment, null, pair("led")), [twice("<Fragment>", "<led>", "k")]],
    ["a tabview", () => h("tabview", null, pair("tab")), [twice("<tabview>", "<tab>", "k")]],
    ["no name", () => h("obj", null, pair((() => () => null)())), [twice("<obj>", "<anonymous>", "k")]],
    ["text", () => h("button", { text: "wins" }, pair("led")), []],
    ["parents apart", () => [h("obj", null, h("led", { key: "k" })), h("obj", null, h("led", { key: "k" }))], []],
  ]) {
    tree.update(null);
    for (const how of ["mounted", "updated"]) {
      tree.update(make());
      eq(errors.splice(0), want, `${what}, ${how}`);
    }
  }
  ui.render(pair("led"));
  eq(errors, [twice("the root", "<led>", "k")], "the first render()");
}));

it("tabs that share a key keep their tabview, their pages and the tab that is shown", () => reporting(async () => {
  const { ui, screen, stats, shownTab, goToTab } = fresh();
  const { h, render } = ui;
  const at = names => h("tabview", null, [...names].map(name => h("tab", { key: "k", name })));
  const tree = render(at("abc")), tabs = screen.kids[0], pages = [...tabs.kids];
  goToTab(tabs, 1);
  const { created } = stats;
  tree.update(at("abc"));
  eq([stats.created, shownTab(tabs) === pages[1]], [created, true]);
  tree.update(at("ab"));
  eq([stats.created, screen.kids[0] === tabs, tabs.kids.length, shownTab(tabs) === pages[1]], [created, true, 2, true], "without the last");
}));

// The nth child of a type and a key goes on in what was the nth of them.
it("whatever keys siblings have, each keeps the state that is its own by its place among those with its type and key", () => reporting(async errors => {
  let twins = 0;
  for (let seed = 0; seed < 300; seed++) {
    const pick = randomly(seed), { h, A, B, tree, shown, screen } = numbered();
    let old = new Map(), mounts = 0;
    for (let step = 0; step < 6; step++) {
      const now = new Map(), want = [], reports = [];
      let unkeyed = 0;
      const kids = Array.from({ length: pick(7) }, (_, i) => {
        const b = pick(2), key = pick(4) ? "k" + pick(3) : null;
        // One with no key is known by its place among those, and has to be of the same type.
        const place = key === null ? `${unkeyed++}` : `${b} ${key}`;
        const nth = now.get(place)?.length ?? 0, was = old.get(place)?.[nth];
        const id = was && was.b === b ? was.id : ++mounts;
        now.set(place, [...now.get(place) ?? [], { b, id }]);
        if (nth === 1) reports.push(twice("the root", b ? "<B>" : "<A>", key));
        want.push(`n${i}:${id}`);
        return h(b ? B : A, { key, name: `n${i}:` });
      });
      tree.update(kids);
      eq([shown(), errors.splice(0)], [want.join(" "), reports], `seed ${seed}, step ${step}`);
      eq(screen.kids.length, want.length, "widgets");
      twins += reports.length;
      old = now;
    }
  }
  ok(twins > 500, `only ${twins} keys that were there twice`);
}));

it("an .update() from a console.error that a key is reported to has the last word", () => {
  const { error } = console;
  try {
    for (const [what, wrap] of Object.entries({
      "the root": (h, kids) => kids,
      "a tag": (h, kids) => h("obj", null, kids),
      "a component": (h, kids) => h(({ kids }) => kids, { kids }),
      "a tag in a tag": (h, kids) => [h("led"), h("obj", null, h("obj", null, kids), h("led"))],
    })) for (const mounted of [false, true]) {
      const { ui, dump, stats } = fresh();
      const { h, render } = ui;
      const tag = (type, keys) => [...keys].map(key => h(type, { key }));
      const Wrap = { type: null };
      const tree = render(null);
      // One component type for both, so that the second update finds the first's.
      const around = kids => { const el = wrap(h, kids); if (typeof el.type === "function") el.type = Wrap.type ??= el.type; return el; };
      if (mounted) tree.update(around(tag("arc", "abc")));
      let calls = 0;
      console.error = () => { if (!calls++) tree.update(around(tag("bar", "xy"))); };
      tree.update(around(tag("arc", "caa")));
      const got = dump();
      const other = fresh();
      other.ui.render(wrap(other.ui.h, [..."xy"].map(key => other.ui.h("bar", { key }))));
      eq([got, calls, alive(stats)], [other.dump(), 1, alive(other.stats)], `${what}${mounted ? ", that was there" : ""}`);
    }
  } finally {
    console.error = error;
  }
});

it("a child with another key is another child, and a key does not reach across parents", () => {
  const { h, A, tree, shown, screen } = numbered();
  tree.update(h(A, { key: "a", name: "a" }));
  tree.update(h(A, { key: "b", name: "b" }));
  eq(shown(), "b2");
  const at = left => tree.update([1, 2].map(n => h("obj", null, (n === 1) === left && h(A, { key: "k", name: "k" }))));
  const inside = () => screen.kids.map(o => o.kids.map(w => w.props.text));
  at(true);
  eq(inside(), [["k3"], []]);
  at(false);
  eq(inside(), [[], ["k4"]]);
});

it("screens of one type go on in the same widgets, and a component or a key for each keeps them apart", () => {
  const body = { color: "#400000" };
  for (const [how, shared] of [["bare", true], ["one component", true], ["components", false], ["keys", false]]) {
    const { ui, screen, change } = fresh();
    const { h, render } = ui;
    const Home = () => h("obj", body, h("textarea", null));
    const Setup = () => h("obj", null, h("textarea", null));
    const Page = props => h("obj", props, h("textarea", null));
    const make = {
      bare: [Home, Setup],
      "one component": [() => h(Page, body), () => h(Page)],
      components: [() => h(Home), () => h(Setup)],
      keys: [() => h("obj", { key: "home", ...body }, h("textarea", null)), () => h("obj", { key: "setup" }, h("textarea", null))],
    }[how];
    const at = n => [n === 0 && make[0](), n === 1 && make[1]()];
    const tree = render(at(0));
    const was = screen.kids[0];
    change(was.kids[0], "typed");
    tree.update(at(1));
    const now = screen.kids[0];
    eq([now === was, now.props.color === body.color, now.kids[0].value()], shared ? [true, true, "typed"] : [false, false, ""], how);
  }
});

// ---------------------------------------------------------------- key, ref and spread

// What JSX makes with the runtime and `scope` in reach, as in a built app.
function fromJsx(ui, code, scope = {}) {
  const names = { ...ui, ...scope };
  return new Function(...Object.keys(names), "return " + transformJsx(code))(...Object.values(names));
}

it("a component finds key and ref in its props, and a ref on it is not given anything by the runtime", () => {
  const { ui, screen } = fresh();
  const calls = [], ref = w => calls.push(w), box = { current: "untouched" };
  let got;
  const Deaf = props => { got = props; return ui.h("label", { text: "t" }); };
  const tree = ui.render(fromJsx(ui, `[<Deaf key="k" ref={ref} />, <Deaf key="l" ref={box} />]`, { Deaf, ref, box }));
  ok(got.key === "l" && got.ref === box, "both are props");
  tree.update(null);
  eq([calls, box.current, screen.kids.length], [[], "untouched", 0], "the refs");
});

it("a component that spreads its props onto a tag passes the ref, the handlers and the children on", () => {
  const { ui, screen, dump, fire } = fresh();
  const ref = { current: null }, heard = [];
  const Fancy = props => fromJsx(ui, `<button w={90} {...props} h={40} />`, { props });
  const tree = ui.render(fromJsx(ui, `<Fancy key="k" ref={ref} w={50} h={10} onClick={() => heard.push("click")}>Go</Fancy>`, { Fancy, ref, heard }));
  const w = screen.kids[0];
  eq(dump(), 'button "Go"\n');
  ok(ref.current === w, "the ref has the button");
  eq([w.props.w, w.props.h], [50, 40], "the later of two props wins");
  fire(w, "click");
  eq(heard, ["click"]);
  tree.update(null);
  eq(ref.current, null, "the ref afterwards");
});

it("children between the tags win over children in a spread", () => {
  const { ui, dump } = fresh();
  const props = { children: "spread" };
  ui.render(fromJsx(ui, `[<button {...props} />, <button {...props}>written</button>]`, { props }));
  eq(dump(), 'button "spread"\nbutton "written"\n');
});

it("a key in a spread counts, so spreading one onto two siblings of a type gives them the same", () => reporting(async errors => {
  const { h, A, ui, tree, shown } = numbered();
  const one = (id, name) => fromJsx(ui, `<A {...{ key: id, name }} />`, { A, id, name });
  tree.update([one("a", "a"), one("b", "b")]);
  tree.update([one("b", "b"), one("a", "a")]);
  eq(shown(), "b2 a1", "the two changed places");
  const Twice = props => fromJsx(ui, `<><A {...props} name="x" /><A {...props} name="y" /></>`, { A, props });
  eq(errors, []);
  tree.update(h(Twice, { key: "k" }));
  eq([shown(), errors], ["x3 y4", [twice("<Fragment>", "<A>", "k")]]);
}));

it("a function ref is called before the children of its widget are made, and an effect runs after", () => {
  const { ui } = fresh();
  const { h, render, useEffect, useRef } = ui;
  const log = [];
  function App() {
    const later = useRef(null), box = useRef(null);
    useEffect(() => { log.push("effect " + box.current.kids.length + " " + later.current.tag); });
    return [h("obj", { ref: w => { if (w) { box.current = w; log.push("ref " + w.kids.length + " " + later.current); } } }, h("led", null)),
            h("arc", { ref: later })];
  }
  render(h(App));
  eq(log, ["ref 0 null", "effect 1 arc"]);
});

it("what a function ref returns is not a cleanup: it is called with null instead", () => {
  const { ui } = fresh();
  const { h, render } = ui;
  const log = [];
  const tree = render(h("label", { ref: w => { log.push(w ? "widget" : w); return () => log.push("returned"); } }));
  tree.update(null);
  eq(log, ["widget", null]);
});

it("a function ref written inline is called with null and with the widget again by every render", () => {
  const { ui } = fresh();
  const { h, render } = ui;
  const log = [];
  const at = () => h("label", { ref: w => log.push(w ? "widget" : null) });
  const tree = render(at());
  tree.update(at());
  eq(log, ["widget", null, "widget"]);
});

// ---------------------------------------------------------------- text and children

// Everything a widget can be given as children, and what each kind of tag makes
// of it: `text` is what a tag that takes text shows, `kids` the child widgets
// it holds. Any other tag shows no text and holds `kids`, or `plain` where that
// is different. The tests below go from each of these to each of the others.
const CHILDREN = {
  "no children": () => ({ args: [], text: "", kids: [] }),
  "null and false": () => ({ args: [null, false], text: "", kids: [] }),
  "an empty string": () => ({ args: [""], text: "", kids: [], plain: ['label ""'] }),
  "text": () => ({ args: ["hi"], text: "hi", kids: [], plain: ['label "hi"'] }),
  "a number": () => ({ args: [0], text: "0", kids: [], plain: ['label "0"'] }),
  "several pieces of text": () => ({ args: ["a", 7], text: "a7", kids: [],
                                     plain: ['label "a"', 'label "7"'] }),
  "one label": ({ h }) => ({ args: [h("label", { text: "in" })], text: "", kids: ['label "in"'] }),
  "a keyed element": ({ h }) => ({ args: [h("led", { key: "k" })], text: "", kids: ["led"] }),
  "several elements": ({ h }) => ({ args: [h("arc", null), h("label", { text: "in" })], text: "",
                                    kids: ["arc", 'label "in"'] }),
  "text and an element": ({ h }) => ({ args: ["hi", h("arc", null)], text: "",
                                       kids: ['label "hi"', "arc"] }),
  "a component of an element": (ui, { Arc }) => ({ args: [ui.h(Arc)], text: "", kids: ["arc"] }),
  "a component of text": (ui, { Text }) => ({ args: [ui.h(Text)], text: "", kids: ['label "said"'] }),
  "a component of null": (ui, { Nothing }) => ({ args: [ui.h(Nothing)], text: "", kids: [] }),
};

const TEXT_TAGS = ["label", "button", "checkbox", "row"];

// A host widget whose children are whatever go() was last given.
function hostOf(tag, first) {
  const env = fresh();
  const { h, render, useState } = env.ui;
  const parts = { Arc: () => h("arc", null), Text: () => "said", Nothing: () => null };
  const spec = name => CHILDREN[name](env.ui, parts);
  let set;
  function App() {
    const [name, setName] = useState(first);
    set = setName;
    const w = h(tag, null, ...spec(name).args);
    return tag === "row" ? h("list", null, w) : w;
  }
  render(h(App));
  const top = env.screen.kids[0];
  const w = tag === "row" ? top.kids[0] : top;
  return {
    go: async name => { set(name); await settle(); },
    // What the panel would show: the widget's own text, which for a button or
    // row is in the label the C layer made, and then the widgets inside.
    check: (name, when) => {
      const s = spec(name), takesText = TEXT_TAGS.includes(tag);
      const caption = w.kids.find(k => k.synthetic);
      const shown = tag === "button" || tag === "row"
        ? (caption ? caption.props.text : "") : (w.props.text ?? "");
      ok(!w.dead, when + ": the widget itself is kept");
      eq(shown, takesText ? s.text : "", when + ": its text");
      eq(env.dump(w).split("\n").slice(0, -1), takesText ? s.kids : s.plain || s.kids, when + ": its child widgets");
      if (tag === "row" && s.kids.length) eq(caption, undefined, when + ": no caption that takes the columns' room");
      // A list makes a row's label before the row can be given anything else.
      if (tag !== "row" && caption)
        eq(w.kids.indexOf(caption), w.kids.length - 1, when + ": the label it grew comes last");
    },
  };
}

for (const tag of [...TEXT_TAGS, "obj"]) {
  for (const from in CHILDREN) {
    it(`<${tag}> goes from ${from} to anything and back`, async () => {
      for (const to in CHILDREN) {
        const host = hostOf(tag, from);
        host.check(from, "mounted with " + from);
        for (const name of [to, from, to]) {
          await host.go(name);
          host.check(name, `${from} and ${to}, now ${name}`);
        }
      }
    });
  }
}

it("the text prop wins over element children, at mount and afterwards", async () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  const at = text => h("button", { text }, h("arc", null));
  const tree = render(at("Save"));
  eq(dump(), 'button "Save"\n', "mounted with both");
  tree.update(at(undefined));
  eq(dump(), 'button ""\n  arc\n', "the prop went away");
  tree.update(at("Save"));
  eq(dump(), 'button "Save"\n', "and came back");
});

it("children that give way to text are let go once, and mounted afresh afterwards", async () => {
  const { ui, dump, stats } = fresh();
  const { h, render, useState, useEffect } = ui;
  const log = [], ref = { current: null };
  let show, poke;
  function Inner() {
    const [n, setN] = useState(0);
    poke = () => setN(n + 1);
    useEffect(() => { log.push("up"); return () => log.push("down"); }, []);
    return h("label", { text: "in " + n, ref });
  }
  function App() {
    const [text, setText] = useState(null);
    show = setText;
    return h("button", null, text === null ? h(Inner) : text);
  }
  render(h(App));
  poke();
  await settle();
  eq(dump(), 'button\n  label "in 1"\n');
  const stale = poke, deleted = stats.deleted;

  show("a");
  await settle();
  show("b");
  await settle();
  eq(log, ["up", "down"], "effects after the switch to text");
  eq(ref.current, null, "the ref was cleared");
  eq(stats.deleted - deleted, 1, "widgets deleted");
  stale();
  await settle();
  eq(dump(), 'button "b"\n', "a late state write does not bring it back");

  show(null);
  await settle();
  eq(dump(), 'button ""\n  label "in 0"\n', "mounted again, from its first state");
  eq(log, ["up", "down", "up"], "effects after the switch back");
  ok(ref.current && !ref.current.dead, "the ref has the new widget");
});

it("a ref passed between a widget and its child follows the switch to text and back", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const ref = { current: null };
  const inside = () => h("button", null, h("label", { text: "in", ref }));
  const tree = render(inside());
  tree.update(h("button", { ref }, "hi"));
  ok(ref.current === screen.kids[0], "the button has it");
  tree.update(inside());
  eq(ref.current.props.text, "in", "and then the label inside");
});

it("a child that throws as it replaces text leaves the widget empty until it mounts", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  let go;
  function Bad({ fail }) { if (fail) throw new Error("nope"); return h("arc", null); }
  function App() {
    const [step, setStep] = useState("text");
    go = setStep;
    return h("button", null, step === "text" ? "hi" : h(Bad, { fail: step === "bad" }));
  }
  render(h(App));
  for (const [step, expected] of [["bad", 'button ""\n'], ["good", 'button ""\n  arc\n'],
                                  ["text", 'button "hi"\n'], ["bad", 'button ""\n'],
                                  ["text", 'button "hi"\n']]) {
    go(step);
    await settle();
    eq(dump(), expected, "after " + step);
  }
  eq(errors.length, 2, "one report for each throw");
}));

it("children whose cleanup throws still give way to text", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  function Bad() {
    useEffect(() => () => { throw new Error("nope"); }, []);
    return h("arc", null);
  }
  const tree = render(h("button", null, h(Bad), h("led", null)));
  tree.update(h("button", null, "hi"));
  eq(dump(), 'button "hi"\n');
  eq(errors.length, 1, "the cleanup was reported");
}));

it("a .set() that throws on the way to text is sent again", () => {
  const { ui, dump, screen } = fresh();
  const { h, render } = ui;
  const tree = render(h("button", null, h("arc", null)));
  const w = screen.kids[0], set = w.set;
  w.set = () => { throw new Error("nope"); };
  let threw = false;
  try { tree.update(h("button", null, "hi")); } catch { threw = true; }
  ok(threw, "update() threw");
  eq(dump(), "button\n", "the child has gone");
  w.set = set;
  tree.update(h("button", null, "hi"));
  eq(dump(), 'button "hi"\n');
});

// ---------------------------------------------------------------- what is text

// What a prop holding text shows for every kind of value. null is no text.
const TEXTS = {
  "undefined": [undefined, null], "null": [null, null], "false": [false, null], "true": [true, null],
  "0": [0, "0"], "NaN": [NaN, "NaN"], "a number": [-1.5, "-1.5"],
  "an empty string": ["", ""], "a string": ["hi", "hi"], "another string": ["ho", "ho"],
  "an array": [["a", null, 1], "a,,1"], "an empty array": [[], ""],
  "an object": [{ toString: () => "obj" }, "obj"],
};

// The text a widget shows. A button or a row shows it in the label the C layer made.
const captionOf = w => w.tag === "button" || w.tag === "row"
  ? (w.kids.find(k => k.synthetic)?.props.text ?? "") : (w.props.text ?? "");

for (const tag of TEXT_TAGS) {
  it(`<${tag}> shows the same for a text prop at mount, after an update and before one`, () => {
    for (const from in TEXTS) {
      for (const to in TEXTS) {
        const { ui, screen, stats } = fresh();
        const { h, render } = ui;
        const at = name => tag === "row" ? h("list", null, h(tag, { text: TEXTS[name][0] }))
                                         : h(tag, { text: TEXTS[name][0] });
        const tree = render(at(from));
        const w = tag === "row" ? screen.kids[0].kids[0] : screen.kids[0];
        for (const name of [from, to, from]) {
          const sets = stats.sets;
          tree.update(at(name));
          eq(captionOf(w), TEXTS[name][1] ?? "", `${from} and ${to}, now ${name}`);
          tree.update(at(name));
          ok(stats.sets - sets <= 1, `${name}, the same again, is not written again`);
        }
      }
    }
  });
}

it("a text prop that is no text leaves the children in charge, and any other wins", () => {
  for (const tag of ["label", "button", "checkbox"]) {
    for (const name in TEXTS) {
      const [value, text] = TEXTS[name];
      const { ui, screen, dump } = fresh();
      const { h, render } = ui;
      const said = () => h(tag, { text: value }, "said");
      const tree = render(said());
      eq(captionOf(screen.kids[0]), text ?? "said", `${tag}, ${name} over text, mounted`);
      tree.update(h(tag, { text: "x" }, h("arc", null)));
      eq(dump(screen.kids[0]), "", `${tag}, a string over an element`);
      tree.update(h(tag, { text: value }, h("arc", null)));
      eq(dump(screen.kids[0]), text === null ? "arc\n" : "", `${tag}, ${name} over an element`);
      eq(captionOf(screen.kids[0]), text ?? "", `${tag}, ${name} over an element, its text`);
      tree.update(said());
      eq(captionOf(screen.kids[0]), text ?? "said", `${tag}, ${name} over text, updated`);
    }
  }
});

it("a button that is given no text makes no label for it", () => {
  for (const name in TEXTS) {
    const { ui, screen } = fresh();
    ui.render(ui.h("button", { text: TEXTS[name][0] }));
    eq(screen.kids[0].kids.length, TEXTS[name][1] === null ? 0 : 1, name);
  }
});

it("a placeholder follows the same table, and goes away with its prop", () => {
  for (const from in TEXTS) {
    for (const to in TEXTS) {
      const { ui, screen, patches } = fresh();
      const { h, render } = ui;
      const at = name => h("textarea", { placeholder: TEXTS[name][0] });
      const tree = render(at(from));
      const w = screen.kids[0];
      const shown = () => w.props.placeholder ?? "";
      eq(shown(), TEXTS[from][1] ?? "", `mounted with ${from}`);
      tree.update(at(to));
      eq(shown(), TEXTS[to][1] ?? "", `${from}, then ${to}`);
      eq(patches.length, TEXTS[from][1] === TEXTS[to][1] ? 0 : 1, `${from}, then ${to}: writes`);
      tree.update(h("textarea", null));
      eq(shown(), "", `${to}, then no prop`);
    }
  }
});

it("an option that is no text is an empty row, and the ones after it keep their numbers", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const names = Object.keys(TEXTS);
  const all = names.map(n => TEXTS[n][0]);
  const rows = names.map(n => TEXTS[n][1] ?? "");
  const pickers = options => [h("roller", { options }), h("dropdown", { options })];
  const check = (expected, when) => {
    for (const w of screen.kids) eq(w.rows, expected, `${w.tag}, ${when}`);
  };
  const tree = render(pickers(all));
  check(rows, "mounted");
  tree.update(pickers(["a", , "c"]));
  check(["a", "", "c"], "a hole");
  tree.update(pickers(all));
  check(rows, "updated");
  tree.update(pickers("one\ntwo"));
  check(["one", "two"], "one string");
  tree.update(pickers(null));
  check(["one", "two"], "no options leaves the ones there are");
});

it("a tab's name follows the same table, and only another text makes the tab again", () => {
  for (const from in TEXTS) {
    for (const to in TEXTS) {
      const { ui, screen } = fresh();
      const { h, render } = ui;
      const at = name => h("tabview", null, h("tab", { name: TEXTS[name][0] }));
      const tree = render(at(from));
      const before = screen.kids[0].kids[0];
      eq(before.props.name, TEXTS[from][1] ?? "", `mounted with ${from}`);
      tree.update(at(to));
      eq(screen.kids[0].kids[0].props.name, TEXTS[to][1] ?? "", `${from}, then ${to}`);
      eq(screen.kids[0].kids[0] === before, (TEXTS[from][1] ?? "") === (TEXTS[to][1] ?? ""), `${from}, then ${to}: kept`);
    }
  }
});

it("a tab that a component renders is made again only for another text", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const Page = ({ name }) => h("tab", { name });
  const at = name => h("tabview", null, h(Page, { name }));
  const tree = render(at(null));
  const page = () => screen.kids[0].kids[0];
  const first = page();
  tree.update(at(false));
  ok(page() === first, "null, then false");
  tree.update(at(0));
  ok(page() !== first, "then 0");
  eq(page().props.name, "0");
});

it("a prop that is not text reaches the widget as it was given", () => {
  const { ui, screen, patches } = fresh();
  const { h, render } = ui;
  const tree = render(h("slider", { range: [0, 50], hidden: false }));
  const w = screen.kids[0];
  eq([w.props.range, w.props.hidden], [[0, 50], false], "mounted");
  tree.update(h("slider", { range: [0, 80], hidden: true }));
  eq([w.props.range, w.props.hidden], [[0, 80], true], "updated");
  render(h("list", null, h("row", { text: "a" })));
  eq(patches.length, 1, "and a row given only text needs no .set() at mount");
});

it("a textarea shows nothing for a value of null, and is nobody's but the person's", async () => {
  for (const none of [null, undefined]) {
    const { ui, screen, change } = fresh();
    const { h, render } = ui;
    const at = value => h("textarea", { value, text: none });
    const tree = render(at(none));
    const w = screen.kids[0];
    eq(w.value(), "", "mounted");
    change(w, "typed");
    await settle();
    eq(w.value(), "typed", "not put back");
    tree.update(at("a"));
    eq(w.value(), "a", "a value applies");
    tree.update(at(none));
    eq(w.value(), "a", "and stays when it goes");
    change(w, "ab");
    await settle();
    eq(w.value(), "ab", "but no longer holds");
  }
});

// ---------------------------------------------------------------- throwing

// A render that throws has to leave a tree the next one can work from. Each
// case below checks the widgets, because "it did not throw" is also true of a
// tree with a deleted child in it or an extra one beside it.

// Runs fn with console.error collected instead of printed.
async function reporting(fn) {
  const errors = [];
  const realError = console.error;
  console.error = (...a) => errors.push(a.join(" "));
  try { await fn(errors); } finally { console.error = realError; }
}

const alive = stats => stats.created - stats.deleted;

// Everything that can throw while a replacement mounts. `arm` makes it throw
// and returns the undo; Next is what gets mounted, and ends as an arc.
const MOUNT_FAILURES = {
  "a render function": ({ h }) => {
    let boom = false;
    return {
      arm: () => { boom = true; return () => { boom = false; }; },
      Next: () => { if (boom) throw new Error("nope"); return h("arc", null); },
    };
  },
  "a component part way through its children": ({ h }) => {
    let boom = false;
    function Bad() { if (boom) throw new Error("nope"); return null; }
    return {
      arm: () => { boom = true; return () => { boom = false; }; },
      Next: () => [h("arc", null), h(Bad)],
    };
  },
  "a maker": ({ h }, lv) => {
    const real = lv.arc;
    return {
      arm: () => { lv.arc = () => { throw new Error("nope"); }; return () => { lv.arc = real; }; },
      Next: () => h("arc", null),
    };
  },
  "a widget that already exists": ({ h }, lv) => {
    const real = lv.arc;
    return {
      arm: () => {
        lv.arc = (...a) => {
          const w = real(...a);
          w.on = () => { throw new Error("nope"); };
          return w;
        };
        return () => { lv.arc = real; };
      },
      Next: () => h("arc", { onClick() {} }),
    };
  },
};

for (const mode of ["keyed", "positional"]) {
  const key = k => (mode === "keyed" ? k : undefined);

  for (const cause in MOUNT_FAILURES) {
    it(`a ${mode} replacement that throws from ${cause} leaves an empty slot, then mounts`, () => reporting(async errors => {
      const { ui, lv, dump, stats } = fresh();
      const { h, render, useState, useEffect } = ui;
      const { arm, Next } = MOUNT_FAILURES[cause](ui, lv);
      const log = [];
      const ref = w => log.push(w ? "ref" : "ref null");
      let go;
      function Old() {
        useEffect(() => () => log.push("cleanup"), []);
        return h("label", { text: "A", ref });
      }
      function App() {
        const [n, setN] = useState(0);
        go = setN;
        return h("obj", null,
          n === 0 ? h(Old, { key: key("a") }) : h(Next, { key: key("b") }),
          h("label", { text: "n=" + n }));
      }
      render(h(App));
      const before = alive(stats);

      const disarm = arm();
      for (const n of [1, 2]) {
        go(n);
        await settle();
        eq(errors.length, n, "reports after render " + n);
        ok(errors[n - 1].includes("nope"), "the report is the component's own error");
        eq(dump(), 'obj\n  label "n=0"\n', "the slot is empty and its sibling is untouched");
        eq(alive(stats), before - 1, "widgets alive after render " + n);
      }
      eq(log, ["ref", "cleanup", "ref null"], "the old child was let go once");

      disarm();
      for (const n of [3, 4]) {
        go(n);
        await settle();
        eq(errors.length, 2, "nothing more was reported");
        eq(dump(), `obj\n  arc\n  label "n=${n}"\n`);
        eq(alive(stats), before, "widgets alive after recovering");
      }
      eq(log.length, 3, "and it was not let go again");
    }));
  }

  it(`a ${mode} replacement whose mount effect throws stays mounted`, () => reporting(async errors => {
    const { ui, dump, stats } = fresh();
    const { h, render, useState, useEffect } = ui;
    let go;
    function Next({ n }) {
      useEffect(() => { throw new Error("nope"); }, []);
      return h("label", { text: "next " + n });
    }
    function App() {
      const [n, setN] = useState(0);
      go = setN;
      return h("obj", null, n === 0
        ? h("arc", { key: key("a") })
        : h(Next, { key: key("b"), n }));
    }
    render(h(App));
    const before = alive(stats);
    for (const n of [1, 2]) {
      go(n);
      await settle();
      eq(errors.length, 1, "the effect was reported once");
      eq(dump(), `obj\n  label "next ${n}"\n`);
      eq(alive(stats), before, "widgets alive");
    }
  }));

  it(`a throw among several ${mode} replacements keeps the ones before it and the children after it`, () => reporting(async errors => {
    const { ui, screen, dump, stats } = fresh();
    const { h, render, useState } = ui;
    let go, bumpTail;
    function Fussy({ fail }) {
      if (fail) throw new Error("nope");
      return h("label", { text: "c2" });
    }
    function Tail() {
      const [n, setN] = useState(0);
      bumpTail = () => setN(n + 1);
      return h("label", { text: "tail " + n });
    }
    function App() {
      const [step, setStep] = useState(0);
      go = setStep;
      const kids = step === 0
        ? ["a", "b", "c", "d"].map(k => h("arc", { key: key(k) }))
        : [h("label", { key: key("a2"), text: "a2" }), h("label", { key: key("b2"), text: "b2" }),
           h(Fussy, { key: key("c2"), fail: step === 1 }), h("label", { key: key("d2"), text: "d2" })];
      return h("obj", null, ...kids, h(Tail));
    }
    render(h(App));
    const before = alive(stats);
    bumpTail();
    await settle();

    go(1);
    await settle();
    eq(errors.length, 1, "the failure was reported");
    eq(dump(), 'obj\n  label "a2"\n  label "b2"\n  label "tail 1"\n',
       "what is on screen, in declaration order");
    eq(alive(stats), before - 2, "widgets alive after the throw");
    const [a2, b2, tail] = screen.kids[0].kids;

    go(2);
    await settle();
    eq(errors.length, 1, "nothing more was reported");
    eq(dump(), 'obj\n  label "a2"\n  label "b2"\n  label "c2"\n  label "d2"\n  label "tail 1"\n');
    eq(alive(stats), before, "widgets alive after recovering");
    const kids = screen.kids[0].kids;
    ok(kids[0] === a2 && kids[1] === b2, "the ones mounted before the throw were kept");
    ok(kids[4] === tail, "and so was the child after it, with its state");
  }));
}

it("a mount that throws part way takes down what it had made", () => reporting(async errors => {
  const { ui, dump, stats, timers } = fresh();
  const { h, render, useState, useEffect, useInterval } = ui;
  const log = [];
  const ref = { current: null };
  let go, poke;
  function Inner() {
    const [n, setN] = useState(0);
    poke = () => setN(n + 1);
    useInterval(() => {}, 100);
    useEffect(() => { log.push("up"); return () => log.push("down"); }, []);
    return h("label", { text: "inner " + n, ref });
  }
  function Bad() { throw new Error("nope"); }
  function App() {
    const [on, setOn] = useState(false);
    go = setOn;
    return h("obj", null, on && h("obj", null, h(Inner), h("obj", null, h(Bad))));
  }
  render(h(App));
  go(true);
  await settle();
  eq(errors.length, 1, "one report");
  eq(dump(), "obj\n", "nothing of it is on screen");
  eq(alive(stats), 1, "widgets alive");
  eq(ref.current, null, "the ref was cleared");
  eq(log, [], "effects of a mount that did not finish");
  eq(timers.size, 0, "timers");
  poke();
  await settle();
  eq(dump(), "obj\n", "a late state write does not bring it back");
}));

for (const [tag, child] of [["roller", "an element"], ["textarea", "text"], ["tabview", "an element"]]) {
  it(`${child} inside a <${tag}> is reported and leaves the ${tag} as it was`, () => reporting(async errors => {
    const { ui, screen, dump, stats } = fresh();
    const { h, render, useState } = ui;
    let show;
    function App() {
      const [on, setOn] = useState(false);
      show = setOn;
      return h("obj", null,
        h(tag, { w: 80 }, tag === "tabview" && h("tab", { name: "a" }), on && (child === "text" ? "hi" : h("led"))),
        h("label", { text: "on " + on }));
    }
    render(h(App));
    const before = dump(), widget = screen.kids[0].kids[0];
    show(true);
    await settle();
    eq(errors, [`[ui] <App> failed to render: TypeError: an lv.${tag} cannot have other widgets inside it`], "reported");
    eq(dump(), before, "what is on screen");
    const n = alive(stats);
    show(false);
    await settle();
    eq(errors.length, 1, "taking it out again renders");
    eq(dump(), before, "and changes nothing");
    eq([screen.kids[0].kids[0] === widget, alive(stats)], [true, n], "the same widget");
  }));
}

it("a first render with a child inside a <roller> throws and leaves nothing", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  let said = null;
  try { render([h("label", { text: "a" }), h("roller", null, h("label", { key: "b", text: "b" }))]); } catch (e) { said = e; }
  ok(said instanceof TypeError && said.message === "an lv.roller cannot have other widgets inside it", `threw ${said}`);
  eq(dump(), "", "what is on screen");
});

it("a list row that throws after the list made it is deleted, and its ref never called", () => reporting(async errors => {
  const { ui, screen, dump } = fresh();
  const { h, render, useState } = ui;
  const calls = [];
  const ref = w => calls.push(w ? w.tag : null);
  let go;
  function App() {
    const [n, setN] = useState(0);
    go = setN;
    return h("list", null, n > 0 && h("row", { text: "r", color: "#fff", ref }));
  }
  render(h(App));
  const list = screen.kids[0], add = list.add;
  list.add = text => {
    const w = add(text);
    w.set = () => { throw new Error("nope"); };
    return w;
  };
  go(1);
  await settle();
  eq(errors.length, 1, "one report");
  eq(dump(), "list\n");
  eq(calls, [], "ref calls for a widget it was never given");
  list.add = add;
  go(2);
  await settle();
  eq(dump(), 'list\n  row "r"\n');
  eq(calls, ["row"], "ref calls after recovering");
}));

it("a sibling that throws while updating leaves the widgets in declaration order", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  let go;
  function Fussy({ n }) {
    if (n === 1) throw new Error("nope");
    return h("label", { text: "fussy " + n });
  }
  function App() {
    const [n, setN] = useState(0);
    go = setN;
    return h("obj", null, n === 0 ? h("label", { text: "A" }) : h("arc", null), h(Fussy, { n }));
  }
  render(h(App));
  go(1);
  await settle();
  eq(errors.length, 1, "one report");
  eq(dump(), 'obj\n  arc\n  label "fussy 0"\n', "the new arc is first, and Fussy keeps its last render");
  go(2);
  await settle();
  eq(dump(), 'obj\n  arc\n  label "fussy 2"\n');
}));

it("an effect asked for by a render that threw runs after the one that succeeds", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const log = [];
  let go;
  function App() {
    const [n, setN] = useState(0);
    go = setN;
    // 0, then 1 in a render that throws, then 1 again, then 2 in one that
    // throws, then back to 1.
    const dep = [0, 1, 1, 2, 1][n];
    useEffect(() => { log.push(`up ${dep} from ${n}`); return () => log.push("down " + dep); }, [dep]);
    if (n === 1 || n === 3) throw new Error("nope");
    return h("label", { text: String(n) });
  }
  render(h(App));
  for (const n of [1, 2, 3, 4]) { go(n); await settle(); }
  eq(errors.length, 2, "two reports");
  eq(log, ["up 0 from 0", "down 0", "up 1 from 2"], "effects");
}));

it("a render that throws keeps the effects an earlier render is still waiting to run", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const log = [];
  let goParent, goChild;
  // Parent and child are both dirty in one flush, the child first, so the child
  // renders by itself and then again from the parent before any effect runs.
  function Child({ fail }) {
    const [n, setN] = useState(0);
    goChild = setN;
    useEffect(() => { log.push("effect " + n); }, [n]);
    if (fail) throw new Error("nope");
    return h("label", { text: String(n) });
  }
  function App() {
    const [fail, setFail] = useState(false);
    goParent = setFail;
    return h(Child, { fail });
  }
  render(h(App));
  goChild(1);
  goParent(true);
  await settle();
  eq(errors.length, 1, "one report");
  eq(log, ["effect 0", "effect 1"], "effects");
}));

it("an interval keeps up with state through renders that throw", () => reporting(async errors => {
  const { ui, dump, tick } = fresh();
  const { h, render, useState, useInterval } = ui;
  function Fussy({ n }) {
    if (n === 1 || n === 2) throw new Error("nope");
    return h("label", { text: "n=" + n });
  }
  function App() {
    const [n, setN] = useState(0);
    // Reads n from its own render: the one from render 0 would write 1 for ever.
    useInterval(() => setN(n + 1), 100);
    return h(Fussy, { n });
  }
  render(h(App));
  for (let i = 0; i < 3; i++) { tick(); await settle(); }
  eq(errors.length, 2, "two reports");
  eq(dump(), 'label "n=3"\n', "the component got past the values it throws on");
}));

it("a cleanup that takes the tree down does not take its own component down twice", () => reporting(async errors => {
  const { ui, dump, stats } = fresh();
  const { h, render, useEffect } = ui;
  let downs = 0;
  let tree;
  function Old() {
    useEffect(() => () => { downs++; tree.unmount(); }, []);
    return h("label", { text: "old" });
  }
  tree = render(h(Old));
  tree.update(h("arc", null));
  eq(downs, 1, "times the cleanup ran");
  eq(errors, [], "reports");
  eq([dump(), alive(stats)], ["", 0], "the update does not mount its replacement");
}));

it("a function ref hears about its widget while the widget is still there, and the old ref before the new", () => {
  const { ui } = fresh();
  const { h, render } = ui;
  const calls = [];
  const named = name => {
    let held;
    return w => {
      calls.push(name + (w ? " set" : held.dead ? " cleared late" : " cleared"));
      held = w;
    };
  };
  const a = named("a"), b = named("b");
  const tree = render(h("label", { text: "t", ref: a }));
  tree.update(h("label", { text: "t", ref: b }));
  tree.update(null);
  eq(calls, ["a set", "a cleared", "b set", "b cleared"], "ref calls");
});

it("a widget from a maker is created with its props and not sent them again", () => {
  const { ui, patches } = fresh();
  const { h, render } = ui;
  render(h("obj", { w: 100 }, h("label", { text: "t", color: "#fff" })));
  eq(patches, [], ".set() calls after creation");
});

it("a ref that stays the same is not called again by a re-render", async () => {
  const { ui } = fresh();
  const { h, render } = ui;
  const calls = [];
  const ref = w => calls.push(w ? w.tag : null);
  const tree = render(h("label", { text: "a", ref }));
  tree.update(h("label", { text: "b", ref }));
  eq(calls, ["label"], "ref calls");
});

it("a .set() that throws is sent again by the next render", () => reporting(async errors => {
  const { ui, screen } = fresh();
  const { h, render, useState } = ui;
  const refs = [{ current: null }, { current: null }];
  let go;
  function App() {
    const [n, setN] = useState(0);
    go = setN;
    return h("label", { text: "t", color: n ? "#fff" : "#000", ref: refs[n ? 1 : 0] });
  }
  render(h(App));
  const w = screen.kids[0], set = w.set;
  w.set = () => { throw new Error("nope"); };
  go(1);
  await settle();
  eq(errors.length, 1, "one report");
  ok(refs[0].current === w && refs[1].current === null, "the ref stays where it was");
  w.set = set;
  go(2);
  await settle();
  eq(w.props.color, "#fff", "the prop the failed render asked for");
  ok(refs[0].current === null && refs[1].current === w, "and the ref has moved");
}));

it("an event whose .on() throws is registered by the next render", () => reporting(async errors => {
  const { ui, screen, fire } = fresh();
  const { h, render, useState } = ui;
  const seen = [];
  let go;
  function App() {
    const [n, setN] = useState(0);
    go = setN;
    return h("button", n ? { text: "go", onClick: () => seen.push(n) } : { text: "go" });
  }
  render(h(App));
  const w = screen.kids[0], on = w.on;
  w.on = () => { throw new Error("nope"); };
  go(1);
  await settle();
  eq(errors.length, 1, "one report");
  w.on = on;
  go(2);
  await settle();
  fire(w, "click");
  eq(seen, [2], "clicks that reached the handler");
}));

it("removing a child whose widget the app already deleted is reported once", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState, useRef } = ui;
  let go, box;
  function App() {
    const [n, setN] = useState(0);
    go = setN;
    box = useRef(null);
    return h("obj", { ref: box }, n === 0 && h("label", { text: "A" }), n > 0 && h("arc", null));
  }
  render(h(App));
  box.current.clean();
  for (const n of [1, 2]) {
    go(n);
    await settle();
    eq(errors.length, 1, "reports");
    eq(dump(), "obj\n  arc\n", "the replacement was mounted");
  }
}));

it("a first render that throws reaches the caller and leaves the parent empty", async () => {
  const { ui, dump, stats } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  function Good() {
    useEffect(() => { log.push("up"); });
    return h("label", { text: "good" });
  }
  function Bad() { throw new Error("nope"); }
  let caught = null;
  try { render([h(Good), h(Bad)]); } catch (e) { caught = e.message; }
  eq(caught, "nope", "what render() threw");
  eq(dump(), "");
  eq(alive(stats), 0, "widgets alive");
  render(h("label", { text: "second try" }));
  eq(dump(), 'label "second try"\n');
  eq(log, [], "effects of the tree that never mounted");
});

it("update() passes a throw to its caller and still runs the effects of what rendered", () => {
  const { ui, dump, stats } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  function Good() {
    useEffect(() => { log.push("up"); return () => log.push("down"); }, []);
    return h("label", { text: "good" });
  }
  function Bad() { throw new Error("nope"); }
  const tree = render(h("arc", null));
  let caught = null;
  try { tree.update([h(Good), h(Bad)]); } catch (e) { caught = e.message; }
  eq(caught, "nope", "what update() threw");
  eq(dump(), 'label "good"\n');
  eq(log, ["up"], "effects after the throw");
  tree.unmount();
  eq(alive(stats), 0, "widgets alive after unmount()");
  eq(log, ["up", "down"], "effects after unmount()");
});

// ---------------------------------------------------------------- runaways

// The runtime's LIMIT: how often one component may render for state it sets
// itself, or one tree be redrawn from inside a render or an effect, before a
// quiet point. State set by something else gets twice that.
const LIMIT = 50;

// The runtime's NEST: how many components may each be mounted by a render of the last
// for state of its own, and how many render() and .update() calls fit in each other.
const NEST = 10;

// A runaway that is not stopped never gives control back, so every loop below
// goes through a fuse: it ends the loop by throwing, long after the guard should
// have, and the test fails on the count or on what was reported.
function fuse(max = 1000) {
  const f = () => { if (++f.count > max) throw new Error("the test's fuse blew"); };
  f.count = 0;
  return f;
}

const runaways = errors => errors.filter(e => e.includes("runaway"));

// Each way a component can go on setting state for ever. `loop.on` turns it off
// again, and `loop.set` writes the state from outside. All mount as <Loop>.
const SPINNERS = {
  "its render body": ({ h, useState }, loop) => function Loop() {
    loop.fuse();
    const [n, set] = useState(0);
    loop.set = set;
    if (loop.on) set(n + 1);
    return h("label", { text: "n" + n });
  },
  "an effect": ({ h, useState, useEffect }, loop) => function Loop() {
    loop.fuse();
    const [n, set] = useState(0);
    loop.set = set;
    useEffect(() => { if (loop.on) set(n + 1); });
    return h("label", { text: "n" + n });
  },
  "an effect cleanup": ({ h, useState, useEffect }, loop) => function Loop() {
    loop.fuse();
    const [n, set] = useState(0);
    loop.set = set;
    useEffect(() => {
      if (loop.on && n === 0) set(1);
      return () => { if (loop.on) set(v => v + 1); };
    });
    return h("label", { text: "n" + n });
  },
  "a function ref": ({ h, useState }, loop) => function Loop() {
    loop.fuse();
    const [n, set] = useState(0);
    loop.set = set;
    return h("label", { text: "n" + n, ref: w => { if (w && loop.on) set(n + 1); } });
  },
};

for (const [how, make] of Object.entries(SPINNERS)) {
  it(`state set for ever from ${how} is stopped, and works again afterwards`, () => reporting(async errors => {
    const { ui, dump } = fresh();
    const { h, render } = ui;
    const loop = { on: true, fuse: fuse() };
    render(h(make(ui, loop)));
    await settle();
    eq(loop.fuse.count, 1 + LIMIT, "the mount and then the limit");
    eq(errors, [`[ui] runaway render: <Loop> stopped after ${LIMIT} renders in a row, its state set by <Loop>`],
       "what was reported");

    loop.on = false;
    loop.set(-1);
    await settle();
    ok(dump().includes('"n-1"'), "a later write renders");
    eq(errors.length, 1, "and is not reported");

    loop.on = true;
    loop.set(0);
    await settle();
    eq(errors.length, 2, "a second runaway is stopped too");
    eq(loop.fuse.count, 1 + LIMIT + 1 + 1 + LIMIT, "after the same limit, counted from the outside write");
  }));
}

for (const bFirst of [true, false]) it(`a component a runaway writes to ${bFirst ? "before" : "after"} itself shows the last write, and later ones`, () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  let setB, on = true;
  function A() {
    blow();
    const [n, set] = useState(0);
    useEffect(() => { if (on) { if (bFirst) setB(n + 1); set(n + 1); if (!bFirst) setB(n + 1); } });
    return h("label", { text: "a" + n });
  }
  function B() { const [n, set] = useState(0); setB = set; return h("label", { text: "b" + n }); }
  render([h(B), h(A)]);
  await settle();
  eq(runaways(errors).length, 1, "reports");
  ok(errors[0].includes("<A> stopped"), "and it names A");
  eq(dump(), `label "b${LIMIT + 1}"\nlabel "a${LIMIT}"\n`, "B has the last write, A its last render");
  on = false;
  setB(5);
  await settle();
  eq(dump(), `label "b5"\nlabel "a${LIMIT}"\n`, "B still answers");
}));

it("a setter called for ever by another component's render names both", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState } = ui;
  const blow = fuse();
  function Child({ n, set }) { blow(); set(n + 1); return h("label", { text: "c" + n }); }
  function Parent() { const [n, set] = useState(0); return h(Child, { n, set }); }
  render(h(Parent));
  await settle();
  eq(blow.count, 1 + 2 * LIMIT, "renders");
  eq(errors, [`[ui] runaway render: <Parent> stopped after ${2 * LIMIT} renders in a row, its state set by <Child>`]);
}));

it("a write from no render or effect is reported without a culprit", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  // Ping and Pong set each other's state, and each writes to B from a promise,
  // so B renders twice as often as either and is the first to be stopped.
  const sets = {};
  let k = 0;
  function Player({ me, other }) {
    blow();
    sets[me] = useState(0)[1];
    useEffect(() => { Promise.resolve().then(() => sets.b(++k)); sets[other](++k); });
    return null;
  }
  function B() { const [n, set] = useState(0); sets.b = set; return h("label", { text: "b" + n }); }
  render([h(B), h(Player, { me: "ping", other: "pong" }), h(Player, { me: "pong", other: "ping" })]);
  await settle();
  ok(blow.count <= 2 + 4 * LIMIT, "renders: " + blow.count);
  ok(errors.includes(`[ui] runaway render: <B> stopped after ${2 * LIMIT} renders in a row`), errors.join("\n"));
}));

it("a stopped component stays stopped and is reported once, however often it is written", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  let setA;
  function A() { blow(); const [n, set] = useState(0); setA = set; set(n + 1); return null; }
  // Goes on for longer than A, writing A's state each time.
  function B() {
    const [n, set] = useState(0);
    useEffect(() => { setA(-n); if (n < 20) set(n + 1); });
    return null;
  }
  render([h(A), h(B)]);
  await settle();
  eq(blow.count, 1 + 1 + LIMIT, "the mount, the first write from B, and then the limit");
  eq(runaways(errors).length, 1, "reports");
}));

it("a write is put down to whoever made it, after others have had a turn", () => reporting(async errors => {
  const { ui, lv } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  const side = render(null, elsewhere(lv));
  function Child() { return null; }
  function ByRef() {
    blow();
    const [n, set] = useState(0);
    return [h(Child), h("label", { ref: w => { if (w) set(n + 1); } })];
  }
  // Few enough nested updates for that limit not to be the one that fires, and
  // at the end, where it matters who made the write.
  function ByEffect() {
    blow();
    const [n, set] = useState(0);
    useEffect(() => { if (n > LIMIT - 5) side.update(h(Child)); set(n + 1); });
    return null;
  }
  render(h(ByRef));
  await settle();
  render(h(ByEffect));
  await settle();
  eq(errors, ["ByRef", "ByEffect"].map(c =>
    `[ui] runaway render: <${c}> stopped after ${LIMIT} renders in a row, its state set by <${c}>`));
}));

it("a component without a name is reported as anonymous", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState } = ui;
  const blow = fuse();
  render(h((() => () => { blow(); const [n, set] = useState(0); set(n + 1); return null; })()));
  await settle();
  ok(errors[0].includes("<anonymous> stopped"), errors[0]);
}));

it("the effects of a stopped component end with its last render", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  const seen = [];
  function A() {
    blow();
    const [n, set] = useState(0);
    useEffect(() => { seen.push("up" + n); return () => seen.push("down" + n); }, [n]);
    set(n + 1);
    return null;
  }
  const tree = render(h(A));
  await settle();
  eq(runaways(errors).length, 1, "reports");
  eq(seen[seen.length - 1], "up" + LIMIT, "the last effect");
  tree.unmount();
  eq(seen[seen.length - 1], "down" + LIMIT, "and its cleanup");
  eq(seen.filter(s => s.startsWith("up")).length, seen.filter(s => s.startsWith("down")).length, "ups and downs");
}));

it("state that settles within the limit is left alone", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState, useEffect } = ui;
  let setN;
  // State derived from a prop in the body, and an effect cascade as long as the
  // limit allows.
  function Derived({ n }) {
    const [last, setLast] = useState(-1);
    const [turns, setTurns] = useState(0);
    if (last !== n) { setLast(n); setTurns(turns + 1); }
    return h("label", { text: `n${n} turns${turns}` });
  }
  function Cascade() {
    const [n, set] = useState(0);
    useEffect(() => { if (n < LIMIT) set(n + 1); }, [n]);
    return h("label", { text: "c" + n });
  }
  function App() {
    const [n, set] = useState(0);
    setN = set;
    return [h(Derived, { n }), h(Cascade)];
  }
  render(h(App));
  await settle();
  eq(dump(), `label "n0 turns1"\nlabel "c${LIMIT}"\n`);
  setN(1);
  await settle();
  eq(dump(), `label "n1 turns2"\nlabel "c${LIMIT}"\n`);
  eq(errors, [], "errors");
}));

it("many components settling at once are not a runaway", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  function Row() { const [n, set] = useState(0); if (n < 2) set(n + 1); return h("label", { text: "r" + n }); }
  render(Array.from({ length: LIMIT * 2 }, () => h(Row)));
  await settle();
  eq(dump(), 'label "r2"\n'.repeat(LIMIT * 2));
  eq(errors, [], "errors");
}));

it("a child of a runaway parent is not blamed for it", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  // A new child every time, each setting its own state once, as measuring does.
  function Child() { const [n, set] = useState(0); useEffect(() => { set(1); }, []); return h("label", { text: "c" + n }); }
  function Parent() {
    blow();
    const [n, set] = useState(0);
    useEffect(() => { set(n + 1); });
    return h(Child, { key: n });
  }
  render(h(Parent));
  await settle();
  eq(runaways(errors).length, 1, "reports");
  ok(errors[0].includes("<Parent> stopped"), errors[0]);
}));

it("separate updates do not add up to a runaway", () => reporting(async errors => {
  const { ui, lv, dump } = fresh();
  const { h, render, useState, useEffect } = ui;
  let setN;
  const side = render(h("label", { text: "side" }), elsewhere(lv));
  function App({ m }) {
    const [n, set] = useState(0);
    setN = set;
    useEffect(() => { side.update(h("label", { text: "side" + n })); });
    return h("label", { text: `n${n} m${m}` });
  }
  const tree = render(h(App, { m: 0 }));
  for (let i = 1; i <= LIMIT * 3; i++) { setN(i); await settle(); }
  // No flush comes between these.
  for (let i = 1; i <= LIMIT * 3; i++) tree.update(h(App, { m: i }));
  eq(dump(), `label "n${LIMIT * 3} m${LIMIT * 3}"\n`);
  eq(errors, [], "errors");
}));

// Where the next copy of a tree that grows itself is mounted. Only `open` changes
// from one render to the next, so whatever is around the copy was already there.
const GROWERS = {
  "on its own": (h, copy) => copy,
  "in a fragment": (h, copy, { Fragment }) => h(Fragment, null, copy),
  "in a wrapper component": (h, copy) => h(Wrap, null, copy),
  "in wrappers in a widget": (h, copy) => h(Wrap, null, h("obj", null, h(Wrap, null, copy))),
  "in a keyed list": (h, copy) => [h(Leaf, { key: "a" }), copy && { ...copy, key: "b" }],
  "in a keyed wrapper": (h, copy) => [h(Leaf, { key: "a" }), h(Wrap, { key: "b" }, copy)],
};
function Wrap({ children }) { return children; }
function Leaf() { return null; }

// What sets `open`.
const GROW_BY = {
  "an effect": ({ useEffect }, set) => { useEffect(() => { set(true); }, []); },
  "the render body": (_, set) => { set(true); },
  "a child's effect": null,
};

for (const [where, place] of Object.entries(GROWERS)) for (const [how, drive] of Object.entries(GROW_BY)) {
  it(`a tree that grows a copy ${where} from ${how} is stopped`, () => reporting(async errors => {
    const { ui } = fresh();
    const { h, render, useState, useEffect } = ui;
    const blow = fuse();
    function Opener({ set }) { useEffect(() => { set(true); }, []); return null; }
    function Node() {
      blow();
      const [open, set] = useState(false);
      if (drive) drive(ui, set);
      const tree = place(h, open ? h(Node) : null, ui);
      return drive ? tree : h(ui.Fragment, null, h(Opener, { set }), h(ui.Fragment, null, tree));
    }
    render(h(Node));
    await settle();
    eq(blow.count, 2 * NEST + 1, "renders: two for each node but the last");
    eq(errors.length, 1, "reports");
    ok(errors[0].startsWith(`[ui] runaway render: <Node> stopped after ${NEST} components each mounted by the last, its state set by `), errors[0]);
  }));
}

// What a component can do with a prop that it copies into state of its own. Each makes
// one more render per level for a write at the top, and then settles.
const COPIES = {
  "from an effect": ({ useState, useEffect }, x) => {
    const [own, set] = useState(x);
    useEffect(() => { set(x); }, [x]);
    return own;
  },
  "from the render body": ({ useState }, x) => {
    const [seen, see] = useState(x);
    const [own, set] = useState(x);
    if (seen !== x) { see(x); set(x); }
    return own;
  },
  // Passes each change on twice, so a level renders once more than the one above it.
  "and passes on with the prop": ({ useState, useEffect }, x) => {
    const [own, set] = useState(x);
    useEffect(() => { set(x); }, [x]);
    return x + own;
  },
  // Two or three more.
  "in two steps and passes on with the prop": ({ useState, useEffect }, x) => {
    const [a, setA] = useState(x);
    const [b, setB] = useState(x);
    useEffect(() => { setA(x); }, [x]);
    useEffect(() => { setB(a); }, [a]);
    return (x + a + b) % 1009;
  },
};

// With the component at the top and the label, 28 makes the 30 levels that the docs promise.
for (const [how, copy] of Object.entries(COPIES)) for (const levels of [NEST, NEST + 1, NEST + 2, 28]) {
  it(`state that each of ${levels} levels copies from a prop ${how} settles`, () => reporting(async errors => {
    const { ui, dump } = fresh();
    const { h, render, useState } = ui;
    const want = x => ({ and: x * 2 ** levels, in: Number(BigInt(x) * 3n ** BigInt(levels) % 1009n) })[how.split(" ")[0]] ?? x;
    let write;
    function Level({ n, x }) {
      const own = copy(ui, x);
      return n > 1 ? h(Level, { n: n - 1, x: own }) : h("label", { text: own });
    }
    function Top() { const [x, set] = useState(0); write = set; return h(Level, { n: levels, x }); }
    render(h(Top));
    for (const x of [1, 2]) {
      write(x);
      await settle();
      eq(errors, []);
      eq(dump(), `label "${want(x)}"\n`);
    }
  }));
}

it("a component that writes its parent's state along with its own is stopped before the parent is", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  function Loop({ tell }) {
    blow();
    const [n, set] = useState(0);
    useEffect(() => { set(n + 1); tell(n); });
    return null;
  }
  function App() { const [n, set] = useState(0); return [h("label", { text: "n" + n }), h(Loop, { tell: set })]; }
  render(h(App));
  await settle();
  eq(runaways(errors), [
    `[ui] runaway render: <Loop> stopped after ${LIMIT} renders in a row, its state set by <Loop>`,
    `[ui] runaway render: <App> stopped after ${2 * LIMIT} renders in a row, its state set by <Loop>`]);
}));

it("components that all run away inside each other are each stopped", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  function Loop({ depth }) {
    blow();
    const [n, set] = useState(0);
    useEffect(() => { set(n + 1); });
    return depth > 1 ? h(Loop, { depth: depth - 1 }) : null;
  }
  render(h(Loop, { depth: 3 }));
  await settle();
  eq(runaways(errors).length, 3, "reports");
}));

it("what a deep level mounts anew on each change is not taken for a runaway", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState, useEffect } = ui;
  let write;
  function Leaf({ x }) { const [seen, set] = useState(""); useEffect(() => { set("seen " + x); }, []); return h("label", { text: seen }); }
  function Level({ n, x }) {
    const own = COPIES["from an effect"](ui, x);
    return n > 1 ? h(Level, { n: n - 1, x: own }) : h(Leaf, { key: own, x: own });
  }
  function Top() { const [x, set] = useState(0); write = set; return h(Level, { n: 28, x }); }
  render(h(Top));
  await settle();
  write(1);
  await settle();
  eq(errors, []);
  eq(dump(), 'label "seen 1"\n');
}));

it("a tree that grows because each copy tells the one above to is stopped", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useState, useEffect } = ui;
  const blow = fuse();
  function Node({ more, tell }) {
    blow();
    const [on, set] = useState(false);
    useEffect(() => { if (tell) tell(true); }, []);
    return more ? h(Node, { more: on, tell: set }) : null;
  }
  render(h(Node, { more: true }));
  await settle();
  eq(runaways(errors).length, 1, "reports");
  ok(blow.count < 6 * NEST, "renders: " + blow.count);
}));

it("a tree that grows through new roots is stopped", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, Fragment, render, useState, useEffect } = ui;
  const blow = fuse();
  function Mounter() { useEffect(() => { render(h(Fragment, null, h(Node))); }, []); return null; }
  function Node() {
    blow();
    const [open, set] = useState(false);
    useEffect(() => { set(true); }, []);
    return h(Fragment, null, open ? h(Mounter) : null);
  }
  render(h(Node));
  await settle();
  ok(blow.count <= 2 * NEST + 1, "renders: " + blow.count);
  eq(runaways(errors).length, 1, "reports");
}));

it("an effect that takes its component down is the last of it to run", () => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  let tree = null;
  function Kid() {
    useEffect(() => { log.push("first"); tree.update(null); }, []);
    useEffect(() => { log.push("second"); }, []);
    return h("label", { text: "kid" });
  }
  tree = render(null);
  tree.update(h(Kid));
  eq(log, ["first"]);
  eq(dump(), "");
});

// How a component can go while its own effect runs. Each is given the tree's handle.
const LEAVES = {
  "an .update() that leaves it out": tree => tree.update(null),
  "an .update() that puts another widget in its place": (tree, h) => tree.update(h("led")),
  "the handle's .unmount()": tree => tree.unmount(),
};

// Where it is in that tree.
const PLACES = {
  "at the top": (h, kid) => kid,
  "in a component of an ancestor that goes": (h, kid) => {
    function Middle() { return h("obj", null, kid); }
    return h("obj", null, h(Middle));
  },
};

for (const [how, leave] of Object.entries(LEAVES)) for (const [where, place] of Object.entries(PLACES)) {
  it(`an effect that takes its component down by ${how}, ${where}, has its cleanup run once`, () => reporting(async errors => {
    const { ui, lv, timers } = fresh();
    const { h, render, useEffect } = ui;
    const log = [];
    let tree = null;
    function Kid() {
      useEffect(() => { log.push("up 1"); return () => log.push("down 1"); }, []);
      useEffect(() => {
        const t = lv.timer(1000, () => {});
        leave(tree, h);
        log.push("up 2");
        return () => { log.push("down 2"); t.stop(); };
      }, []);
      useEffect(() => { log.push("up 3"); return () => log.push("down 3"); }, []);
      return h("label", { text: "kid" });
    }
    tree = render(null);
    tree.update(place(h, h(Kid)));
    eq(log, ["up 1", "down 1", "up 2", "down 2"]);
    eq(timers.size, 0, "timers");
    tree.unmount();
    await settle();
    eq(log.length, 4, "nothing more runs later");
    eq(errors, [], "errors");
  }));
}

it("an effect that runs again and takes its component down has both cleanups run once", () => {
  const { ui } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  function Kid({ n }) {
    useEffect(() => {
      log.push("up" + n);
      if (n === 1) tree.update(null);
      return () => log.push("down" + n);
    }, [n]);
    return null;
  }
  const tree = render(h(Kid, { n: 0 }));
  tree.update(h(Kid, { n: 1 }));
  eq(log, ["up0", "down0", "up1", "down1"]);
});

it("a cleanup that takes its component down runs once, and the effect it made way for does not", () => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  function Kid({ n }) {
    useEffect(() => {
      log.push("up" + n);
      return () => { log.push("down" + n); tree.update(null); };
    }, [n]);
    return h("label", { text: "kid" });
  }
  const tree = render(h(Kid, { n: 0 }));
  tree.update(h(Kid, { n: 1 }));
  eq(log, ["up0", "down0"]);
  eq(dump(), "");
});

it("a cleanup that throws as its effect runs again is reported once, and the effect runs", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  function Kid({ n }) {
    useEffect(() => { log.push("up" + n); return () => { throw new Error("nope" + n); }; }, [n]);
    return null;
  }
  const tree = render(h(Kid, { n: 0 }));
  tree.update(h(Kid, { n: 1 }));
  eq(log, ["up0", "up1"]);
  eq(errors.length, 1, "errors");
  ok(errors[0].includes("effect cleanup threw") && errors[0].includes("nope0"), errors[0]);
}));

it("the cleanup of an effect that took its component down can throw, and the next component's effects run", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  let tree = null;
  function Bad() { useEffect(() => { tree.update([null, h(Good, { key: "good" })]); return () => { throw new Error("nope"); }; }, []); return null; }
  function Good() { useEffect(() => { log.push("up"); return () => log.push("down"); }, []); return null; }
  tree = render(null);
  tree.update([h(Bad, { key: "bad" }), h(Good, { key: "good" })]);
  eq(log, ["up"]);
  eq(errors.length, 1, "errors");
  ok(errors[0].includes("effect cleanup threw") && errors[0].includes("nope"), errors[0]);
}));

it("the cleanup of an effect that took its component down can render and unmount", () => {
  const { ui, lv, dump } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  let tree = null;
  const other = render(h(Part, { name: "other" }), elsewhere(lv));
  function Part({ name }) {
    useEffect(() => { log.push("up " + name); return () => log.push("down " + name); }, []);
    return h("label", { text: name });
  }
  function Kid() {
    useEffect(() => {
      tree.unmount();
      return () => { log.push("down kid"); other.unmount(); tree.unmount(); tree.update(h(Part, { name: "next" })); log.push("done"); };
    }, []);
    return h("label", { text: "kid" });
  }
  tree = render(null);
  tree.update(h(Kid));
  eq(log, ["up other", "down kid", "down other", "done", "up next"]);
  eq(dump(), 'label "next"\n');
});

it("what an effect returns that is no function is ignored, whether or not its component is still there", () => reporting(async errors => {
  for (const what of [undefined, null, 0, "text", {}, Promise.resolve()]) for (const goes of [true, false]) {
    const { ui } = fresh();
    const { h, render, useEffect } = ui;
    let tree = null, runs = 0;
    function Kid() {
      useEffect(() => { runs++; return what; });
      useEffect(() => { runs++; if (goes) tree.update(null); return what; });
      return null;
    }
    tree = render(null);
    tree.update(h(Kid));
    if (!goes) tree.update(h(Kid));
    tree.unmount();
    eq(runs, goes ? 2 : 4, "runs");
  }
  eq(errors, [], "errors");
}));

it("an effect that swaps its component for another copy has its own cleanup run, and the copy keeps its own", () => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  let tree = null;
  function Kid({ name }) {
    useEffect(() => {
      log.push("up " + name);
      if (name === "a") tree.update(h(Kid, { key: "b", name: "b" }));
      return () => log.push("down " + name);
    }, []);
    return h("label", { text: name });
  }
  tree = render(null);
  tree.update(h(Kid, { key: "a", name: "a" }));
  eq(log, ["up a", "down a", "up b"]);
  eq(dump(), 'label "b"\n');
  tree.unmount();
  eq(log, ["up a", "down a", "up b", "down b"]);
});

it("a reorder leaves alone what is inside the widgets that it moves", () => {
  const { ui, stats, dump } = fresh();
  const { h, render } = ui;
  const box = key => h("obj", { key }, h("label", { text: key + 1 }), h("label", { text: key + 2 }));
  const tree = render(["a", "b"].map(box));
  const { moves } = stats;
  tree.update(["b", "a"].map(box));
  eq(stats.moves - moves, 1, "moves");
  eq(dump().match(/"\w+"/g), ['"b1"', '"b2"', '"a1"', '"a2"']);
});

it("a component written to along with its parent renders once", async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  let setApp, setKid, renders = 0;
  function Kid({ n }) { const [k, set] = useState(0); setKid = set; renders++; return h("label", { text: `${n} ${k}` }); }
  function App() { const [n, set] = useState(0); setApp = set; return h(Kid, { n }); }
  render(h(App));
  renders = 0;
  setApp(1);
  setKid(1);
  await settle();
  eq(renders, 1, "renders");
  eq(dump(), 'label "1 1"\n');
});

it("what is taken down goes in order: a component before what it holds, a widget after", () => {
  const { ui } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  const ref = name => w => { if (!w) log.push(name); };
  function Part({ name, children }) { useEffect(() => () => { log.push(name); }, []); return children; }
  const tree = render(h(Part, { name: "A" },
    h("obj", { ref: ref("box") }, h("label", { ref: ref("one") }), h(Part, { name: "B" }, h("label", { ref: ref("two") }))),
    h(Part, { name: "C" })));
  tree.update(null);
  eq(log, ["A", "one", "B", "two", "box", "C"]);
});

it("a component after one that threw does not take on its depth", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState, useEffect } = ui;
  const tall = NEST - 1;
  let go;
  function Late() {
    const [n, set] = useState(0);
    go = set;
    if (n > 0 && n < 20) set(n + 1);
    return h("label", { text: "late" + n });
  }
  function Node({ at }) {
    const [open, set] = useState(false);
    useEffect(() => { if (at < tall) set(true); else { set(true); go(1); } }, []);
    if (at === tall && open) throw new Error("nope");
    return open ? h(Node, { at: at + 1 }) : null;
  }
  render([h(Late), h(Node, { at: 0 })]);
  await settle();
  eq(errors.length, 1, "errors");
  ok(errors[0].includes("failed to render"), errors[0]);
  eq(dump(), 'label "late20"\n');
}));

// A component that answers each write from a runaway with one of its own.
const ANSWERS = {
  "in an effect": ({ useEffect }, n, d, setD) => { useEffect(() => { setD(n * 2); }, [n]); },
  "in its body": (_, n, d, setD) => { if (d !== n * 2) setD(n * 2); },
};

for (const [how, answer] of Object.entries(ANSWERS)) for (const bFirst of [true, false]) {
  it(`a component that answers a runaway's writes ${how} is not blamed, written ${bFirst ? "before" : "after"} the runaway itself`, () => reporting(async errors => {
    const { ui, dump } = fresh();
    const { h, render, useState, useEffect } = ui;
    const blow = fuse();
    let setB;
    function A() { blow(); const [n, set] = useState(0); useEffect(() => { if (bFirst) setB(n + 1); set(n + 1); if (!bFirst) setB(n + 1); }); return null; }
    function B() {
      const [n, set] = useState(0);
      const [d, setD] = useState(0);
      setB = set;
      answer(ui, n, d, setD);
      return h("label", { text: `b${n} d${d}` });
    }
    render([h(B), h(A)]);
    await settle();
    eq(errors, [`[ui] runaway render: <A> stopped after ${LIMIT} renders in a row, its state set by <A>`]);
    eq(dump(), `label "b${LIMIT + 1} d${2 * (LIMIT + 1)}"\n`, "B has the last write and its answer to it");
  }));
}

it("a component does not keep an unmounted one that wrote to it alive", async () => {
  setFlagsFromString("--expose_gc");
  const gc = runInNewContext("gc");
  const { ui } = fresh();
  const { h, render, useState, useRef, useEffect } = ui;
  let held;
  const tree = render(null);
  (() => {
    let setB;
    function B() { const [n, set] = useState(0); setB = set; return h("label", { text: "b" + n }); }
    function A() {
      const big = useRef(null);
      if (!big.current) { big.current = { big: true }; held = new WeakRef(big.current); }
      useEffect(() => { setB(1); }, []);
      return null;
    }
    tree.update([h(B), h(A)]);
    tree.update([h(B)]);
  })();
  await settle();
  await settle();
  gc();
  eq(held.deref() === undefined, true, "the writer was collected");
});

it("depth reached in one round does not count against the next", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState, useEffect } = ui;
  const tall = NEST - 1;
  const log = [];
  function Leaf() { const [n, set] = useState(0); if (n < 20) set(n + 1); return h("label", { text: "leaf" + n }); }
  // Grows to `tall` and settles. The last node takes a leaf when one is given,
  // and then renders a while for state of its own.
  let give;
  function Bottom({ leaf }) { return leaf ? h(Leaf) : null; }
  function Node({ at }) {
    const [open, set] = useState(false);
    const [leaf, setLeaf] = useState(false);
    const [n, setN] = useState(0);
    if (leaf && n < 20) { setN(n + 1); log.push(n); }
    useEffect(() => { if (at < tall) set(true); else give = setLeaf; }, []);
    return at < tall ? (open ? h(Node, { at: at + 1 }) : null) : h(Bottom, { leaf });
  }
  render(h(Node, { at: 0 }));
  await settle();
  give(true);
  await settle();
  eq(dump(), 'label "leaf20"\n');
  eq(log.length, 20, "renders of the node above it");
  eq(errors, [], "errors");
}));

// A tree redrawn from inside itself, which is recursion rather than a queue.
const REDRAWS = {
  "an effect calling .update()": [({ h, useEffect }, again) =>
    function Loop() { useEffect(() => { again(); }); return null; }, `${LIMIT} in a row`, LIMIT + 1],
  "a render body calling .update()": [(_, again) => function Loop() { again(); return null; },
    `${NEST} inside each other`, NEST + 1],
};

for (const [how, [make, limit, calls]] of Object.entries(REDRAWS)) {
  it(`${how} for ever is stopped, and works again afterwards`, () => reporting(async errors => {
    const { ui, dump } = fresh();
    const { h, render } = ui;
    const blow = fuse(200);
    let tree, on = true;
    const Loop = make(ui, () => { if (tree && on) { blow(); tree.update(h(Loop)); } });
    tree = render(h("label", { text: "before" }));
    try { tree.update(h(Loop)); } catch (e) { errors.push(String(e)); }
    eq(blow.count, calls, "calls");
    eq(runaways(errors).length, 1, "reports");
    ok(errors[0].includes(`runaway render: <Loop> called render() or .update() after ${limit}`), errors[0]);
    on = false;
    tree.update([h(Loop), h("label", { text: "after" })]);
    eq(dump(), 'label "after"\n');
  }));
}

it("an effect that renders a new tree for ever is stopped", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  const blow = fuse(200);
  function Loop() { useEffect(() => { blow(); render(h(Loop)); }); return h("label", { text: "loop" }); }
  render(h(Loop));
  eq(blow.count, LIMIT + 1, "calls");
  eq(runaways(errors).length, 1, "reports");
  eq(dump(), 'label "loop"\n', "the last tree is still up");
}));

it("a ref on the root's own child redrawing the tree for ever is stopped", () => reporting(async errors => {
  const { ui } = fresh();
  const { h, render } = ui;
  const blow = fuse(200);
  let tree;
  const again = () => h("label", { ref: () => { blow(); if (tree) tree.update(again()); } });
  tree = render(h("obj", null));
  tree.update(again());
  ok(blow.count <= 2 * (LIMIT + 1), "calls: " + blow.count);
  ok(runaways(errors).some(e => e.includes("the root called")), errors[0]);
}));

it("effects asked for by a nested update run after the effect that made it", () => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  let tree;
  function Inner({ n }) {
    useEffect(() => { log.push("in" + n); return () => log.push("out" + n); });
    return h("label", { text: "i" + n });
  }
  function Outer({ n }) {
    useEffect(() => {
      log.push("start");
      if (n === 1) tree.update([h(Outer, { n: 2 }), h(Inner, { n: 2 })]);
      log.push("end" + dump().trim());
    }, [n]);
    return null;
  }
  tree = render([h(Outer, { n: 0 }), h(Inner, { n: 0 })]);
  log.length = 0;
  tree.update([h(Outer, { n: 1 }), h(Inner, { n: 1 })]);
  eq(log, ["start", 'endlabel "i2"', "out0", "in1", "out1", "in2", "start", 'endlabel "i2"']);
});

it("a first render that throws still runs the effects of a tree it updated", () => {
  const { ui, lv } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  const other = render(null, elsewhere(lv));
  function Late() { useEffect(() => { log.push("ran"); }); return null; }
  function Bad() { other.update(h(Late)); throw new Error("nope"); }
  let threw = false;
  try { render(h(Bad)); } catch (e) { threw = true; }
  ok(threw, "the throw reached the caller");
  eq(log, ["ran"]);
});

it("an effect whose report throws does not leave the runtime stuck", () => reporting(async () => {
  const { ui } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  const report = console.error;
  console.error = () => { throw new Error("no console"); };
  function Bad() { useEffect(() => { throw new Error("nope"); }); return null; }
  function Good() { useEffect(() => { log.push("ran"); }); return null; }
  try { render(h(Bad)); } catch (e) { /* the report's own exception */ }
  console.error = report;
  render(h(Good));
  eq(log, ["ran"]);
}));

// ---------------------------------------------------------------- one tree after another

const REFUSED_RENDER = "render() cannot replace a tree that is being rendered or taken down";

// A component that logs its effect and its cleanup, with an interval, and a setter that
// is kept as `set[name]`. `read` says what the cleanup finds of its widget.
function logged({ useState, useEffect, useRef, useInterval, h }) {
  const log = [], set = {}, ticks = {};
  function Part({ name, children }) {
    const [n, setN] = useState(0);
    const w = useRef(null);
    set[name] = setN;
    useInterval(() => { ticks[name] = (ticks[name] || 0) + 1; }, 1000);
    useEffect(() => { log.push("up " + name); return () => log.push(`down ${name} ${w.current.index()}`); }, []);
    return h("obj", { ref: w }, h("label", { text: name + n }), children);
  }
  return { log, set, ticks, Part };
}

// The parents that two render() calls can share, each call with what a script passes it.
const PARENTS = {
  "the screen, by default": () => () => undefined,
  "the screen, by a handle of its own each time": ({ lv }) => () => lv.screen(),
  "a container": ({ lv }) => { const box = lv.obj(lv.screen()); return () => box; },
};

for (const [what, parentIn] of Object.entries(PARENTS)) {
  it(`a second render() into ${what} unmounts the tree of the first`, () => reporting(async errors => {
    const env = fresh();
    const { ui, timers, advance, stats, dump } = env;
    const { log, set, ticks, Part } = logged(ui);
    const { h, render } = ui;
    const parent = parentIn(env);
    render(h(Part, { name: "a" }), parent());
    await advance(1000);
    eq(ticks.a, 1, "ticks of a tree that is up");
    render(h(Part, { name: "b" }), parent());
    eq(log, ["up a", "down a 0", "up b"]);
    const { sets, created } = stats;
    set.a(5);
    await advance(3000);
    eq([ticks.a, ticks.b, timers.size], [1, 3, 1], "ticks of each, and timers");
    eq([stats.sets - sets, stats.created - created], [0, 0], "what the old setter did");
    set.b(7);
    await settle();
    ok(dump().includes('"b7"') && !dump().includes('"a'), dump());
    render(h(Part, { name: "c" }), parent());
    eq(log.slice(3), ["down b 0", "up c"], "a third");
    eq([timers.size, errors], [1, []], "timers and errors");
  }));
}

it("render() into one container leaves the tree in another alone", () => {
  const { ui, lv, timers } = fresh();
  const { log, Part } = logged(ui);
  const a = lv.obj(lv.screen()), b = lv.obj(lv.screen());
  ui.render(ui.h(Part, { name: "a" }), a);
  ui.render(ui.h(Part, { name: "b" }), b);
  ui.render(null, b);
  eq(log, ["up a", "up b", "down b 0"]);
  eq(timers.size, 1, "timers");
});

it("the handle of a tree that was replaced does nothing, then or later", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { log, Part } = logged(ui);
  const { h, render } = ui;
  const first = render(h(Part, { name: "a" }));
  render(h(Part, { name: "b" }));
  const poke = () => { first.update(h("label", { text: "late" })); first.unmount(); };
  poke();
  eq(dump(), 'obj\n  label "b0"\n');
  const third = render(null);
  eq(log, ["up a", "down a 0", "up b", "down b 0"], "the second still had the parent");
  third.unmount();
  poke();
  eq(dump(), "", "once the parent is free again");
  eq([log.length, errors], [4, []]);
}));

it("a tree unmounted by its handle can be put back, unless another has the parent", () => {
  const { ui, dump } = fresh();
  const { log, Part } = logged(ui);
  const { h, render } = ui;
  const first = render(h(Part, { name: "a" }));
  first.unmount();
  first.update(h(Part, { name: "b" }));
  eq(log, ["up a", "down a 0", "up b"]);
  const second = render(h(Part, { name: "c" }));
  eq(log.slice(3), ["down b 0", "up c"], "what was put back is replaced like any other");
  second.unmount();
  render(h(Part, { name: "d" }));
  second.update(h("label", { text: "late" }));
  eq(dump(), 'obj\n  label "d0"\n');
  second.unmount();
  const last = render(null);
  eq(log.slice(5), ["down c 0", "up d", "down d 0"], "the third still had the parent");
  last.unmount();
  second.update(h("label", { text: "back" }));
  eq(dump(), 'label "back"\n', "once the parent is free again");
});

it("a parent that the app emptied itself has its old tree unmounted by the next render()", () => reporting(async errors => {
  const { ui, lv, timers, dump } = fresh();
  const { h, render, useEffect, useInterval } = ui;
  const box = lv.obj(lv.screen());
  let downs = 0;
  function Old() {
    useInterval(() => {}, 1000);
    useEffect(() => () => { downs++; }, []);
    return h("obj", null, h("label", { text: "old" }));
  }
  render(h(Old), box);
  box.clean();
  lv.label(box, { text: "the app's own" });
  render(h("label", { text: "new" }), box);
  eq([downs, timers.size, errors], [1, 0, []], "cleanups, timers and errors");
  eq(dump(), 'obj\n  label "new"\n');
}));

// What has the runtime notice a tree whose parent the app deleted.
const NOTICES = {
  "the next render(), wherever": ({ ui, lv }) => { ui.render(null, lv.obj(lv.screen())); },
  "the next widget a tree takes down": (_, tree) => { tree.update(null); },
  "the next .unmount()": (_, tree) => { tree.unmount(); },
};

for (const [how, notice] of Object.entries(NOTICES)) {
  it(`a tree whose parent the app deleted is unmounted by ${how}`, () => reporting(async errors => {
    const env = fresh();
    const { ui, lv, timers } = env;
    const { h, render, useEffect, useInterval } = ui;
    const other = render(h("label", { text: "other" }), lv.obj(lv.screen()));
    const box = lv.obj(lv.screen());
    let downs = 0;
    function Old() { useInterval(() => {}, 1000); useEffect(() => () => { downs++; }, []); return h("label", { text: "old" }); }
    const old = render(h(Old), box);
    box.delete();
    notice(env, other);
    eq([downs, timers.size], [1, 0], "cleanups and timers");
    old.update(h("label", { text: "late" }));
    old.unmount();
    eq([downs, errors], [1, []], "cleanups and errors");
  }));
}

it("trees that lose their parents together are unmounted one after another, not one inside another", () => {
  const { ui, lv } = fresh();
  const { h, render, useEffect } = ui;
  const pane = lv.obj(lv.screen());
  const depths = [];
  const limit = Error.stackTraceLimit;
  function Part() { useEffect(() => () => { depths.push(new Error().stack.split("\n").length); }, []); return null; }
  for (let i = 0; i < 5; i++) render(h(Part), lv.obj(pane));
  Error.stackTraceLimit = Infinity;
  render(null, pane);
  Error.stackTraceLimit = limit;
  eq(depths, Array(5).fill(depths[0]), "calls that each cleanup runs inside");
});

// Where an inner root's parent can be in an outer tree, and what its cleanup finds of its
// own widget: a parent the outer tree made is found before it goes, and one that the app
// made in there after.
const INNER = {
  "a widget of the tree": [(lv, w) => w, 0],
  "a container the app made inside one": [(lv, w) => lv.obj(w), "gone"],
};

// How the outer tree loses that widget.
const OUTER_GOES = {
  "is replaced": ({ ui }) => { ui.render(null); },
  "is updated without it": ({ tree }) => { tree.update(null); },
  "is unmounted": ({ tree }) => { tree.unmount(); },
  "renders without it": async ({ hide }) => { hide(); await settle(); },
};

for (const [where, [boxIn, finds]] of Object.entries(INNER)) for (const [how, go] of Object.entries(OUTER_GOES)) {
  it(`a tree rendered into ${where} is unmounted when the outer tree ${how}`, () => reporting(async errors => {
    const { ui, lv, timers } = fresh();
    const { h, render, useState, useEffect, useRef, useInterval } = ui;
    const log = [];
    let hide;
    function Inner({ name }) {
      const w = useRef(null);
      useInterval(() => {}, 1000);
      useEffect(() => () => { let at = "gone"; try { at = w.current.index(); } catch { /* deleted */ } log.push(name, at); }, []);
      return h("label", { ref: w });
    }
    function Outer() {
      const [on, set] = useState(true);
      const pane = useRef(null);
      hide = () => set(false);
      useEffect(() => {
        const box = boxIn(lv, pane.current);
        render(h(Inner, { name: "first" }), box);
        render(h(Inner, { name: "second" }), box);
      }, []);
      return on ? h("obj", null, h("obj", { ref: pane })) : null;
    }
    const tree = render(h(Outer));
    eq([log, timers.size], [[], 1], "before: the first went with its effects still to run");
    await go({ ui, tree, hide });
    eq(log, ["second", finds]);
    eq([timers.size, errors], [0, []], "timers and errors");
  }));
}

it("render() into a parent further up unmounts the trees in the app's own containers under it", () => reporting(async errors => {
  const { ui, lv, timers, dump } = fresh();
  const { h, render, useEffect, useInterval } = ui;
  let downs = 0;
  function Part() { useInterval(() => {}, 1000); useEffect(() => () => { downs++; }, []); return h("label", null, "part"); }
  const pane = lv.obj(lv.screen());
  const inner = render(h(Part), lv.obj(pane));
  render(h(Part), pane);
  eq([downs, timers.size], [1, 1], "a container");
  render(h("label", null, "all"));
  eq([downs, timers.size], [2, 0], "the screen");
  inner.update(h(Part));
  eq([dump(), errors], ['label "all"\n', []]);
}));

it("an effect that renders another tree in place of its own is the last of the old one", () => reporting(async errors => {
  const { ui, timers, dump } = fresh();
  const { h, render, useEffect } = ui;
  const { log, set, Part } = logged(ui);
  let old = null;
  function Kid({ name, goes }) {
    useEffect(() => { log.push("up " + name); return () => log.push("down " + name); }, []);
    useEffect(() => {
      if (!goes) return undefined;
      render(h(Part, { name: "new" }));
      log.push("rendered");
      return () => log.push("own cleanup");
    }, []);
    useEffect(() => { log.push("last " + name); }, []);
    return h("label", null, name);
  }
  old = render([h(Kid, { name: "a" }), h(Kid, { name: "b", goes: true }), h(Kid, { name: "c" })]);
  eq(log, ["up a", "last a", "up b", "down a", "down b", "rendered", "own cleanup", "up new"]);
  old.update(h(Kid, { name: "late" }));
  set.new(1);
  await settle();
  eq(dump(), 'obj\n  label "new1"\n');
  eq([timers.size, errors], [1, []], "timers and errors");
}));

it("an effect that an .update() asked for can render another tree in place of its own", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  function Kid() { useEffect(() => { render(h("label", null, "next")); }, []); return h("label", null, "kid"); }
  render(null).update(h(Kid));
  eq([dump(), errors], ['label "next"\n', []]);
}));

it("a cleanup that renders another tree as its effect is about to run again keeps that effect from running", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useEffect, useState } = ui;
  const log = [];
  let bump;
  function Kid() {
    const [n, set] = useState(0);
    bump = () => set(1);
    useEffect(() => { log.push("up" + n); return () => { log.push("down" + n); render(h("label", null, "next")); }; }, [n]);
    return h("label", null, "kid");
  }
  render(h(Kid));
  bump();
  await settle();
  eq(log, ["up0", "down0"]);
  eq([dump(), errors], ['label "next"\n', []]);
}));

// A render() from inside the work on the tree it would replace. Each gets a component that
// calls `again` there, and what the parent holds afterwards. What throws goes to the
// caller or is reported, so either is looked for.
const TOO_EARLY = {
  "a render body, as it mounts": [({ h }, again) => () => { again(); return h("label", null, "kid"); },
    (root, h, Kid) => { root().update(h(Kid)); }, ""],
  "a render body, for a state write": [({ h, useState }, again, on) => () => {
      const [n, set] = useState(0);
      on.go = () => set(1);
      if (n) again();
      return h("label", null, "kid" + n);
    }, async (root, h, Kid, on) => { root().update(h("obj", null, h("obj", null, h(Kid)))); on.go(); await settle(); }, 'obj\n  obj\n    label "kid0"\n'],
  "a render body, after an update inside it": [({ h }, again, on) => () => {
      if (!on.once) { on.once = true; on.tree.update(null); on.tree.unmount(); again(); }
      return h("label", null, "kid");
    }, (root, h, Kid, on) => { on.tree = root(); on.tree.update(h(Kid)); }, ""],
  "a function ref": [({ h }, again) => () => h("label", { ref: w => { if (w) again(); } }, "kid"),
    (root, h, Kid) => { root().update(h(Kid)); }, 'label "kid"\n'],
  "the cleanup of a component that an update leaves out": [({ h, useEffect }, again) => () => { useEffect(() => again, []); return h("label", null, "kid"); },
    (root, h, Kid) => { const tree = root(); tree.update(h(Kid)); tree.update(h("arc")); }, "arc\n"],
  "a cleanup that .unmount() runs": [({ h, useEffect }, again) => () => { useEffect(() => again, []); return h("label", null, "kid"); },
    (root, h, Kid) => { const tree = root(); tree.update(h(Kid)); tree.unmount(); }, ""],
  "a cleanup that a render() in its place runs": [({ h, useEffect }, again) => () => { useEffect(() => again, []); return h("label", null, "kid"); },
    (root, h, Kid) => { root().update(h(Kid)); root().update(h("led")); }, "led\n"],
};

for (const [what, [make, run, left]] of Object.entries(TOO_EARLY)) for (const up of [false, true]) {
  it(`render() from ${what} cannot replace ${up ? "the screen that tree is on" : "that tree"}`, () => reporting(async errors => {
    const { ui, lv, dump } = fresh();
    const { h, render, useEffect } = ui;
    const box = lv.obj(lv.screen());
    const on = {};
    const Kid = make(ui, () => { render(h("label", null, "too early"), up ? undefined : box); }, on);
    try { await run(() => render(null, box), h, Kid, on); } catch (e) { errors.push(String(e)); }
    eq(errors.length, 1, "errors");
    ok(errors[0].includes(REFUSED_RENDER), errors[0]);
    eq(dump(box), left);
    // And nothing is left busy.
    let downs = 0;
    function Next() { useEffect(() => () => { downs++; }, []); return h("label", null, "next"); }
    render(h(Next), box);
    eq(dump(box), 'label "next"\n');
    render(null);
    eq([downs, errors.length], [1, 1], "cleanups and errors");
  }));
}

for (const up of [false, true]) {
  it(`render() from a cleanup that runs because the tree around its own goes cannot replace ${up ? "the screen" : "its tree"}`, () => reporting(async errors => {
    const { ui, dump } = fresh();
    const { h, render, useEffect } = ui;
    let pane;
    function Kid() { useEffect(() => () => { render(h("label", null, "too early"), up ? undefined : pane); }, []); return h("label", null, "kid"); }
    const tree = render(h("obj", { ref: w => { if (w) pane = w; } }));
    render([h(Kid), h("label", null, "beside")], pane);
    tree.update(h("arc"));
    eq(errors.length, 1, "errors");
    ok(errors[0].includes(REFUSED_RENDER), errors[0]);
    eq(dump(), "arc\n");
  }));
}

it("nor can one from a body in the first render of its tree, which then throws", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  function Kid() { render(h("label", null, "too early")); return h("label", null, "kid"); }
  let caught = "";
  try { render(h(Kid)); } catch (e) { caught = e.message; }
  ok(caught.includes(REFUSED_RENDER), caught);
  eq(dump(), "");
});

it("a render that fails, or a report that does, leaves the parent open to the next render()", () => reporting(async () => {
  const { ui, lv, dump } = fresh();
  const { h, render, useEffect, useState } = ui;
  const report = console.error;
  let boom;
  function Bad() {
    const [bad, set] = useState(false);
    boom = () => set(true);
    useEffect(() => () => { throw new Error("nope"); }, []);
    if (bad) throw new Error("nope");
    return h("label", null, "bad");
  }
  const next = () => { render(h("label", null, "next")); eq(dump(), 'label "next"\n'); };
  console.error = () => {};
  render(h(Bad));
  boom();
  await settle();
  next();
  const tree = render(null);
  try { tree.update(h(() => { throw new Error("nope"); })); } catch { /* as it should */ }
  next();
  const last = render(h(Bad));
  console.error = () => { throw new Error("no console"); };
  last.unmount();
  next();
  render([h(Bad), h(Bad)]);
  next();
  render(h(Bad), lv.obj(lv.screen()));
  next();
  console.error = report;
}));

// What takes something down in the tree that lost its parent, and what is there after.
const OWN_WORK = {
  "a state write": async ({ show }) => { show(false); await settle(); },
  "an .update()": ({ tree, kids }) => { try { tree.update(kids(false)); } catch { /* a widget that stays is gone */ } },
};

for (const [how, work] of Object.entries(OWN_WORK)) for (const stays of [false, true]) for (const next of ["", "the handle's .unmount()", "a render() elsewhere", "a render() onto the screen"]) {
  it(`a tree whose parent the app deleted goes for good with its own next removal, by ${how}${stays ? ", with a widget that stays" : ""}${next && ", then " + next}`, () => reporting(async () => {
    const { ui, lv, timers, advance } = fresh();
    const { h, render, useState, useEffect, useInterval } = ui;
    const log = [];
    let show;
    // No widget of its own, so nothing fails if it is mounted under a parent that is gone.
    function Poll({ name }) {
      useInterval(() => { log.push("tick " + name); }, 1000);
      useEffect(() => { log.push("up " + name); return () => log.push("down " + name); }, []);
      return null;
    }
    const kids = on => [h(Poll, { name: "a" }), stays && h("label", null, "stays"), on ? h("label", null, "toast") : h(Poll, { name: "b" })];
    function App() { const [on, set] = useState(true); show = set; return kids(on); }
    const box = lv.obj(lv.screen());
    const tree = render(how === "a state write" ? h(App) : kids(true), box);
    box.delete();
    await work({ show, tree, kids });
    if (next.includes("unmount")) tree.unmount();
    else if (next.includes("elsewhere")) render(null, lv.obj(lv.screen()));
    else if (next) render(null);
    await advance(3000);
    eq([log, timers.size], [["up a", "down a"], 0]);
    tree.update(h(Poll, { name: "late" }));
    eq(log.length, 2, "and its handle does nothing");
  }));
}

it("a tree whose parent goes with a cleanup of its own, part way through its work, goes with it", () => reporting(async errors => {
  const { ui, lv, timers } = fresh();
  const { h, render, useEffect } = ui;
  const { log, Part } = logged(ui);
  const other = render(null, elsewhere(lv));
  function Deletes({ box }) { useEffect(() => () => { box.delete(); other.update(h("obj")); other.update(null); }, []); return null; }
  function Headless({ name }) { useEffect(() => { log.push("up " + name); return () => log.push("down " + name); }, []); return null; }
  const kids = (box, on) => [on && h(Deletes, { box }), h(Headless, { name: "a" }), !on && h(Headless, { name: "b" })];
  const boxes = [1, 2].map(() => lv.obj(lv.screen()));
  const updated = render(kids(boxes[0], true), boxes[0]);
  updated.update(kids(boxes[0], false));
  eq(log, ["up a", "down a"], "an .update()");
  log.length = 0;
  const unmounted = render(kids(boxes[1], true), boxes[1]);
  unmounted.unmount();
  eq(log, ["up a", "down a"], "an .unmount()");
  unmounted.update(h(Headless, { name: "late" }));
  eq([log.length, timers.size, errors], [2, 0, []]);
}));

it("a tree that loses its parent and is then updated from inside its own render goes, once", () => reporting(async errors => {
  const { ui, lv } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  const box = lv.obj(lv.screen()), other = render(h("label", null, "other"), elsewhere(lv));
  function Headless({ name }) { useEffect(() => { log.push("up " + name); return () => log.push("down " + name); }, []); return null; }
  function Body({ go }) { if (go) { box.delete(); other.update(null); tree.update(kids(false)); } return null; }
  const kids = go => [h(Body, { go }), h(Headless, { name: "a" })];
  const tree = render(kids(false), box);
  tree.update(kids(true));
  eq([log, errors], [["up a", "down a"], []]);
}));

it("a report that throws for a state write leaves the parent open to the next render()", () => reporting(async () => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  let boom;
  function Bad() { const [bad, set] = useState(false); boom = set; if (bad) throw new Error("nope"); return h("label", null, "bad"); }
  render(h(Bad));
  const rejected = [], hear = e => rejected.push(e.message);
  process.on("unhandledRejection", hear);
  console.error = () => { throw new Error("no console"); };
  boom(true);
  await settle();
  await settle();
  process.off("unhandledRejection", hear);
  eq(rejected, ["no console"], "what the flush threw");
  render(h("label", null, "next"));
  eq(dump(), 'label "next"\n');
}));

// A render() into a container of the app's around the tree it is called from is not
// refused. The inner tree's box is one the app made in there, or a widget of a tree.
for (const boxIs of ["a container of the app's", "a widget of the tree there"]) for (const when of ["first render", "update", "state write"]) for (const after of ["nothing with a widget", "a widget"]) {
  it(`a tree whose ${when} replaces what is around ${boxIs}, with ${after} still to mount, goes once that is over`, () => reporting(async errors => {
    const { ui, lv, timers, dump } = fresh();
    const { h, render, useState, useEffect, useInterval } = ui;
    const log = [];
    const pane = lv.obj(lv.screen());
    let box;
    if (boxIs === "a widget of the tree there") render(h("obj", { ref: w => { if (w) box = w; } }), pane);
    else box = lv.obj(pane);
    function Poll({ name }) { useInterval(() => {}, 1000); useEffect(() => { log.push("up " + name); return () => log.push("down " + name); }, []); return null; }
    function Body({ go }) { if (go) render(h("label", null, "new"), pane); return null; }
    const kids = go => [h(Poll, { name: "a" }), after === "a widget" && h("label", null, "first"), h(Body, { go }), go && h(Poll, { name: "b" }), go && after === "a widget" && h("label", null, "late")];
    let write;
    function App() { const [go, set] = useState(false); write = set; return kids(go); }
    let caught = "";
    try {
      if (when === "first render") render(kids(true), box);
      else if (when === "update") render(kids(false), box).update(kids(true));
      else { render(h(App), box); write(true); await settle(); }
    } catch (e) { caught = e.message; }
    const fails = after === "a widget";
    eq(caught, fails && when !== "state write" ? "widget has been deleted" : "");
    eq(errors.length, fails && when === "state write" ? 1 : 0, "reports: " + errors);
    eq([log, timers.size], [when === "first render" ? [] : ["up a", "down a"], 0]);
    eq(dump(pane), 'label "new"\n');
  }));
}

it("only a TypeError says that a tree's parent is gone", () => {
  const { ui, lv } = fresh();
  const { log, Part } = logged(ui);
  const { h, render } = ui;
  const box = lv.obj(lv.screen()), other = lv.obj(lv.screen());
  render(h(Part, { name: "a" }), box);
  const { index } = box;
  box.index = () => { throw new RangeError("Maximum call stack size exceeded"); };
  render(null, other);
  eq(log, ["up a"]);
  box.index = index;
  render(null, box);
  eq(log, ["up a", "down a 0"]);
});

it("a component that unmounts its own tree as it renders still has it replaced by the next render()", () => {
  const { ui, dump } = fresh();
  const { log, Part } = logged(ui);
  const { h, render } = ui;
  const tree = render(null);
  function Kid() { tree.unmount(); return h(Part, { name: "kid" }); }
  tree.update(h(Kid));
  eq([dump(), log], ["", []], "what it returned is not mounted");
  render(h("label", null, "next"));
  eq(dump(), 'label "next"\n');
});

// Trees that something on the way through a render takes down, or updates again. Each is
// given Part, which has an interval and an effect and no widget unless `shows`, and returns
// its elements before and in that render: kids(false) and kids(true). `act` does the
// taking down, once, and `left` is which parts are up when the render is over.
const PART_WAY = {
  "a body that calls .unmount()": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, Part }) => { const Kid = ({ go }) => { if (go) act(); return h(Part, { name: "a" }); }; return go => h(Kid, { go }); } },
  "a body that calls .unmount() and returns something else": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, Part }) => { const Kid = ({ go }) => { if (go) act(); return h(Part, { name: go ? "b" : "a", key: go, shows: true }); }; return go => h(Kid, { go }); } },
  "a body that calls .update(null)": { act: tree => tree.update(null), left: "",
    kids: ({ h, act, Part }) => { const Kid = ({ go }) => { if (go) act(); return h(Part, { name: "a" }); }; return go => h(Kid, { go }); } },
  "a body further down that calls .unmount(), with a keyed sibling to mount": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, Part }) => {
      const Deep = ({ go }) => { if (go) act(); return null; };
      const Kid = ({ go }) => [h(Deep, { key: "deep", go }), go && h(Part, { key: "b", name: "b" })];
      return go => h(Kid, { go });
    } },
  "a function ref that calls .unmount(), with a child to mount": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, Part }) => go => h("obj", { ref: w => { if (go && w) act(); } }, go && h(Part, { name: "b" })) },
  "a body that calls .update(null), with siblings after it": { act: tree => tree.update(null), left: "",
    kids: ({ h, act, Part }) => { const Kid = ({ go }) => { if (go) act(); return null; }; return go => [h(Kid, { go }), h(Part, { name: "a" }), go && h(Part, { name: "b" })]; } },
  "a body that calls .update(null) as it mounts": { act: tree => tree.update(null), left: "",
    kids: ({ h, act, Part }) => { const Kid = () => { act(); return h(Part, { name: "b" }); }; return go => [h(Part, { name: "a" }), go && h(Kid)]; } },
  "a body that calls .update() with another tree as it mounts": { act: (tree, h, Part) => tree.update(h(Part, { name: "c" })), left: "c",
    kids: ({ h, act, Part }) => { const Kid = () => { act(); return h(Part, { name: "b", shows: true }); }; return go => [go && h("obj", null, h(Kid)), h(Part, { name: "a" })]; } },
  "a body that calls .unmount() as it mounts, two widgets down": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, Part }) => { const Kid = () => { act(); return h(Part, { name: "b" }); }; return go => h("obj", null, h(Part, { name: "a" }), go && h("obj", null, h(Kid))); } },
  "a cleanup that calls .update() with another tree": { act: (tree, h, Part) => tree.update([h(Part, { key: "c", name: "c" }), h(Part, { key: "d", name: "d", shows: true })]), left: "cd",
    kids: ({ h, act, Part, ui }) => { const Goes = () => { ui.useEffect(() => act, []); return null; }; return go => [!go && h(Goes), !go && h(Part, { name: "a" }), go && h(Part, { name: "b" })]; } },
  "a cleanup that calls .unmount(), as its widget is given a text": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, ui, Part }) => {
      const Goes = () => { ui.useEffect(() => act, []); return null; };
      return go => h("obj", null, go ? h("button", null, "text") : h("button", null, h(Goes)), !go && h(Part, { name: "a" }));
    } },
  "a body that calls .unmount() between widgets that come and go": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, Part }) => {
      const Kid = ({ go }) => { if (go) act(); return null; };
      return go => [h("label", { key: "l" }, "first"), h(Kid, { key: "k", go }), go && h(Part, { key: "b", name: "b", shows: true })];
    } },
  "a body that calls .unmount() inside a <tabview> that changes": { act: tree => tree.unmount(), left: "",
    kids: ({ h, act, Part }) => {
      const Kid = ({ go }) => { if (go) act(); return h(Part, { name: "a" }); };
      return go => h("tabview", { value: 0 }, h("tab", { name: "x" }, h(Kid, { go })), go && h("tab", { name: "y" }, h(Part, { name: "b" })));
    } },
};

const THEN = {
  "the next render() there": ({ render }) => { render(null); },
  "the handle's .unmount()": (_, tree) => { tree.unmount(); },
};

for (const [what, { act, kids: make, left }] of Object.entries(PART_WAY)) for (const [then, end] of Object.entries(THEN)) for (const how of ["an .update()", "a state write"]) {
  it(`${what}, in ${how}, leaves nothing that ${then} does not take down`, () => reporting(async errors => {
    const { ui, timers, advance, dump } = fresh();
    const { h, render, useState, useEffect, useInterval } = ui;
    const up = {}, late = [];
    let over = false, acted = 0, tree = null, write;
    function Part({ name, shows }) {
      useInterval(() => { if (over) late.push(name); }, 1000);
      useEffect(() => { up[name] = (up[name] || 0) + 1; return () => { up[name]--; }; }, []);
      return shows ? h("label", null, name) : null;
    }
    const kids = make({ h, ui, Part, act: () => { if (!acted++) act(tree, h, Part); } });
    function App() { const [go, set] = useState(false); write = set; return kids(go); }
    const state = how === "a state write";
    tree = render(state ? h(App) : kids(false));
    if (state) { write(true); await settle(); } else tree.update(kids(true));
    ok(acted, "it was reached");
    const names = () => Object.keys(up).filter(k => up[k]).sort().join("");
    eq([names(), timers.size], [left, left.length], "up after the render");
    end(ui, tree);
    over = true;
    await advance(2000);
    eq([names(), timers.size, late, dump()], ["", 0, [], ""]);
    ok(Object.values(up).every(n => n === 0), "each cleanup once: " + JSON.stringify(up));
    eq(errors, [], "errors");
  }));
}

// What calls the handle's .update() while its .unmount() runs. Each is given `again`, which
// makes that call, and returns the element that has it.
const DURING_UNMOUNT = {
  "an effect cleanup": ({ h, useEffect }, again) => { const Kid = () => { useEffect(() => again, []); return null; }; return h(Kid); },
  "a function ref": ({ h }, again) => h("label", { ref: w => { if (!w) again(); } }, "kid"),
  "an effect cleanup, after an .unmount() of its own,": ({ h, useEffect }, again) => {
    const Kid = () => { useEffect(() => () => { again.tree.unmount(); again(); }, []); return null; };
    return h(Kid);
  },
};

for (const [what, make] of Object.entries(DURING_UNMOUNT)) for (const from of ["outside", "an effect", "a render of the tree"]) {
  it(`${what} that calls .update() of a tree while its .unmount() runs, called from ${from}, mounts nothing`, () => reporting(async errors => {
    const { ui, timers, dump, stats } = fresh();
    const { log, Part } = logged(ui);
    const { h, render, useEffect } = ui;
    let calls = 0;
    const again = () => { calls++; again.tree.update(h(Part, { name: "late" })); };
    const quit = () => again.tree.unmount();
    function Quits({ go }) {
      if (go && from === "a render of the tree") quit();
      useEffect(() => { if (go && from === "an effect") quit(); }, [go]);
      return null;
    }
    const kid = make(ui, again);   // once, or it is another component in each render
    const kids = go => [h(Part, { name: "a" }), kid, h(Quits, { go })];
    const tree = again.tree = render(kids(false));
    if (from === "outside") quit();
    else tree.update(kids(true));
    eq(calls, 1, "it was reached");
    eq([log, timers.size, dump(), alive(stats), errors], [["up a", "down a 0"], 0, "", 0, []]);
    tree.update(h(Part, { name: "b" }));
    eq(log.slice(2), ["up b"], "an .update() after it");
    render(null);
    eq([log.slice(3), timers.size, errors], [["down b 0"], 0, []], "and the next render() there");
  }));
}

// A function ref that is called with null, because its element has another ref in this
// render, and calls the handle. Each has what the refs then hear, and what is left.
const REF_GIVES_WAY = {
  "takes the tree down with .unmount()": [tree => tree.unmount(), ["a set", "a cleared"], ""],
  "takes the tree down with .update(null)": [tree => tree.update(null), ["a set", "a cleared"], ""],
  "gives the element a third ref": [(tree, at) => tree.update(at("c")), ["a set", "a cleared", "c set"], 'label "c"\n'],
  "gives the element the same new ref": [(tree, at) => tree.update(at("b")), ["a set", "a cleared", "b set"], 'label "b"\n'],
  "leaves the element without a ref": [(tree, at) => tree.update(at()), ["a set", "a cleared"], 'label "none"\n'],
  "gives the element a null ref": [(tree, at) => tree.update(at(null)), ["a set", "a cleared"], 'label "null"\n'],
};

for (const [what, [act, heard, left]] of Object.entries(REF_GIVES_WAY)) {
  it(`a function ref that ${what} as another takes its place has the last word`, () => reporting(async errors => {
    const { ui, dump } = fresh();
    const { h, render } = ui;
    const calls = [], held = {};
    let acted = false;
    const refs = { null: null };
    for (const name of "abc") refs[name] = w => {
      calls.push(name + (w ? " set" : " cleared"));
      held[name] = w;
      if (name === "a" && !w && !acted) { acted = true; act(tree, at); }
    };
    const at = name => h("label", name === undefined ? null : { ref: refs[name] }, name === undefined ? "none" : String(name));
    const tree = render(at("a"));
    tree.update(at("b"));
    eq(calls, heard, "ref calls");
    eq(dump(), left);
    tree.update(null);
    eq(Object.values(held).filter(w => w), [], "refs that still hold the widget");
    eq(errors, [], "errors");
  }));
}

// What calls the handle's .update() from inside another .update() of the tree. Each returns
// the element that does so, for the render called `name` and with `kids` in it: it is the
// "outer" render, on top of the "first", that comes to call `by`.
const Pass = ({ children }) => children;
const GOES_OVER = {
  "a body": ({ h }, by) => {
    const Acts = ({ name, children }) => { if (name === "outer") by(); return h("obj", null, children); };
    return (name, kids) => h(Acts, { name }, kids);
  },
  "a body with no widget of its own": ({ h }, by) => {
    const Acts = ({ name, children }) => { if (name === "outer") by(); return children; };
    return (name, kids) => h(Acts, { name }, kids);
  },
  "a function ref that is given its widget": ({ h }, by) => {
    const refs = { outer: w => { if (w) by(); } };
    return (name, kids) => h("obj", { ref: refs[name] }, kids);
  },
  "a function ref that loses its widget": ({ h }, by) => {
    const refs = { first: w => { if (!w) by(); } };
    return (name, kids) => h("obj", { ref: refs[name] }, kids);
  },
  "the cleanup of a child that goes": ({ h, useEffect }, by) => {
    const Goes = () => { useEffect(() => by, []); return h("label", null, "goes"); };
    return (name, kids) => h("obj", null, name === "outer" ? null : h(Goes), kids);
  },
  "the cleanup of a child that makes way for a text": ({ h, useEffect }, by) => {
    const Goes = () => { useEffect(() => by, []); return null; };
    return (name, kids) => h("obj", null, h("checkbox", null, name === "outer" ? "a text" : h("obj", null, h(Goes))), kids);
  },
};

const HOW_DEEP = {
  "at the root": (h, el) => el,
  "beside others": (h, el, name) => [h("label", null, name), el, h("label", null, name)],
  "a few levels down": (h, el, name) => h("obj", null, h(Pass, null, h("label", null, name), h("obj", null, h("obj", null, el)))),
};

for (const [what, make] of Object.entries(GOES_OVER)) for (const [where, wrap] of Object.entries(HOW_DEEP)) for (const keyed of [true, false]) {
  it(`${what}, ${where} and with ${keyed ? "keyed" : "unkeyed"} children, has the last word with an .update()`, () => reporting(async errors => {
    const KIDS = { first: "abc", outer: "cad", inner: "edbc" };
    const world = by => {
      const env = fresh(), { h, render } = env.ui;
      const Kid = ({ name }) => h("label", null, name);
      const el = make(env.ui, by);
      const tree = name => wrap(h, el(name, [...KIDS[name]].map(k => h(Kid, { key: keyed ? k : null, name: k + " of " + name }))), name);
      return { ...env, tree, render };
    };
    const afresh = name => { const w = world(() => {}); w.render(w.tree(name)); return w.dump(); };
    let calls = 0;
    const { tree, render, dump, stats } = world(() => { if (!calls++) root.update(tree("inner")); });
    const root = render(tree("first"));
    root.update(tree("outer"));
    ok(calls, "it was reached");
    eq(dump(), afresh("inner"));
    root.update(tree("first"));
    eq(dump(), afresh("first"), "after another .update()");
    root.unmount();
    eq([alive(stats), errors], [0, []], "widgets left and errors");
  }));
}

it("a body that calls .unmount() has the last word too, and an .update() after it renders all in order", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  const A = ({ go }) => { if (go) tree.unmount(); return h("label", null, "A"); };
  const kids = go => [h(A, { go }), h("label", null, "B")];
  const tree = render(kids(false));
  tree.update(kids(true));
  eq(dump(), "");
  tree.update(kids(false));
  eq([dump(), errors], ['label "A"\nlabel "B"\n', []]);
}));

it("an .update() from the cleanup of a child that goes mounts that child again in its place", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  let calls = 0;
  const A = () => { useEffect(() => () => { if (!calls++) tree.update(kids(true)); }, []); return h("label", null, "A"); };
  const kids = on => [on ? h(A) : h("arc"), h("label", null, "B")];
  const tree = render(kids(true));
  tree.update(kids(false));
  eq([dump(), errors], ['label "A"\nlabel "B"\n', []]);
}));

it("a child whose mount was gone over by an .update() that throws is mounted in its place by the next", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  let caught = "";
  const Bad = ({ bad }) => { if (bad) throw new Error("nope"); return null; };
  const New = ({ go }) => { if (go) { try { tree.update(kids(true, true)); } catch (e) { caught = e.message; } } return h("label", null, "new"); };
  const kids = (on, bad, go) => [h(Bad, { bad }), h("obj", null, on ? h(New, { go }) : h("arc"), h("label", null, "stays"))];
  const tree = render(kids(false));
  tree.update(kids(true, false, true));
  eq([caught, dump()], ["nope", 'obj\n  label "stays"\n'], "after the throw");
  tree.update(kids(true));
  eq([dump(), errors], ['obj\n  label "new"\n  label "stays"\n', []]);
}));

for (const [when, from] of [["given", "outer"], ["cleared", "first"]]) {
  it(`a text that an .update() gives a button is not lost with a label whose ref, ${when}, made that call`, () => reporting(async errors => {
    const { ui, screen } = fresh();
    const { h, render } = ui;
    let calls = 0;
    const ref = w => { if (!!w === (when === "given") && !calls++) tree.update(h("button", null, "text")); };
    const at = name => h("button", null, name === from ? h("label", { ref }, name) : h("arc"));
    const tree = render(at("first"));
    tree.update(at("outer"));
    eq([calls, screen.kids[0].kids.map(k => k.props.text), errors], [1, ["text"], []]);
  }));
}

it("a <tabview> is on the tab its value names after an .update() from a tab that goes", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  const calls = [];
  let view;
  const ref = w => { if (!w && !calls.length) { calls.push(1); tree.update(tabs(1, "x", "y")); } };
  const tabs = (value, ...names) => h("tabview", { value, ref: w => { if (w) view = w; } }, names.map(name => h("tab", { name, ref: name === "x" && !calls.length ? ref : null })));
  const tree = render(tabs(0, "x"));
  tree.update(tabs(0));
  eq([dump(), view.value(), errors], ['tabview\n  tab name="x"\n  tab name="y"\n', 1, []]);
}));

// A component in the middle of a render that .update() has gone over, from inside it. `n` is
// the prop it was given.
function overtaken(ui, inner, body) {
  const { h, render } = ui;
  const Comp = ({ n }) => body(n, () => { if (n === 1) inner(tree, h(Comp, { n: 2 })); });
  const tree = render(h(Comp, { n: 0 }));
  return { update: n => tree.update(h(Comp, { n })), tree };
}

it("a render that an .update() has gone over asks for no effect after that, and leaves the interval alone", () => reporting(async errors => {
  const { ui, advance } = fresh();
  const { useEffect, useInterval } = ui;
  const log = [];
  const { update } = overtaken(ui, (tree, el) => tree.update(el), (n, act) => {
    act();
    useEffect(() => { log.push("up " + n); return () => log.push("down " + n); }, [n]);
    useInterval(() => log.push("tick " + n), 1000);
    return null;
  });
  update(1);
  await advance(1000);
  eq(log, ["up 0", "down 0", "up 2", "tick 2"]);
  update(3);
  eq([log.slice(4), errors], [["down 2", "up 3"], []]);
}));

it("the effects of an .update() run even if the render it went over throws", () => reporting(async errors => {
  const { ui } = fresh();
  const { useEffect } = ui;
  const log = [];
  const { update } = overtaken(ui, (tree, el) => tree.update(el), (n, act) => {
    act();
    useEffect(() => { log.push("up " + n); }, [n]);
    if (n === 1) throw new Error("nope");
    return null;
  });
  let caught = "";
  try { update(1); } catch (e) { caught = e.message; }
  eq([caught, log, errors], ["nope", ["up 0", "up 2"], []]);
}));

it("an effect that two renders asked for, one inside the other and neither done, is asked for again", () => reporting(async errors => {
  const { ui } = fresh();
  const { useEffect } = ui;
  const log = [];
  let bad = true;
  const { update } = overtaken(ui, (tree, el) => { try { tree.update(el); } catch { /* as it should */ } }, (n, act) => {
    useEffect(() => { log.push("up " + n); }, [n]);
    if (bad) act();
    if (bad && n === 2) throw new Error("nope");
    return null;
  });
  update(1);
  eq(log, ["up 0"]);
  bad = false;
  update(1);
  eq([log, errors], [["up 0", "up 1"], []]);
}));

// A render that has been gone over makes nothing more, not even to take it down again.
const NO_MORE = {
  "a body as it mounts": ({ h }, by, made) => { const New = () => { by(); return made("a child"); }; return h(New); },
  "a component's first child as it mounts": ({ h }, by, made) => { const New = () => { by(); return null; }; return h(Pass, null, h(New), made("the next")); },
  "a widget's first child as it mounts": ({ h }, by, made) => { const New = () => { by(); return null; }; return h("obj", null, h(New), made("the next")); },
  "a function ref as its widget is made": ({ h }, by, made) => h("obj", { ref: w => { if (w) by(); } }, made("a child")),
};

for (const [what, make] of Object.entries(NO_MORE)) {
  it(`after an .update() from ${what} the render it went over mounts nothing more`, () => reporting(async errors => {
    const { ui, dump, stats } = fresh();
    const { h, render } = ui;
    const log = [], ref = { current: null };
    const Made = ({ name }) => { log.push(name); return h("label", { ref }, name); };
    const tree = render(null);
    tree.update([make(ui, () => tree.update(h(Made, { name: "inner" })), name => h(Made, { name })), h(Made, { name: "a sibling" })]);
    eq([log, dump(), alive(stats), errors], [["inner"], 'label "inner"\n', 1, []]);
    eq(ref.current && ref.current.index(), 0, "the ref has its widget");
  }));
}

it("only the tree that was updated has been gone over, whatever is rendered from inside what", () => reporting(async errors => {
  const { ui, lv, dump } = fresh();
  const { h, render } = ui;
  const boxes = [1, 2].map(() => lv.obj(lv.screen()));
  const Runs = ({ go, name }) => { if (go) go(); return h("label", null, name); };
  const at = (name, go) => [h(Runs, { name, go }), h("label", null, name)];
  const both = () => boxes.map(b => dump(b)).join("");
  const shows = (a, b) => [a, a, b, b].map(t => `label "${t}"\n`).join("");
  const a = render(at("a"), boxes[0]), b = render(at("b"), boxes[1]);
  a.update(at("a1", () => b.update(at("b1"))));
  eq(both(), shows("a1", "b1"), "another tree's");
  a.update(at("a2", () => b.update(at("b2", () => a.update(at("a3"))))));
  eq(both(), shows("a3", "b2"), "the first tree's, from inside another's");
  a.update(at("a4", () => { a.update(at("a5")); b.update(at("b3")); }));
  eq(both(), shows("a5", "b3"), "its own, then another's");
  a.update(at("a6", () => { a.update(at("a7")); a.update(at("a8")); }));
  eq(both(), shows("a8", "b3"), "its own, twice");
  eq(errors, []);
}));

it("a state write renders after one that an .update() went over, and so does an .update()", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useState } = ui;
  let write;
  const App = ({ name }) => {
    const [n, set] = useState(0);
    write = set;
    if (n === 1 && name === "a") tree.update(h(App, { name: "b" }));
    return h("label", null, name + n);
  };
  const tree = render(h(App, { name: "a" }));
  write(1);
  await settle();
  eq(dump(), 'label "b1"\n', "gone over");
  write(2);
  await settle();
  eq(dump(), 'label "b2"\n', "a state write");
  tree.update(h(App, { name: "c" }));
  write(0);
  await settle();
  tree.update(h(App, { name: "a" }));
  write(1);
  await settle();
  tree.update(h(App, { name: "d" }));
  eq([dump(), errors], ['label "d1"\n', []], "an .update()");
}));

it("a function ref that takes down what its widget is in, as that widget goes, reports nothing", () => reporting(async errors => {
  const { ui, dump, stats } = fresh();
  const { h, render } = ui;
  const ref = w => { if (!w) tree.update(h("arc")); };
  const tree = render(h("obj", null, h("label", { ref }, "goes")));
  tree.update(h("obj"));
  eq([dump(), alive(stats), errors], ["arc\n", 1, []]);
}));

// What a function ref hears that goes from a widget of the tree to another in an .update()
// from inside a render. `from` is where the first widget is and what makes that call. The
// outer render is on top of kids(false), and `inner` is what the call renders.
const REF_MOVES = {
  "a widget that goes, by the cleanup of what is around it": ({ h, useEffect }, ref, by) => {
    const Goes = () => { useEffect(() => by, []); return h("label", { ref }); };
    return go => go ? null : h("obj", null, h(Goes));
  },
  "a widget that goes, by the cleanup of a sibling before it": ({ h, useEffect }, ref, by) => {
    const Goes = () => { useEffect(() => by, []); return null; };
    return go => go ? null : h("obj", null, h(Goes), h("label", { ref }));
  },
  "a widget that goes, by the ref of a sibling before it": ({ h }, ref, by) =>
    go => go ? null : h("obj", null, h("arc", { ref: w => { if (!w) by(); } }), h("label", { ref })),
  "a widget that is being mounted, by the body of what is inside": ({ h }, ref, by) => {
    const Kid = () => { by(); return null; };
    return go => go ? h("obj", null, h("label", { ref }, h("obj", null, h(Kid)))) : null;
  },
  "a widget in a component that is being mounted, by the body of a sibling after it": ({ h }, ref, by) => {
    const Kid = () => { by(); return null; };
    const New = () => [h("label", { ref }), h(Kid)];
    return go => go ? h(New) : null;
  },
  "a widget that is being mounted, by a prop of what is inside": ({ h }, ref, by) =>
    go => go ? h("label", { ref }, h("arc", { pad: { valueOf() { by(); return 1; } } })) : null,
};

for (const [what, make] of Object.entries(REF_MOVES)) for (const elsewhere of [false, true]) {
  if (elsewhere && what.includes("being mounted")) continue;   // that render goes on, and so does its ref
  it(`a function ref that goes from ${what}, to one of ${elsewhere ? "a render() elsewhere" : "an .update()"} hears of the last one first`, () => reporting(async errors => {
    const { ui, lv, stats } = fresh();
    const { h, render } = ui;
    const main = lv.obj(lv.screen()), side = lv.obj(lv.screen()), heard = [];
    let calls = 0, kept = null;
    const ref = w => { heard.push(w ? w.tag : null); kept = w; };
    const inner = h("slider", { ref });
    const kids = make(ui, ref, () => { if (!calls++) { if (elsewhere) render(inner, side); else tree.update(inner); } });
    const tree = render(kids(false), main);
    tree.update(kids(true));
    eq([calls, heard], [1, ["label", null, "slider"]]);
    eq([kept.index(), alive(stats), errors], [0, 3, []], "and has the widget that is up");
  }));
}

for (const [last, left] of [["update", 'label "b"\n'], ["unmount", ""]]) {
  it(`of two cleanups that both call the handle, the last, an .${last}(), has the last word`, () => reporting(async errors => {
    const { ui, dump, stats } = fresh();
    const { h, render, useEffect } = ui;
    const Goes = ({ by }) => { useEffect(() => by, []); return h("label", null, "goes"); };
    const acts = [() => tree.update(h("label", null, "a")), () => tree[last](h("label", null, "b"))];
    const tree = render(h("obj", null, acts.map(by => h(Goes, { by }))));
    tree.update(null);
    eq([dump(), alive(stats), errors], [left, left ? 1 : 0, []]);
    tree.update(h("arc"));
    eq(dump(), "arc\n", "and the next .update()");
  }));
}

it("an .update() of a tree inside a widget that goes, from a cleanup of the tree around it, mounts nothing", () => reporting(async errors => {
  const { ui, dump, timers } = fresh();
  const { log, Part } = logged(ui);
  const { h, render, useEffect } = ui;
  const pane = { current: null };
  let inside;
  const Goes = () => { useEffect(() => () => inside.update(h(Part, { name: "late" })), []); return null; };
  const tree = render(h("obj", { ref: pane }, h(Goes)));
  inside = render(h(Part, { name: "in" }), pane.current);
  tree.update(null);
  eq([log, dump(), timers.size, errors], [["up in", "down in 0"], "", 0, []]);
}));

it("a cleanup that updates another tree still cannot render() in place of its own, which is on its way out", () => reporting(async errors => {
  const { ui, lv, dump, timers } = fresh();
  const { log, Part } = logged(ui);
  const { h, render, useEffect } = ui;
  const main = lv.obj(lv.screen()), side = lv.obj(lv.screen());
  const other = render(null, side);
  const Goes = () => { useEffect(() => () => { other.update(h("arc")); render(h(Part, { name: "late" }), main); }, []); return null; };
  render(h(Goes), main);
  render(h(Part, { name: "next" }), main);
  eq([log, timers.size, dump()], [["up next"], 1, 'obj\n  obj\n    label "next0"\nobj\n  arc\n']);
  eq([errors.length, errors[0].includes("render() cannot replace a tree")], [1, true]);
  render(null, main);
  eq([log[1], timers.size], ["down next 0", 0], "and the new one is the one there");
}));

it("a function ref goes to one of two that hold it on the way out only once, and to a tree inside one", () => reporting(async errors => {
  // The outer render mounts a tree of its own around the call, and another tree in a widget of it.
  const { ui, dump } = fresh();
  const { h, render } = ui;
  const heard = [], ref = w => heard.push(w ? w.tag : null);
  let calls = 0, box = null;
  const Inside = () => { render(h("bar", { ref }), box); return null; };
  const Acts = () => { if (!calls++) tree.update(h("arc", { ref })); return null; };
  const tree = render(null);
  tree.update(h("obj", { ref: w => { box = w; } }, h(Inside), h(Acts)));
  eq([heard, dump(), errors], [["bar", null, "arc"], "arc\n", []]);
}));

it("two widgets of one new component can share a function ref, whatever tree is updated on the way", () => reporting(async errors => {
  const { ui, lv } = fresh();
  const { h, render } = ui;
  const heard = [], ref = w => heard.push(w ? w.tag : null);
  const main = lv.obj(lv.screen()), side = lv.obj(lv.screen());
  const other = render(null, side);
  const Acts = () => { other.update(h("bar", { ref })); return null; };
  const New = () => [h("label", { ref }), h(Acts), h("arc", { ref })];
  const tree = render(null, main);
  tree.update(h(New));
  eq([heard, errors], [["label", "bar", "arc"], []], "none of them is on its way out");
}));

it("nor is one that an .update() from inside a render mounts", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  const heard = [], ref = w => heard.push(w ? w.tag : null);
  const New = () => [h("label", { ref }), h("arc", { ref })];
  const Acts = () => { tree.update(h(New)); return null; };
  const tree = render(null);
  tree.update(h("obj", null, h(Acts)));
  eq([heard, dump(), errors], [["label", "arc"], "label \"\"\narc\n", []]);
}));

it("nor is one that a state write mounts, after an .update() from inside a render", async () => {
  const { ui } = fresh();
  const { h, render, useState } = ui;
  const heard = [], ref = w => heard.push(w ? w.tag : null);
  let calls = 0, open;
  const New = () => [h("label", { ref }), h("arc", { ref })];
  const App = ({ act }) => {
    const [on, set] = useState(false);
    open = set;
    if (act && !calls++) tree.update(h("obj", { key: "app" }, h(App)));
    return on ? h(New) : null;
  };
  const tree = render(null);
  tree.update(h("obj", { key: "app" }, h(App, { act: true })));
  open(true);
  await settle();
  eq([calls, heard], [1, ["label", "arc"]]);
});

it("a function ref that updates the tree as it is let go has the last word", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useEffect } = ui;
  const heard = [];
  let calls = 0;
  const ref = w => { heard.push(w ? w.tag : null); if (!w && !calls++) tree.update(h("bar", { ref })); };
  const Goes = () => { useEffect(() => () => tree.update(h("arc", { ref })), []); return h("label", { ref }); };
  const tree = render(h(Goes));
  tree.update(null);
  eq([heard, dump(), errors], [["label", null, "bar"], "bar\n", []]);
}));

it("what a render that threw was mounting is forgotten", () => reporting(async errors => {
  for (const bad of ["a component", "a widget"]) {
    const { ui, lv } = fresh();
    const { h, render } = ui;
    const heard = [], ref = w => heard.push(w ? w.tag : null);
    const main = lv.obj(lv.screen()), side = lv.obj(lv.screen());
    const Bad = () => { throw new Error("nope"); };
    const other = render(null, side), tree = render(null, main);
    const Tries = () => { try { other.update(bad === "a widget" ? h("nothing") : h(Bad)); } catch { /* as it should */ } return null; };
    let calls = 0;
    const Again = ({ n }) => { if (n === 1 && !calls++) tree.update(at(2)); return null; };
    const at = n => [h("label", { ref }, h(Tries)), n === 2 && h("arc", { key: "arc", ref }), h(Again, { n })];
    tree.update(at(0));
    tree.update(at(1));
    eq([heard, errors], [["label", "arc"], []], bad);
  }
}));

it("cleanups that unmount another tree run one after another, however many there are", () => reporting(async errors => {
  const { ui, lv, stats } = fresh();
  const { h, render, useEffect } = ui;
  const log = [];
  const Row = ({ n }) => {
    useEffect(() => {
      const own = render(h("arc"), lv.obj(lv.screen()));
      return () => { log.push("from " + n); own.unmount(); log.push("to " + n); };
    }, []);
    return h("label");
  };
  const tree = render(h("obj", null, [0, 1, 2].map(n => h(Row, { n }))), lv.obj(lv.screen()));
  tree.unmount();
  eq([log.join(), errors], ["from 0,to 0,from 1,to 1,from 2,to 2", []]);
}));

it("and so do cleanups that update another tree", () => reporting(async errors => {
  const { ui, lv, dump } = fresh();
  const { h, render, useEffect } = ui;
  const side = lv.obj(lv.screen());
  const status = render(h("label", null, "none"), side);
  const Row = ({ n }) => { useEffect(() => () => status.update(h("label", null, "gone " + n)), []); return h("label"); };
  const tree = render(h("obj", null, Array.from({ length: 30 }, (_, n) => h(Row, { n }))), lv.obj(lv.screen()));
  tree.unmount();
  eq([dump(side), errors], ['label "gone 29"\n', []]);
}));

it("a <row> outside a <list>, a <tab> outside a <tabview> and a tag there is not are named", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  for (const [el, want] of [
    [h("row", { text: "x" }), "<row> must be a direct child of <list>"],
    [h("obj", null, h("tab", { name: "x" })), "<tab> must be a direct child of <tabview>"],
    [h("list", null, h("nothing")), "unknown element <nothing>"],
  ]) {
    let caught = "";
    try { render(el); } catch (e) { caught = e.message; }
    eq([caught, screen.kids.length], [want, 0]);
  }
});

it("options that are no list leave a picker the ones it has", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const tree = render(h("dropdown", { options: ["a", "b"] }));
  for (const options of [5, {}, Symbol("s")]) {
    tree.update(h("dropdown", { options }));
    eq(screen.kids[0].rows, ["a", "b"], String(options));
  }
});

// Props that call the app as they are converted: by which part of the runtime or of the C
// layer, each as the props of a <tag> with `v` in them. `v` stands for 1, or for "1".
const CONVERTED = {
  "a number": ["obj", v => ({ w: v })],
  "a word": ["obj", v => ({ align: v })],
  "an end of a range": ["bar", v => ({ range: [0, v] })],
  "an end of a range that is no array": ["bar", v => ({ range: { 0: 0, 1: v } })],
  "a getter of a range that is no array": ["bar", v => ({ range: { 0: 0, get 1() { return +v; } } })],
  "a getter of a range that is an array": ["bar", v => ({ range: Object.defineProperty([0, 0], 1, { get: () => +v }) })],
  "a getter of a flexAlign that is no array": ["obj", v => ({ flexAlign: { 0: "end", get 1() { return String(v); } } })],
  "a getter of a flexAlign that is an array": ["obj", v => ({ flexAlign: Object.defineProperty(["end", ""], 0, { get: () => String(v) }) })],
  "an array for a number": ["obj", v => ({ w: [v] })],
  "a function for a number": ["obj", v => ({ w: Object.assign(() => {}, { valueOf: () => +v }) })],
  "a function for a word": ["obj", v => ({ align: Object.assign(() => {}, { toString: () => String(v) }) })],
  "a function for a range": ["bar", v => ({ range: Object.assign(() => {}, { 0: 0, 1: v }) })],
  "a function for an end of a range": ["bar", v => ({ range: [0, Object.assign(() => {}, { valueOf: () => +v })] })],
  "a function for an option": ["dropdown", v => ({ options: ["a", Object.assign(() => {}, { toString: () => String(v) })] })],
  "a function for the value of a slider": ["slider", v => ({ value: Object.assign(() => {}, { valueOf: () => +v }) })],
  "an option": ["dropdown", v => ({ options: ["a", v] })],
  "options that are no array": ["dropdown", v => ({ options: { length: 2, 0: "a", 1: v } })],
  "a text": ["label", v => ({ text: v })],
  "a placeholder": ["textarea", v => ({ placeholder: v })],
  "the value of a slider": ["slider", v => ({ value: v })],
  "the value of a field": ["textarea", v => ({ value: v })],
  "the value of a field with a new limit": ["textarea", v => ({ value: v, maxLength: 9 })],
  "the value of a bar": ["bar", v => ({ value: v })],
};

const LAST_CALLS = {
  "an .update()": [(tree, at) => tree.update(at("inner", 3)), "inner"],
  "an .update() that leaves the widget out": [tree => tree.update(null), null],
  "an .unmount()": [tree => tree.unmount(), null],
};

for (const [what, [tag, props]] of Object.entries(CONVERTED)) for (const [how, [act, left]] of Object.entries(LAST_CALLS)) for (const mounts of [false, true]) for (const deep of [false, true]) {
  it(`${what} whose conversion makes ${how}, as its widget is ${mounts ? "made" : "patched"}${deep ? " further down" : ""}, writes nothing after it`, () => reporting(async errors => {
    const { ui, screen, stats } = fresh();
    const { h, render } = ui;
    const refs = { outer: { current: null }, inner: { current: null }, first: { current: null } }, heard = [], shared = { current: null };
    let calls = 0;
    const v = { valueOf() { if (!calls++) act(tree, at); return 1; }, toString() { return String(this.valueOf()); } };
    const wrap = el => deep ? h("obj", null, h(Pass, null, h("obj", null, el))) : el;
    const at = (name, n, more) => wrap([
      h("label", { key: name, ref: refs[name] }, name),
      h(tag, { key: "it", ref: shared, pad: n, x: n, radius: n, onClick: () => heard.push(name), ...more }),
    ]);
    const tree = render(mounts ? wrap(null) : at("first", 1));
    tree.update(at("outer", 2, props(v)));
    ok(calls, "it was reached");
    const all = [], walk = w => { all.push(w); w.kids.forEach(walk); };
    walk(screen);
    const widgets = all.filter(w => w.tag === tag && w.props.pad !== undefined);
    if (left) {
      const [w] = widgets;
      eq([widgets.length, w.props.pad, w.props.x, w.props.radius, w.props.w, w.props.align], [1, 3, 3, 3, undefined, undefined], "props");
      w.handlers.click[0](w, 0, 0);
      eq([heard, shared.current.id, refs.inner.current.props.text], [["inner"], w.id, "inner"], "the handler and the refs");
    } else {
      eq([widgets.length, shared.current], [0, null], "nothing is left");
    }
    eq([refs.outer.current, refs.first.current], [null, null], "refs of the renders before");
    tree.update(at("first", 1));
    eq(shared.current.props.pad, 1, "the next .update()");
    tree.unmount();
    eq([alive(stats), errors], [0, []], "widgets left and errors");
  }));
}

for (const mounts of [false, true]) it(`the name of a <tab> whose conversion calls .update(), as the tab ${mounts ? "is new" : "is matched"}, writes nothing after it`, () => reporting(async errors => {
  const { ui, dump, stats } = fresh();
  const { h, render } = ui;
  let calls = 0;
  const name = { toString() { if (++calls === 1) tree.update(tabs("inner")); return "outer"; } };
  const tabs = (...names) => h("tabview", null, names.map(name => h("tab", { name }, h("label", null, "in it"))));
  const tree = render(mounts ? tabs() : tabs("first"));
  tree.update(mounts ? tabs(name) : tabs(name, "more"));
  ok(calls, "it was reached");
  eq([dump(), alive(stats), errors], ['tabview\n  tab name="inner"\n    label "in it"\n', 3, []]);
}));

for (const how of ["update", "unmount"]) for (const [what, tag, el] of [
  ["the name of a <tab>", "tabview", (h, v) => h("tab", { name: v })],
  ["a prop of a <tab>", "tabview", (h, v) => h("tab", { name: "a", pad: v })],
  ["a prop of a <row>", "list", (h, v) => h("row", { text: "a", pad: v })],
]) it(`${what} whose conversion takes the <${tag}> down with .${how}() writes nothing after it`, () => reporting(async errors => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  let calls = 0;
  const v = { valueOf() { calls++; tree[how](null); return 1; }, toString() { return String(this.valueOf()); } };
  const tree = render(h(tag));
  tree.update(h(tag, null, el(h, v)));
  eq([calls, screen.kids.length, errors], [1, 0, []]);
}));

it("the name of a <tab> whose conversion updates the tabview that is there leaves it up", () => reporting(async errors => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  let calls = 0;
  const name = { toString() { if (++calls === 1) tree.update(tabs("first", "second", "next")); return "second"; } };
  const tabs = (...names) => h("tabview", null, names.map(name => h("tab", { name })));
  const tree = render(tabs("first", "second"));
  const w = screen.kids[0];
  tree.update(tabs("other", name));   // which a tabview that stays could not be given
  eq([screen.kids.length, screen.kids[0] === w, w.kids.map(k => k.props.name), errors], [1, true, ["first", "second", "next"], []]);
}));

it("an exception from a conversion that has called .update() goes to the caller of the render", () => reporting(async errors => {
  for (const mounts of [false, true]) {
    const { ui, screen } = fresh();
    const { h, render } = ui;
    let calls = 0;
    const pad = { valueOf() { if (!calls++) tree.update(h("obj", { pad: 3 })); throw new TypeError("mine"); } };
    const tree = render(mounts ? null : h("obj", { pad: 1 }));
    let caught = "";
    try { tree.update(h("obj", { pad })); } catch (e) { caught = e.message; }
    eq([caught, screen.kids.map(w => w.props.pad), errors], ["mine", [3], []]);
  }
}));

it("a prop that another tree is updated by is written as ever", () => reporting(async errors => {
  const { ui, lv, screen } = fresh();
  const { h, render } = ui;
  const side = lv.obj(lv.screen());
  const other = render(h("obj", { pad: 1 }), side);
  const pad = { valueOf() { other.update(h("obj", { pad: 2 })); return 7; } };
  const main = lv.obj(lv.screen());
  const tree = render(h("obj", { pad: 1 }), main);
  tree.update(h("obj", { pad }));
  render(h("arc", { pad }), lv.obj(lv.screen()));
  eq([screen.kids.map(p => p.kids[0].props.pad), errors], [[2, 7, 7], []]);
}));

it("an object reaches the board as what it is converted to", () => {
  const { ui, screen, flow } = fresh();
  const { h, render } = ui;
  const word = s => ({ toString: () => s }), number = n => ({ valueOf: () => n });
  const all = [
    h("obj", { align: word("center"), flex: new String("column"), pad: new Number(4), w: number(9) }),
    h("bar", { range: new Int32Array([5, 9]), value: number(7) }),
    h("bar", { range: [number(5), number(9)], value: 1 }),
    h("dropdown", { options: { length: 2, 0: "a", 1: word("b") }, value: number(1) }),
    h("dropdown", { options: ["a", word("b"), null], value: 1 }),
    h("switch", { value: {} }),
    h("bar", { range: Object.freeze({ 0: number(6), 1: number(9) }) }),
  ];
  const tree = render(null);
  for (const how of ["made", "patched"]) {
    if (how === "patched") { tree.update(all.map(v => h(v.type))); }
    tree.update(all);
    const [obj, typed, pair, like, list, on, frozen] = screen.kids;
    eq([obj.props.align, flow(obj), obj.props.pad, obj.props.w], ["center", "column", 4, 9], how);
    eq([typed.value(), pair.value(), frozen.value()], [7, 5, 6], how + ": ranges");
    eq([like.rows, like.value(), list.rows, on.value()], [["a", "b"], 1, ["a", "b", ""], true], how + ": the rest");
  }
});

// The mock keeps an object that the board does not convert, and a getter gets the app's own.
it("an object that a prop was sent as can be converted once the render is done", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  let kept;
  const range = { 0: 5, get 1() { kept = this; return 9; }, valueOf: () => 7 };
  render([h("obj", { color: { toString: () => "#ff0000" } }), h("bar", { range, value: 8 })]);
  eq([String(screen.kids[0].props.color), +kept, screen.kids[1].value()], ["#ff0000", 7, 8]);
});

// What gives the app a hold of the object that a prop is read from: a getter, which is called
// on it. Each takes `keep` and gives the props of a <tag>.
const KEPT = {
  "an end of a range": ["bar", keep => ({ range: { 0: 5, get 1() { keep(this); return 9; }, valueOf: () => 7 } })],
  "an end of angles": ["arc", keep => ({ angles: { get 0() { keep(this); return 5; }, 1: 9, valueOf: () => 7 } })],
  "a place of a flexAlign": ["obj", keep => ({ flexAlign: { 0: "end", get 1() { keep(this); return "center"; }, valueOf: () => 7 } })],
  "an entry of a function": ["bar", keep => ({ range: Object.assign(() => {}, { 0: { get valueOf() { keep(this); return () => 7; } }, 1: 9 }) })],
  "the length of options": ["dropdown", keep => ({ options: { get length() { keep(this); }, valueOf: () => 7 } })],
  "the valueOf of an end": ["bar", keep => ({ range: [0, { get valueOf() { keep(this); return () => 7; } }] })],
  "an end that is an object in one": ["bar", keep => ({ range: { 0: 0, 1: { get valueOf() { keep(this); return () => 7; } } } })],
};

// Where the app converts it later, each with a render on its way out in which something has
// called .update() or .unmount(). `act` is that call, on the tree that is rendering.
const CONVERTS = {
  "a body": (ui, act, use) => ui.h(() => { act(); use(); return null; }),
  "a function ref": (ui, act, use) => ui.h("label", { ref: w => { if (w) { act(); use(); } } }),
  "a prop": (ui, act, use) => ui.h("obj", { pad: { valueOf() { act(); use(); return 1; } } }),
  "a getter in a prop": (ui, act, use) => ui.h("bar", { range: { get 0() { act(); use(); return 1; }, 1: 5 } }),
};

for (const [what, [tag, props]] of Object.entries(KEPT)) for (const how of ["update", "unmount"]) for (const [where, el] of Object.entries(CONVERTS)) for (const which of ["its own tree", "another tree"]) {
  it(`the object with ${what} is a number to ${where} after an .${how}() of ${which}`, () => reporting(async errors => {
    const { ui, lv } = fresh();
    const { h, render } = ui;
    let kept, calls = 0;
    const got = [];
    const own = render(h(tag, props(o => { kept = o; })), lv.obj(lv.screen()));
    ok(kept, "the app has it");
    const tree = which === "its own tree" ? own : render(null, lv.obj(lv.screen()));
    const act = () => { if (!calls++) tree[how](null); };
    tree.update(el(ui, act, () => { if (!got.length) got.push(+kept, +kept); }));
    eq([got, errors], [[7, 7], []]);
  }));
}

for (const how of ["update", "unmount"]) it(`an object that a prop is being read from is a number to its own getter after an .${how}()`, () => reporting(async errors => {
  for (const mounts of [true, false]) {
    const { ui, screen } = fresh();
    const { h, render } = ui;
    const got = [];
    const range = { 0: 5, get 1() { if (!got.length) { tree[how](h("bar", { value: 3 })); got.push(+this, this === range); } return 9; }, valueOf: () => 7 };
    const tree = render(mounts ? null : h("bar"));
    tree.update(h("bar", { range, value: 8 }));
    eq([got, screen.kids.map(w => w.value()), errors], [[7, true], how === "update" ? [3] : [], []], mounts ? "made" : "patched");
  }
}));

it("an object that a prop was read from is a number to a cleanup, an effect, a handler and a timer", () => reporting(async errors => {
  const { ui, lv, screen, advance } = fresh();
  const { h, render, useEffect, useInterval } = ui;
  let kept, calls = 0;
  const got = {}, range = { 0: 5, get 1() { kept = this; return 9; }, valueOf: () => 7 };
  const take = name => { got[name] = [+kept, +kept]; };
  const Child = () => {
    useEffect(() => { take("effect"); return () => { if (!calls++) tree.update(null); take("cleanup"); }; }, []);
    useInterval(() => take("timer"), 100);
    return h("bar", { range, onClick: () => take("handler") });
  };
  const tree = render(h(Child));
  screen.kids[0].handlers.click[0](screen.kids[0], 0, 0);
  await advance(150);
  tree.update(h("label"));
  eq([got, calls, errors], [{ effect: [7, 7], handler: [7, 7], timer: [7, 7], cleanup: [7, 7] }, 1, []]);
}));

// What an app can put on a prototype that the engine looks in while the C layer reads props,
// each called with the object it was looked up for. Every one keeps the first entry of that,
// and `props` are those of a <tag> that it is reached from.
const is7 = () => ({ valueOf: () => 7, toString: () => "7" });
const PATCHES = {};
for (const [name, proto] of [["Array", Array.prototype], ["Object", Object.prototype]]) {
  for (const key of [Symbol.toPrimitive, "valueOf", ...name === "Array" ? ["toString", "join"] : []])
    PATCHES[`${String(key)} of ${name}.prototype, for a number`] = [proto, key, "obj", () => ({ pad: [is7()] })];
  for (const [prop, tag] of [["range", "bar"], ["angles", "arc"], ["divs", "chart"], ["flexAlign", "obj"]])
    PATCHES[`a getter of 1 on ${name}.prototype, for a short ${prop}`] = [proto, 1, tag, () => ({ [prop]: [is7()] })];
}
for (const [what, range] of [["an array", () => [is7(), 9]], ["an object", () => ({ 0: is7(), 1: 9 })]])
  PATCHES[`a getter of a prop on Object.prototype, beside a range that is ${what}`] = [Object.prototype, "pad", "bar", () => ({ range: range() })];

// Runs `fn` with proto[key] replaced by what tells `keep` of an entry and then does as before.
function patched([proto, key], keep, fn) {
  const was = Object.getOwnPropertyDescriptor(proto, key);
  const saw = o => {
    const from = o !== null && typeof o === "object" && (Array.isArray(o) ? o : o.range);
    if (from && typeof from[0] === "object") keep(from[0], o);
  };
  const method = function (...args) {
    saw(this);
    if (was) return was.value.apply(this, args);
    return args[0] === "number" ? 7 : "7";
  };
  const own = value => ({ value, writable: true, enumerable: true, configurable: true });
  const accessor = { get() { saw(this); }, set(v) { Object.defineProperty(this, key, own(v)); } };
  Object.defineProperty(proto, key, { configurable: true, ...key === 1 || key === "pad" ? accessor : { writable: true, value: method } });
  try {
    return fn();
  } finally {
    if (was) Object.defineProperty(proto, key, was); else delete proto[key];
  }
}

for (const [what, patch] of Object.entries(PATCHES)) for (const mounts of [true, false]) for (const how of ["update", "unmount"]) {
  it(`${what}, gets nothing that is no number after an .${how}(), as its widget is ${mounts ? "made" : "patched"}`, () => reporting(async errors => {
    const { ui, lv } = fresh();
    const { h, render } = ui;
    const [, , tag, props] = patch, given = props(), kept = new Set(), got = [];
    const tree = render(mounts ? null : h(tag), lv.obj(lv.screen()));
    const el = h(tag, given);
    patched(patch, entry => kept.add(entry), () => tree.update(el));
    tree.update(h(() => { tree[how](null); for (const entry of kept) got.push(+entry, +entry); return null; }));
    const reached = patch[1] === "pad" ? 0 : 2;   // the props that are sent inherit from nothing
    eq([got, errors], [Array(reached).fill(7), []]);
  }));
}

it("an Object.keys() or a String() that the app has replaced is not given what a prop is sent as", () => reporting(async errors => {
  const { lv } = makeLv(), seen = [], got = [];
  const watched = (name, fn) => (...args) => { for (const a of args) if (a !== null && typeof a === "object") seen.push([name, a]); return fn(...args); };
  const own = Object.assign(watched("Object", Object), { is: Object.is, keys: watched("keys", Object.keys) });
  const load = new Function("lv", "console", "Object", "String", readFileSync("app/lib/ui.js", "utf8") + "\n;return UI;");
  const { h, render } = load(lv, console, own, watched("String", String));
  const tree = render([h("list", null, h("row", { text: "a", pad: is7() })), h("tabview", null, h("tab", { name: is7(), pad: is7() }))]);
  eq(["keys", "String"].filter(name => !seen.some(([n]) => n === name)), [], "not called");
  tree.update(h(() => {
    tree.update(null);
    for (const [name, a] of seen) for (const v of name === "keys" ? Object.values(a) : [a]) got.push(+v);
    return null;
  }));
  eq([got.length, got.filter(n => n !== 7), errors], [3, [], []]);
}));

// One that is enumerable is reached by every for...in of the runtime as well, which reads it. An
// update has one for the last props, if one of them is missing.
for (const mounts of [true, false]) for (const how of ["update", "unmount"]) it(`an enumerable getter on Object.prototype that calls .${how}(), whenever it is read, has nothing written over that, as a widget is ${mounts ? "made" : "patched"}`, () => reporting(async errors => {
  let reached = 0;
  for (let at = 1; ; at++) {
    const { ui, screen } = fresh();
    const { h, render } = ui;
    const tree = render(mounts ? null : h("obj", { pad: 1, w: 9 })), outer = h("obj", { pad: 2 }), inner = h("obj", { pad: 3 });
    let calls = 0;
    Object.defineProperty(Object.prototype, "radius", { configurable: true, enumerable: true, get() { if (++calls === at) tree[how](inner); return 5; } });
    try { tree.update(outer); } finally { delete Object.prototype.radius; }
    if (calls < at) break;
    reached++;
    eq([screen.kids.map(w => w.props.pad), errors], [how === "update" ? [3] : [], []], "read " + at);
  }
  ok(reached >= 1, "it was read");
}));

it("a <tab> whose name is a Symbol has what String() makes of it", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  render(h("tabview", null, h("tab", { name: Symbol("s") })));
  eq(dump(), 'tabview\n  tab name="Symbol(s)"\n');
});

// A button gets its text again when what was in the way of it is gone, and that text may be
// an object, which is converted for it once more.
for (const then of ["update", "unmount"]) it(`the text of a button whose conversion calls .${then}() is not written after it, whichever one it is`, () => reporting(async errors => {
  let reached = 0;
  for (let at = 1; ; at++) {
    const { ui, screen } = fresh();
    const { h, render } = ui;
    let calls = 0;
    const text = { toString() { if (++calls === at) tree[then](h("button", { text: "last" })); return "stale"; } };
    const Inner = () => { tree.update(h("button", { text })); return null; };
    const tree = render(h("button", null, h("label", null, "a")));
    tree.update(h("button", null, h(Inner), h("label", null, "b")));
    if (calls < at) break;
    reached++;
    eq([screen.kids.map(w => w.kids.map(k => k.props.text)), errors], [then === "update" ? [["last"]] : [], []], "conversion " + at);
  }
  ok(reached >= 2, "the one that puts the text back was reached");
}));

for (const [then, left] of [["update", 3], ["unmount", null]]) it(`an input that is put back to a value whose conversion calls .${then}() is not written after it`, () => reporting(async errors => {
  const { ui, screen, change } = fresh();
  const { h, render } = ui;
  let armed = false;
  const value = { valueOf() { if (armed) { armed = false; tree[then](h("slider", { value: 3 })); } return 1; } };
  const tree = render(h("slider", { value }));
  const w = screen.kids[0], written = [], write = w.value;
  w.value = (...v) => { if (v.length) written.push(...v); return write(...v); };
  armed = true;
  change(w, 50);
  eq([left && w.value(), written, errors], [left, [], []]);
  if (!left) return;
  tree.update(h("slider", { value }));
  change(w, 50);
  eq([w.value(), written], [1, [1]], "and is, when it calls nothing");
}));

// Trees at random, whose bodies, effects, cleanups, function refs and props call .update()
// with another such tree, or .unmount(), each once. After every step the screen has to show
// what a new mount of the last tree that was asked for does, with the same effects up and the
// same refs held, and no function ref that an .update() gave to a widget may be called with
// null once that has returned. A seed is all there is to a case, so one that fails can be run again.
function randomly(seed) {
  let at = seed;
  return n => {
    at = at + 0x6D2B79F5 | 0;
    let t = Math.imul(at ^ at >>> 15, 1 | at);
    t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t;
    return ((t ^ t >>> 14) >>> 0) % n;
  };
}

// A list of specs, `depth` levels of them. `refs` is the refs that are still to give away,
// and `acts` how many calls can come to be inside each other.
function randomKids(pick, depth, acts, refs = [0, 1, 2, 3, 4, 5]) {
  const kinds = depth ? ["label", "obj", "One", "Two", "Fragment", "button", "tabview"] : ["label", "obj"];
  const keys = pick(3) ? ["k0", "k1", "k2", "k3"] : [];   // half stay in, for a sibling to have too
  return Array.from({ length: pick(4) }, () => {
    const s = { kind: kinds[pick(kinds.length)], name: "t" + pick(5), hidden: !pick(3), kids: [] };
    if (keys.length && pick(4)) {
      const at = pick(keys.length);
      s.key = keys[at];
      if (pick(2)) keys.splice(at, 1);
    }
    if (s.kind === "tabview") {
      s.kids = ["x", "y", "z"].filter(() => pick(3)).map(name => ({ kind: "tab", name, kids: randomKids(pick, depth - 1, acts, refs) }));
      s.value = pick(s.kids.length || 1);
    } else if (s.kind !== "label" && depth && (s.kind !== "button" || pick(2))) s.kids = randomKids(pick, depth - 1, acts, refs);
    if (refs.length && !pick(3)) s.ref = refs.splice(pick(refs.length), 1)[0];
    const whens = s.kind === "One" || s.kind === "Two" ? ["body", "again", "effect", "cleanup"] : s.kind === "Fragment" ? [] : ["set", "cleared", "prop"];
    if (acts && whens.length && !pick(4))
      s.act = { when: whens[pick(whens.length)], next: pick(5) ? randomKids(pick, 2, acts - 1) : null };
    return s;
  });
}

function randomWorld(acts) {
  const env = fresh(), { h, Fragment, render, useState, useEffect } = env.ui;
  const up = {}, held = [0, 1, 2, 3].map(() => ({ current: null })), again = new Set(), done = new Set();
  let tree, last, quitting = 0, calls = 0, quiet = false, late = 0, serial = 0;
  const shared = [4, 5].map(() => { let by = 0; return w => { if (w) by = serial; else if (quiet && by === serial) late++; }; });
  const reach = ({ act }, when) => {
    if (!acts || !act || act.when !== when || done.has(act)) return;
    done.add(act);
    calls++;
    if (act.next) { if (!quitting) last = act.next; quiet = false; serial++; tree.update(act.next.map(el)); quiet = !quitting; return; }
    last = [];
    quiet = false;
    quitting++;
    tree.unmount();
    quitting--;
  };
  const component = () => ({ s }) => {
    const [n, set] = useState(0);
    reach(s, "body");
    if (n) reach(s, "again");
    useEffect(() => {
      const render = () => set(x => x + 1);
      up[s.name] = (up[s.name] || 0) + 1;
      again.add(render);
      reach(s, "effect");
      return () => { up[s.name]--; again.delete(render); reach(s, "cleanup"); };
    }, [s.name]);
    return s.kids.map(el);
  };
  const types = { One: component(), Two: component(), Fragment };
  const refs = new Map();
  function el(s) {
    const { kind, key, name } = s;
    if (kind === "One" || kind === "Two") return h(types[kind], { key, s });
    if (kind === "Fragment") return h(Fragment, { key }, s.kids.map(el));
    if (s.act && !refs.has(s)) refs.set(s, w => reach(s, w ? "set" : "cleared"));
    const props = { key, ref: s.act ? refs.get(s) : held[s.ref] || shared[s.ref - 4], hidden: s.hidden || undefined };
    if (acts && s.act && s.act.when === "prop") props.pad = { valueOf: () => { reach(s, "prop"); return 0; } };
    if (kind === "label" || kind === "button" && !s.kids.length) return h(kind, props, name);
    if (kind === "tab") props.name = name;
    if (kind === "tabview") props.value = s.value;
    return h(kind, props, s.kids.map(el));
  }
  // A button that has had text keeps an empty label.
  const shape = w => [w.tag, w.props.text || w.props.name, !!w.props.hidden, w.tag === "tabview" && w.value(),
                      w.kids.filter(k => !(w.tag === "button" && k.tag === "label" && !k.props.text)).map(shape)];
  return {
    ...env, again,
    calls: () => calls, last: () => last, late: () => late,
    show(specs) { last = specs; quiet = false; serial++; if (tree) tree.update(specs.map(el)); else tree = render(specs.map(el)); },
    quit() { acts = quiet = false; tree.unmount(); },
    state: () => JSON.stringify([shape(env.screen), Object.entries(up).filter(([, n]) => n).sort(), held.map(r => r.current && shape(r.current))]),
  };
}

it("whatever calls .update() or .unmount() in a random tree, the last call has the last word", () => reporting(async errors => {
  let calls = 0, twins = 0;
  for (let seed = 0; seed < 600; seed++) {
    const pick = randomly(seed), world = randomWorld(true);
    world.show(randomKids(pick, 3, 0));
    for (let step = 0; step < 4; step++) {
      const again = [...world.again];
      if (again.length && pick(4)) for (let i = pick(2); i >= 0; i--) again[pick(again.length)]();
      else world.show(randomKids(pick, 3, 2));
      await settle();
      const want = randomWorld(false);
      want.show(world.last());
      eq([world.state(), world.late()], [want.state(), 0], `seed ${seed}, step ${step}`);
      const others = errors.splice(0).filter(e => !/^\[ui\] \S.* has more than one <\w+> with the key "k\d"$/.test(e) || !++twins);
      eq(others, [], `errors with seed ${seed}, step ${step}`);
    }
    calls += world.calls();
    world.quit();
    eq([alive(world.stats), world.again.size], [0, 0], `left with seed ${seed}`);
  }
  ok(calls > 500 && twins > 300, `only ${calls} calls, and ${twins} keys that were there twice`);
}));

for (const around of [true, false]) it(`a widget that goes takes ${around ? "one inside it, with a tree in there," : "a tree in it"} along in one go`, () => reporting(async errors => {
  const { ui, lv, timers } = fresh();
  const { h, render, useInterval } = ui;
  const deleted = [], refs = [];
  let pane;
  function Inner() {
    useInterval(() => {}, 1000);
    return h("obj", { ref: w => { if (w) watch(w, "inner"); else refs.push("inner"); } }, h("label", null, "in"));
  }
  const watch = (w, name) => { const del = w.delete; w.delete = () => { deleted.push(name); return del(); }; };
  const inside = h("obj", { ref: w => { if (w) { pane = w; watch(w, "pane"); } else refs.push("pane"); } });
  const tree = render(around ? h("obj", { ref: w => { if (w) watch(w, "outer"); } }, inside) : inside);
  render(h(Inner), pane);
  pane.clean();
  lv.label(pane, { text: "the app's own" });
  tree.update(null);
  eq([deleted, refs, timers.size, errors], [[around ? "outer" : "pane"], ["inner", "pane"], 0, []]);
}));

it("a function ref can render into its own widget again with every render of the tree", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { log, Part } = logged(ui);
  const { h, render } = ui;
  const at = n => h("obj", { ref: w => { if (w) render(h(Part, { name: "in" + n }), w); } });
  const tree = render(at(1));
  tree.update(at(2));
  eq(dump(), 'obj\n  obj\n    label "in20"\n');
  eq(log, ["up in1", "down in1 0", "up in2"]);
  eq(errors, [], "errors");
}));

it("a render() that throws has unmounted the old tree, once, and leaves the parent empty", () => reporting(async errors => {
  const { ui, dump, timers } = fresh();
  const { log, Part } = logged(ui);
  const { h, render } = ui;
  function Bad() { throw new Error("nope"); }
  const throws = () => {
    let caught = "";
    try { render([h("label", null, "part"), h(Bad)]); } catch (e) { caught = e.message; }
    eq([caught, dump()], ["nope", ""]);
  };
  const old = render(h(Part, { name: "a" }));
  throws();
  eq([log, timers.size], [["up a", "down a 0"], 0]);
  old.update(h("label", null, "late"));
  eq(dump(), "", "the old handle does nothing");
  const tree = render(null);
  tree.unmount();
  throws();
  tree.update(h("label", null, "back"));
  eq(dump(), 'label "back"\n', "the failed tree does not hold the parent");
  eq(errors, [], "errors");
}));

it("a parent that takes no widgets, or is gone, is refused, and nothing is held for it", () => {
  const { ui, lv, dump } = fresh();
  const { h, render } = ui;
  const gone = lv.obj(lv.screen());
  gone.delete();
  render(h("label", null, "up"), lv.obj(lv.screen()));
  for (const parent of [lv.roller(lv.screen()), gone]) for (let i = 0; i < 2; i++) {
    let threw = "";
    try { render(h("label", null, "x"), parent); } catch (e) { threw = e.message; }
    ok(/made of|deleted/.test(threw), threw);
  }
  ok(dump().includes('"up"'), dump());
});

// ---------------------------------------------------------------- what a render goes over

// An element whose props tell `log` of each time they are gone over ("keys") and of each one
// that is read.
function watchedEl(el, log) {
  return { ...el, props: new Proxy(el.props, {
    ownKeys(to) { log.push("keys"); return Reflect.ownKeys(to); },
    getPrototypeOf(to) { log.push("inherited"); return Reflect.getPrototypeOf(to); },
    get(to, k) { log.push(k); return to[k]; },
  }) };
}

const handlersAsked = log => log.filter(k => /^on[A-Z]/.test(k));

// The runtime with the calls of some of its own functions counted in `calls`. A function of the
// file is a variable like any other, so one that counts can take its place behind it.
function counted(...names) {
  const env = makeLv(), calls = {};
  const swap = names.map(n => `{ const real = ${n}; calls.${n} = 0; ${n} = (...a) => { calls.${n}++; return real(...a); }; }`);
  const load = new Function("lv", "calls", readFileSync("app/lib/ui.js", "utf8") + `\n;${swap.join("\n")}\nreturn UI;`);
  const ui = load(env.lv, calls);
  return { ...env, ui, during(what) { for (const n of names) calls[n] = 0; what(); return { ...calls }; } };
}

// How often `what` calls these methods of any array.
function arrayCalls(names, what) {
  const calls = {}, real = {};
  for (const n of names) {
    calls[n] = 0;
    real[n] = Array.prototype[n];
    Array.prototype[n] = function (...a) { calls[n]++; return real[n].apply(this, a); };
  }
  try { what(); } finally { for (const n of names) Array.prototype[n] = real[n]; }
  return calls;
}

it("an update goes over the props of a widget once, and over the last ones only if some are missing", () => {
  for (const first of [true, false]) for (let [what, next, newKeys, oldKeys] of [
    ["nothing changes", { x: 1, hidden: true, text: "a" }, 1, 0],
    ["one prop changes", { x: 2, hidden: true, text: "a" }, 1, 0],
    ["a prop is new", { x: 1, hidden: true, text: "a", y: 3 }, 1, 0],
    ["a prop goes", { x: 1, text: "a" }, 1, 1],
    ["a prop becomes null", { x: 1, hidden: null, text: "a" }, 1, 1],
  ]) {
    what += first ? ", in the first update" : ", in a later one";
    const { ui } = fresh(), { h, render } = ui;
    const old = [], now = [], props = { x: 1, hidden: true, text: "a", w: undefined };
    const tree = render(watchedEl(h("label", props), old));
    if (!first) tree.update(watchedEl(h("label", props), old));
    old.length = 0;
    tree.update(watchedEl(h("label", next), now));
    eq([now, old].map(log => log.filter(k => k === "keys").length), [newKeys, oldKeys], what);
    eq(now.filter(k => k === "inherited"), [], what + ": what they inherit is looked for");
    eq(handlersAsked(now), [], what + ": handlers asked for on a widget that has none");
    if (what.startsWith("nothing changes")) eq(now.filter(k => k === "x" || k === "hidden"), ["x", "hidden"], "each is read once");
  }
});

it("a handler that stays the same is read once by an update, and no other is asked for", () => {
  const { h, render } = fresh().ui;
  const onClick = () => {}, onChange = () => {}, log = [];
  for (const [tag, props] of [["button", { onClick }], ["slider", { value: 3, onChange }], ["slider", { value: 3 }]]) {
    const tree = render(h(tag, props));
    for (const fn of [onClick, () => {}]) {   // one that differs is bound already, and then it is the one that stays
      const next = "onClick" in props ? { onClick: fn } : props;
      tree.update(h(tag, next));
      log.length = 0;
      tree.update(watchedEl(h(tag, next), log));
      eq(handlersAsked(log), Object.keys(props).filter(k => k !== "value"), tag);
    }
  }
});

it("children that stay as they are cost no Map", () => {
  const { lv } = makeLv();
  let maps = 0;
  const counting = class extends Map { constructor() { super(); maps++; } };
  const { h, render } = new Function("lv", "Map", readFileSync("app/lib/ui.js", "utf8") + "\n;return UI;")(lv, counting);
  const list = n => h("list", null, Array.from({ length: n }, (_, i) => h("row", { key: i }, "r" + i)), "text");
  const tree = render(list(5));
  tree.update(list(5));
  maps = 0;
  tree.update(list(5));
  eq(maps, 0, "the same children");
  tree.update(list(6));
  ok(maps > 0, "one more is looked up");
});

it("children that stay as they are are not looked for, and a widget without any has none compared", () => {
  const { ui, during } = counted("diffKids"), { h, render } = ui;
  const tree = n => h("list", null, Array.from({ length: n }, (_, i) => h("row", { key: i }, "r" + i)), h("obj", {}), h("label", {}));
  const root = render(tree(3)), looks = ["some", "indexOf"];
  eq(arrayCalls(looks, () => root.update(tree(3))), { some: 0, indexOf: 0 }, "the same children");
  eq(during(() => root.update(tree(3))), { diffKids: 2 }, "those of the root and of the list");
  const more = arrayCalls(looks, () => root.update(tree(4)));
  ok(more.some > 0 && more.indexOf > 0, "one more is looked up");
});

// An element of h() inherits from what it was given as __proto__, and one that an app puts
// together itself from whatever that one likes.
it("an update finds the props that an element inherits", () => {
  for (const made of ["h()", "the app"]) {
    const { ui, screen } = fresh(), { h, render } = ui;
    const el = (up, own) => made === "h()" ? h("obj", { ["__proto__"]: up, ...own }) : { ...h("obj", {}), props: Object.assign(Object.create(up), own) };
    const root = render(el({ x: 1, hidden: true }, { y: 1 })), { props } = screen.kids[0];
    eq([props.x, props.y, props.hidden], [1, 1, true], made + ", the mount");
    root.update(el({ x: 2, hidden: true }, { y: 1 }));
    eq([props.x, props.y, props.hidden], [2, 1, true], made + ", another value");
    root.update(el({ x: 2 }, { y: 1 }));
    eq([props.x, props.y, props.hidden], [2, 1, false], made + ", one that goes");
  }
});

it("an Object.keys() that the app puts in place of the engine's is not given the props by an update", () => {
  const { ui } = fresh(), { h, render } = ui;
  const root = render(h("slider", { value: 1 })), next = h("slider", { value: 2 }), real = Object.keys;
  let calls = 0;
  Object.keys = o => { if (o === next.props) calls++; return real(o); };   // the mock has it too
  try { root.update(next); } finally { Object.keys = real; }
  eq(calls, 0);
});

// docs/ui-runtime.md says that only a handler can be put into an element that was given, because
// how many props the last render had is counted as it is given.
it("a prop that the app puts into an element it has given already is taken for one it had", () => {
  for (const first of [true, false]) {
    const { ui, screen } = fresh(), { h, render } = ui;
    const at = (first ? "the first" : "a later") + " update";
    let last = h("obj", { hidden: true });
    const root = render(last), { props } = screen.kids[0];
    if (!first) root.update(last = h("obj", { hidden: true }));
    last.props.x = 1;
    root.update(h("obj", { x: 1 }));
    eq([props.x, props.hidden], [undefined, true], at + ": neither is seen");
    root.update(h("obj", { x: 2 }));
    eq([props.x, props.hidden], [2, true], at + ": only another value is");
  }
});

it("h() copies an object literal without looking for props that it inherits", () => {
  const { h } = fresh().ui, log = [];
  const watched = props => new Proxy(props, {
    ownKeys(to) { log.push("keys"); return Reflect.ownKeys(to); },
    getPrototypeOf(to) { log.push("inherited"); return Reflect.getPrototypeOf(to); },
  });
  eq(h("label", watched({ x: 1, text: "a" })).props, { x: 1, text: "a" }, "the props");
  eq(log.splice(0), ["inherited", "keys"], "a literal is asked whether it is one, and then for its own");
  eq(h("label", watched({ __proto__: { x: 1 }, text: "a" })).props, { text: "a", x: 1 }, "with what it inherits");
  eq(log.slice(0, 3), ["inherited", "keys", "inherited"], "any other is asked for both");
});

it("the handlers of a widget are bound once, and gone over again only for one that differs", () => {
  const { ui, during } = counted("bindEvents", "updateEvents"), { h, render } = ui;
  const on = () => {}, tree = (...fns) => fns.map(onClick => h("button", { onClick }));
  let root;
  eq(during(() => { root = render([...tree(on, on), h("obj", {})]); }), { bindEvents: 2, updateEvents: 0 }, "the mount");
  eq(during(() => root.update([...tree(on, on), h("obj", {})])), { bindEvents: 0, updateEvents: 0 }, "the first update");
  eq(during(() => root.update([...tree(on, () => {}), h("obj", {})])), { bindEvents: 0, updateEvents: 1 }, "another handler");
  eq(during(() => root.update([...tree(on, () => {}), h("obj", { onClick: on })])), { bindEvents: 1, updateEvents: 2 }, "a first one");
});

it("a text that is a string is not converted, and nor is a placeholder that stays", () => {
  const env = makeLv();
  let strings = 0;
  const counting = v => { strings++; return String(v); };
  const { h, render } = new Function("lv", "String", readFileSync("app/lib/ui.js", "utf8") + "\n;return UI;")(env.lv, counting);
  const tree = (text, placeholder) => [h("label", { text }), h("textarea", { placeholder })];
  const root = render(tree("a", "x"));
  strings = 0;
  root.update(tree("b", "x"));
  eq([strings, env.screen.kids[0].props.text], [0, "b"], "a string");
  root.update(tree(3, "x"));
  ok(strings > 0, "a number is converted");
  strings = 0;
  root.update(tree("b", "y"));
  ok(strings > 0, "another placeholder is");
});

it("a new text or placeholder alone is not searched for objects", () => {
  const { ui, screen, during } = counted("guard"), { h, render } = ui;
  const tree = (text, placeholder, pad) => [h("label", { text, pad }), h("textarea", { placeholder, pad })];
  const root = render(tree("a", "x", 1));
  eq(during(() => root.update(tree("b", "y", 1))), { guard: 0 }, "one of each");
  eq(during(() => root.update(tree("c", "z", 2))), { guard: 2 }, "with a prop of the app's");
  eq(screen.kids.map(w => [w.props.pad, w.props.text, w.props.placeholder]), [[2, "c", undefined], [2, undefined, "z"]], "and all of it is there");
});

it("a prop goes back when another takes its place, and when as many come as go", () => {
  const { update, patches } = mountTag("obj", { hidden: true });
  update({ hidden: true });
  update({ x: 5 });
  eq(patches, [{ tag: "obj", keys: ["hidden", "x"] }], "one for one");
  update({ hidden: true, y: 1 });
  eq(patches, [{ tag: "obj", keys: ["hidden", "x", "y"] }], "one for two");
  update({ x: 2, y: undefined, gap: null });
  eq(patches, [{ tag: "obj", keys: ["hidden", "x", "y"] }], "and some that are none");
});

// Reading a prop that was not given comes to what every object has under that name.
it("a name that every object has does not hide a prop that goes", () => {
  Object.defineProperty(Object.prototype, "inherited", { configurable: true, writable: true, value: 7 });
  try {
    for (const [what, more] of Object.entries({
      "toString": { toString: 1 }, "the same value": { inherited: 7 }, "another value": { inherited: 8 },
      "both": { toString: Object.prototype.toString, inherited: 7 },
    })) for (const [from, to] of [[{}, more], [more, {}]]) for (const first of [false, true]) {
      const { update, patches } = mountTag("obj", { hidden: true, ...from });
      if (!first) update({ hidden: true, ...from });
      update(to);
      eq(patches.map(p => p.keys.includes("hidden")), [true], `${what}, ${to === more ? "new" : "old"}${first ? ", in the first update" : ""}`);
    }
  } finally {
    delete Object.prototype.inherited;
  }
});

// Those names are in no table of the runtime's, so such a prop is like any other that no widget has.
it("a prop that is called as something every object has is sent, and is taken for no handler", () => {
  for (const name of ["toString", "constructor", "hasOwnProperty", "valueOf", "__proto__"]) {
    const { ui, lv, screen } = fresh(), { h, render } = ui;
    const made = [], log = [], make = lv.obj;
    lv.obj = (on, props) => { made.push({ ...props }); return make(on, props); };
    // h() gives no element a prop of its own called __proto__, so the props are put in here.
    const el = v => watchedEl({ ...h("obj", {}), props: { x: 1, [name]: v } }, log);
    const root = render(el(5)), w = screen.kids[0], sent = [], set = w.set;
    w.set = props => { sent.push({ ...props }); return set(props); };
    for (const [what, v, expected] of [["the same", 5, []], ["another", 6, [{ [name]: 6 }]]]) {
      root.update(el(v));
      eq(sent.map(Object.entries), expected.map(Object.entries), `${name}, ${what}`);
    }
    eq(made.map(Object.entries), [[["x", 1], [name, 5]]], `${name}, what the maker is given`);
    eq(handlersAsked(log), [], `${name}, no handler is asked for`);
  }
});

it("a tag that is called as something every object has is an unknown element", () => {
  for (const tag of ["toString", "constructor", "__proto__"]) {
    const { h, render } = fresh().ui;
    let said = null;
    try { render(h(tag, {})); } catch (e) { said = e.message; }
    eq(said, `unknown element <${tag}>`, tag);
  }
});

// A function that an app gives every object is a prop of every element, with the value that
// every object has. The first update after a mount has no count of the last props to go by.
it("a function that every object has hides neither a prop nor a handler that goes, in any update", () => {
  Object.prototype.helper = function () {};
  try {
    for (const first of [true, false]) {
      const { ui, screen, fire, patches } = fresh(), { h, render } = ui;
      const seen = [], at = first ? "the first update" : "a later update";
      const tree = render([h("button", { onClick: () => seen.push("click") }), h("obj", { hidden: true })]);
      if (!first) tree.update([h("button", { onClick: () => seen.push("click") }), h("obj", { hidden: true })]);
      patches.length = 0;
      tree.update([h("button", {}), h("obj", {})]);
      fire(screen.kids[0], "click");
      eq([seen, patches.map(p => p.keys)], [[], [["hidden"]]], at);
    }
  } finally {
    delete Object.prototype.helper;
  }
});

it("h() takes the props that an object inherits and one called __proto__, and leaves the object alone", () => {
  const { ui, dump } = fresh();
  const { h, render } = ui;
  const base = { text: "inherited" }, own = JSON.parse('{ "w": 5, "__proto__": { "text": "under proto" } }');
  render([h("label", Object.create(base)), h("label", own), h("label", new (class { text = "of a class"; })()), h("label", null), h("label")]);
  eq(dump(), 'label "inherited"\nlabel "under proto"\nlabel "of a class"\nlabel ""\nlabel ""\n');
  const props = { w: 5 }, el = h("obj", props, "kid");
  props.w = 6;
  eq([props, el.props.w], [{ w: 6 }, 5], "the app's object and the element's");
  let reads = 0;
  eq([h("obj", { get w() { return ++reads; } }).props.w, reads], [1, 1], "a getter is read once");
});

// Each render gives the element the app holds, which it writes to in between.
it("a handler that the app puts into an element it has given already is the one that is called", () => {
  const { ui, screen, fire } = fresh();
  const { h, render } = ui;
  const seen = [], on = name => () => seen.push(name), click = () => fire(screen.kids[0], "click");
  const el = h("button", { onClick: on("a") }), tree = render(el);
  tree.update(el);
  el.props.onClick = on("b");
  tree.update(el);
  click();
  delete el.props.onClick;
  tree.update(el);
  click();
  eq(seen, ["b"], "in the same element");
  const c = on("c");
  tree.update(h("button", { onClick: on("x") }));
  const last = h("button", { onClick: on("y") });
  tree.update(last);
  last.props.onClick = c;
  tree.update(h("button", { onClick: c }));
  click();
  eq(seen, ["b", "c"], "in the one before");
});

it("a handler that the board would not take is given to it again by the next render", () => reporting(async errors => {
  for (const [tag, props] of [["button", { onClick: () => {} }], ["slider", { value: 3 }]]) {
    const { ui, screen } = fresh();
    const { h, render } = ui;
    const tree = render(h(tag, {})), w = screen.kids[0], real = w.on;
    tree.update(h(tag, {}));
    w.on = () => { throw new RangeError("no room"); };
    for (let i = 0; i < 2; i++) {
      let said = null;
      try { tree.update(h(tag, props)); } catch (e) { said = e.message; }
      eq(said, "no room", `${tag}, render ${i}`);
    }
    w.on = real;
    tree.update(h(tag, props));
    eq(Object.values(w.handlers).map(l => l.length), [1], tag);
  }
  eq(errors, []);
}));

it("the last props of a widget are those of the .update() that had the last word", () => {
  const { ui, screen, fire } = fresh();
  const { h, render } = ui;
  const seen = [], inner = { current: null }, outer = { current: null };
  const tree = render(h("obj", { w: 1, pad: 1 }));
  tree.update(h("obj", { w: 1, pad: 1 }));
  const pad = { valueOf() { tree.update(h("obj", { w: 9, pad: 1, ref: inner, onClick: () => seen.push("inner") })); return 2; } };
  tree.update(h("obj", { w: 5, pad, ref: outer, onClick: () => seen.push("outer") }));
  fire(screen.kids[0], "click");
  eq([screen.kids[0].props.w, seen], [9, ["inner"]], "what that one gave");
  eq([inner.current === screen.kids[0], outer.current], [true, null], "and the refs");
  tree.update(h("obj", { w: 5, pad: 1 }));
  eq([screen.kids[0].props.w, screen.kids[0].props.pad], [5, 1], "and what comes after it");
});

it("a string becomes a label of its own where an element was, and the other way round", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const tree = render(h("obj", null, "a", h("label", { text: "b" }))), box = screen.kids[0], was = [...box.kids];
  tree.update(h("obj", null, "c", h("label", { text: "d" })));
  eq(box.kids.map((w, i) => [w === was[i], w.props.text]), [[true, "c"], [true, "d"]], "each in its place");
  tree.update(h("obj", null, h("label", { text: "e" }), "f"));
  eq(box.kids.map(w => [was.includes(w), w.props.text]), [[false, "e"], [false, "f"]], "changed over");
  for (const next of [h("label", { text: "g" }), "h"]) {
    tree.update(h("obj", null, next));
    const [w] = box.kids;
    tree.update(h("obj", null, next === "h" ? h("label", { text: "i" }) : "i"));
    eq([box.kids[0] === w, box.kids[0].props.text], [false, "i"], "an only child");
  }
});

it("keys that two siblings share are reported by each render after a first render() had them", () => reporting(async errors => {
  const { h, render } = fresh().ui;
  const two = () => [h("led", { key: "k" }), h("led", { key: "k" })];
  const tree = render(two());
  eq(errors.splice(0), [twice("the root", "<led>", "k")], "render()");
  for (let i = 0; i < 2; i++) {
    tree.update(two());
    eq(errors.splice(0), [twice("the root", "<led>", "k")], "update " + i);
  }
  tree.update([h("led", { key: "k" }), h("led", { key: "l" })]);
  eq(errors, [], "and not once they differ");
}));

// What the C layer is given, by every way there is, since it asks that for keys the app did not give.
it("what holds the props of a maker or a .set() inherits nothing, and has an object in none of its places", () => {
  const { ui, lv } = fresh();
  const { h, render } = ui;
  const sent = [], look = p => { sent.push(p); return p; };
  const spied = w => {
    const { set, add, addTab } = w;
    w.set = p => set(look(p));
    w.add = (...a) => spied(add(...a));
    w.addTab = (...a) => spied(addTab(...a));
    return w;
  };
  for (const tag of ["list", "tabview", "obj", "bar"]) {
    const make = lv[tag];
    lv[tag] = (on, p) => spied(make(on, look(p)));
  }
  const range = [null, 9], n = { valueOf: () => 4 }, f = Object.assign(() => {}, { valueOf: () => 4 });
  const at = (pad, w) => [h("list", null, h("row", { pad, w, text: "a" })), h("tabview", null, h("tab", { name: "t", pad, w })), h("obj", { pad, w }), h("bar", { range, pad, w })];
  const tree = render(at(n, f));
  const made = sent.splice(0);
  tree.update(at(5, 6));
  const plain = sent.splice(0);
  tree.update(at(n, f));
  eq([made.length, plain.length, sent.length], [6, 4, 4], "how many were sent");
  const label = lv.label, field = lv.textarea, alone = [];
  const kept = make => (on, p) => { const w = make(on, p), { set } = w; w.set = p => { alone.push(p); return set(p); }; return w; };
  lv.label = kept(label);
  lv.textarea = kept(field);
  const texts = t => [h("label", { text: t }), h("textarea", { placeholder: t })];
  tree.update(texts("a"));
  tree.update(texts("b"));
  eq(alone.map(p => ({ ...p })), [{ text: "b" }, { placeholder: "b" }], "a text and a placeholder alone");
  for (const p of [...made, ...plain, ...sent, ...alone]) {
    eq(Object.getPrototypeOf(p), null, "what it inherits from");
    for (const k of Object.keys(p)) ok(![range, n, f].includes(p[k]), `${k} is the app's own object`);
  }
  eq([made.find(p => p.range).range[0], sent.map(p => +p.pad), sent.map(p => +p.w)], [null, [4, 4, 4, 4], [4, 4, 4, 4]], "what is read from them");
});

// ---------------------------------------------------------------- controlled inputs

// Per input: where it starts, what a person changes it to, and a third value for a
// handler to store instead.
const INPUTS = {
  slider: [10, 40, 25], arc: [10, 40, 25], switch: [false, true, false], checkbox: [false, true, false],
  roller: [0, 2, 1], dropdown: [0, 2, 1], textarea: ["a", "ab", "AB"],
  tabview: [0, 2, 1],
};

// Its children, for a tag that needs some to have a value.
const partsOf = (h, tag) => tag === "tabview" ? ["x", "y", "z"].map(name => h("tab", { name })) : [];

const person = (env, w, v) => (w.tag === "tabview" ? env.goToTab : env.change)(w, v);

// Mounts <tag>, with the calls it gets from then on in `calls`: "read", and "write"
// for a value however it is sent. `props` is asked on every render with the state.
function mountInput(tag, props) {
  const env = fresh();
  const { h, render, useState } = env.ui;
  const it = { ...env, calls: [], renders: 0 };
  render(h(function Input() {
    const [v, set] = useState(INPUTS[tag][0]);
    it.set = set;
    it.renders++;
    return h(tag, { options: ["x", "y", "z"], ...props(v, set) }, ...partsOf(h, tag));
  }));
  const w = it.w = env.screen.kids[0];
  const { value, set } = w;
  w.value = (...v) => { it.calls.push(v.length ? "write" : "read"); return value(...v); };
  w.set = p => { if (p.value !== undefined) it.calls.push("write"); return set(p); };
  it.shown = () => value();
  it.by = async v => { it.calls.length = 0; person(env, w, v); await settle(); return it.shown(); };
  it.writes = () => it.calls.filter(c => c === "write").length;
  return it;
}

// What a handler does with a change, then what a controlled input shows after it and
// how many times it is written. `other` is the value no person chose.
const HANDLERS = {
  "none": [undefined, "first", 1],
  "sets nothing": [() => () => {}, "first", 1],
  "sets what the state is": [(set, first) => () => set(first), "first", 1],
  "stores the value": [set => e => set(e.value), "typed", 0],
  "stores another": [(set, first, other) => () => set(other), "other", 1],
  "sets two, the last of them the value": [(set, first, other) => e => { set(other); set(e.value); }, "typed", 0],
  "sets two, the last of them the state": [(set, first, other) => () => { set(other); set(first); }, "first", 1],
  "throws": [() => () => { throw new Error("nope"); }, "first", 1],
  "stores the value and throws": [set => e => { set(e.value); throw new Error("nope"); }, "typed", 0],
};

it("a controlled input shows its prop after a change, and any other what a person did", async () => {
  for (const tag in INPUTS) {
    const [first, typed, other] = INPUTS[tag];
    for (const [does, [handler, shows, writes]] of Object.entries(HANDLERS)) {
      for (const from of ["value", "defaultValue"]) {
        const name = `${tag}, ${from}, a handler that ${does}`;
        const it = mountInput(tag, (v, set) =>
          ({ [from]: from === "value" ? v : first, onChange: handler && handler(set, first, other) }));
        eq(it.shown(), first, `${name}: at first`);
        // The mock raises `change` in the test, which is where a throw ends up.
        try { await it.by(typed); } catch (e) { ok(does.includes("throws"), `${name}: threw ${e}`); }
        await settle();
        const want = from === "defaultValue" ? [typed, 0] : [{ first, typed, other }[shows], writes];
        eq([it.shown(), it.writes()], want, `${name}: shown and written`);
      }
    }
  }
});

it("a declined change is undone before the handler's caller goes on", () => {
  // LVGL draws the next frame before the promise queue is drained.
  const it = mountInput("slider", v => ({ value: v, onChange: () => {} }));
  it.change(it.w, 40);
  eq(it.shown(), 10, "with no promise run yet");
});

it("a change that is stored is not undone and done again", async () => {
  for (const via of ["the handler", "an effect"]) {
    const { ui, screen, change } = fresh();
    const { h, render, useState, useEffect } = ui;
    render(h(function Field() {
      const [text, setText] = useState("a");
      const [draft, setDraft] = useState("a");
      useEffect(() => setText(draft), [draft]);
      return h("textarea", { value: text, onChange: e => (via === "the handler" ? setText : setDraft)(e.value) });
    }));
    const w = screen.kids[0], { value, set } = w;
    const written = [];
    w.value = (...v) => { written.push(...v); return value(...v); };
    w.set = p => { written.push(p.value); return set(p); };
    change(w, "ab");
    await settle();
    eq([value(), written], ["ab", []], `by ${via}: the cursor is left where it was`);
  }
});

it("a drag costs a controlled input one read a step more than a free one", async () => {
  const drag = async props => {
    const it = mountInput("slider", props);
    const counts = { read: 0, write: 0 };
    for (let v = 11; v <= 60; v++) {
      await it.by(v);
      for (const c of it.calls) counts[c]++;
    }
    return { ...counts, renders: it.renders - 1 };
  };
  eq(await drag((v, set) => ({ defaultValue: 10, onChange: () => {} })), { read: 50, write: 0, renders: 0 }, "free");
  eq(await drag((v, set) => ({ value: v, onChange: e => set(e.value) })), { read: 100, write: 0, renders: 50 }, "stored");
  eq(await drag((v, set) => ({ value: v, onChange: () => {} })), { read: 100, write: 50, renders: 0 }, "declined");
});

it("a free input asks for nothing after a change, and a declined one for no promise", async () => {
  const real = Promise.resolve;
  let asked = 0;
  const count = async (props, v) => {
    const it = mountInput("slider", props);
    asked = 0;
    Promise.resolve = (...a) => { asked++; return real.apply(Promise, a); };
    try { it.change(it.w, v); } finally { Promise.resolve = real; }
    await settle();
    return asked;
  };
  eq(await count(() => ({ defaultValue: 10, onChange: () => {} }), 40), 0, "free");
  eq(await count(v => ({ value: v, onChange: () => {} }), 40), 0, "declined");
  eq(await count((v, set) => ({ value: v, onChange: e => set(e.value) }), 40), 1, "stored: the render's own");
});

it("an input that goes away in its own handler is left alone", async () => {
  await reporting(async errors => {
    for (const how of ["state", "update"]) {
      const { ui, screen, change, dump } = fresh();
      const { h, render, useState } = ui;
      let root;
      function App() {
        const [on, setOn] = useState(true);
        const gone = () => (how === "state" ? setOn(false) : root.update(null));
        return on ? h("slider", { value: 1, onChange: gone }) : null;
      }
      root = render(h(App));
      change(screen.kids[0], 9);
      await settle();
      eq([dump(), errors], ["", []], `by ${how}`);
    }
  });
});

it("a widget the app deleted itself is reported, and the next one is still put back", async () => {
  await reporting(async errors => {
    const { ui, screen, change } = fresh();
    const { h, render, useState } = ui;
    render(h(function App() {
      const [n, setN] = useState(0);
      return [h("slider", { value: 1, onChange: () => setN(n + 1) }),
              h("slider", { value: 2, onChange: e => { setN(n + 1); e.target.delete(); } })];
    }));
    const [a, b] = screen.kids;
    change(a, 9);
    change(b, 9);
    await settle();
    eq([a.value(), errors], [1, ["[ui] <slider> could not be put back: TypeError: widget has been deleted"]]);
  });
});

it("a render that throws leaves the input on the prop it last rendered", async () => {
  await reporting(async errors => {
    const it = mountInput("slider", (v, set) => {
      if (v === 40) throw new Error("not 40");
      return { value: v, onChange: e => set(e.value) };
    });
    eq(await it.by(40), 10, "back where it was");
    eq(errors, ["[ui] <Input> failed to render: Error: not 40"]);
    eq(await it.by(41), 41, "and the next one is stored");
  });
});

it("value can come and go between renders", async () => {
  for (const tag in INPUTS) {
    const [first, typed] = INPUTS[tag];
    const env = fresh();
    const { ui, screen, stats } = env, change = (w, v) => person(env, w, v);
    const { h, render } = ui;
    const props = p => h(tag, { options: ["x", "y", "z"], ...p }, ...partsOf(h, tag));
    const root = render(props({ defaultValue: first }));
    const w = screen.kids[0];
    eq(stats.handlers, 0, `${tag}: a free one without a handler has nothing to listen for`);
    change(w, typed);
    eq(w.value(), typed, `${tag}: free`);
    root.update(props({ defaultValue: first }));
    eq(w.value(), typed, `${tag}: a render leaves it alone`);
    root.update(props({ value: first }));
    eq(w.value(), first, `${tag}: the prop applies when it appears`);
    change(w, typed);
    eq(w.value(), first, `${tag}: and holds, though it had no handler to begin with`);
    for (const none of [{ defaultValue: typed }, { value: null }, { value: undefined }]) {
      root.update(props({ value: first }));
      root.update(props(none));
      eq(w.value(), first, `${tag}: it stays there when the prop goes, whatever defaultValue is`);
      change(w, typed);
      eq(w.value(), typed, `${tag}: and is free again`);
    }
    eq(stats.handlers, 1, `${tag}: listened to once`);
  }
});

it("a value that goes in the handler's own render sets the input free", async () => {
  const { ui, screen, change } = fresh();
  const { h, render, useState } = ui;
  render(h(function App() {
    const [held, setHeld] = useState(true);
    return h("slider", { value: held ? 10 : undefined, onChange: () => setHeld(false) });
  }));
  change(screen.kids[0], 40);
  await settle();
  eq(screen.kids[0].value(), 40);
});

it("value decides over defaultValue, and defaultValue does nothing on other tags", () => {
  const { ui, screen, stats } = fresh();
  const { h, render } = ui;
  render([h("slider", { value: 3, defaultValue: 7 }), h("slider", { value: null, defaultValue: 7 }),
          h("bar", { defaultValue: 7 }), h("bar", { value: 7 }), h("led", { value: true })]);
  eq(screen.kids.map(w => w.value()), [3, 7, 0, 7, true]);
  ok(screen.kids.every(w => !("defaultValue" in w.props)), "it is not sent to the board");
  eq(stats.handlers, 1, "only the controlled input is listened to");
});

it("a tabview is on the tab its value names once the tabs of the same render are there", () => {
  const { ui, screen, dump, goToTab, shownTab, stats } = fresh();
  const { h, render } = ui;
  const at = (names, props) => h("tabview", { onChange: () => {}, ...props }, [...names].map(n => h("tab", { key: n, name: n })));
  const root = render(at("abc", { value: 2 }));
  const shown = () => screen.kids[0].kids.map(k => k === shownTab(screen.kids[0]) ? `[${k.props.name}]` : k.props.name).join("");
  eq(shown(), "ab[c]", "mounted");
  for (const [names, value, want] of [
    ["abcd", 3, "abc[d]"], ["bcd", 2, "bc[d]"], ["bcd", 0, "[b]cd"], ["cd", 0, "[c]d"], ["cde", 0, "[c]de"], ["de", 1, "d[e]"],
    ["d", 1, "[d]"], ["de", 1, "d[e]"], ["defg", 9, "def[g]"], ["defgh", 9, "defg[h]"], ["xy", 1, "x[y]"], ["yx", 1, "y[x]"],
  ]) {
    root.update(at(names, { value }));
    eq(shown(), want, `${names}, ${value}`);
  }
  goToTab(screen.kids[0], 0);
  eq(shown(), "y[x]", "a person's pick is declined");
  const reads = [];
  const w = screen.kids[0], { value } = w;
  w.value = (...v) => { reads.push(v); return value(...v); };
  root.update(at("yx", { value: 1, bg: "#111111" }));
  eq(reads, [], "a render that leaves the tabs alone does not ask");
  root.update(at("yx", {}));
  goToTab(w, 0);
  reads.length = 0;   // the handler's own
  root.update(at("yxz", {}));
  eq([shown(), reads], ["[y]xz", []], "nor does one without a value, which leaves the pick");
});

it("a tabview the app deleted itself does not stop the render that changes its tabs", async () => {
  await reporting(async errors => {
    const { ui, screen } = fresh();
    const { h, render } = ui;
    const at = names => h("tabview", { value: 0 }, [...names].map(n => h("tab", { key: n, name: n })));
    const root = render(at("ab"));
    screen.kids[0].value = () => { throw new TypeError("widget has been deleted"); };
    root.update(at("b"));
    eq(errors, ["[ui] <tabview> could not be put back: TypeError: widget has been deleted"]);
  });
});

it("a higher maxLength brings back what the last one cut, and any other leaves the text alone", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const root = render(h("textarea", { value: "longer", maxLength: 4 }));
  const w = screen.kids[0], { set } = w;
  const written = [];
  w.set = p => { written.push(p.value); return set(p); };
  eq(w.value(), "long", "cut");
  for (const [maxLength, want, sent] of [[6, "longer", "longer"], [9, "longer", undefined], [2, "lo", undefined], [0, "longer", "longer"]]) {
    root.update(h("textarea", { value: "longer", maxLength }));
    eq([w.value(), written.pop()], [want, sent], `maxLength ${maxLength}`);
  }
  root.update(h("textarea", { maxLength: 3 }));
  eq([w.value(), written.pop()], ["lon", undefined], "one with no value has only what it holds");
  for (const none of [{}, { maxLength: null }]) {
    root.update(h("textarea", { value: "longer", maxLength: 4 }));
    root.update(h("textarea", { value: "longer", ...none }));
    eq([w.value(), written.pop()], ["longer", "longer"], `and with ${JSON.stringify(none)} there is no limit`);
  }
});

it("a field that is not one line any more has the line breaks of its value again", () => {
  const { ui, screen } = fresh();
  const { h, render } = ui;
  const root = render(h("textarea", { value: "a\nbc", maxLength: 9, oneLine: true }));
  const w = screen.kids[0], { set } = w;
  const written = [];
  w.set = p => { written.push(p.value); return set(p); };
  for (const more of [{}, { oneLine: null }, { oneLine: false }]) {
    root.update(h("textarea", { value: "a\nbcd", maxLength: 9, oneLine: true }));
    eq(w.value(), "abcd", "none in one line");
    root.update(h("textarea", { value: "a\nbcd", maxLength: 9, ...more }));
    eq([w.value(), written.pop()], ["a\nbcd", "a\nbcd"], JSON.stringify(more));
    root.update(h("textarea", { value: "a\nbcd", maxLength: 9, oneLine: true }));
    eq(written.pop(), undefined, "a text that shows as it is stays as it is");
    root.update(h("textarea", { value: "a\nbc", maxLength: 9, oneLine: true }));
  }
  root.update(h("textarea", { maxLength: 9, oneLine: true }));
  root.update(h("textarea", { maxLength: 9 }));
  eq([w.value(), written.pop()], ["abc", undefined], "one with no value has only what it holds");
});

it("a prop is compared as the board would convert it", async () => {
  for (const [tag, value] of [["textarea", 5], ["slider", 40.7], ["switch", 1], ["checkbox", "yes"], ["roller", "2"]]) {
    const it = mountInput(tag, () => ({ value }));
    await it.by(it.shown());
    eq(it.calls, ["read"], `${tag}: ${JSON.stringify(value)} is what it shows`);
  }
});

it("a bar, which nobody can change, is written without a look at it", async () => {
  const { ui, screen } = fresh();
  const root = ui.render(ui.h("bar", { value: 1 }));
  screen.kids[0].value = () => { throw new Error("read"); };
  root.update(ui.h("bar", { value: 2 }));
  eq(screen.kids[0].props.value, 2);
});

it("a new range does not leave an input or a bar off its prop", () => {
  for (const tag of ["slider", "arc", "bar"]) {
    const { ui, screen, patches } = fresh();
    const { h, render } = ui;
    const props = hi => h(tag, { range: [0, hi], value: 80 });
    const root = render(props(100));
    const at = hi => { root.update(props(hi)); return screen.kids[0].value(); };
    eq([at(50), at(100)], [50, 80], tag);
    patches.length = 0;
    at(100);
    eq(patches, [], `${tag}: an equal range sends nothing`);
  }
});

// ---------------------------------------------------------------- end to end

// The three pieces have been tested apart; this runs one of them all the way
// through. app/apps/tasks.js is what the board is actually given, straight off
// disk: the JSX transform's output, the bundled runtime, and the app, in the
// file the card holds. If any of the three drift, this is what notices.

const { ok: OK, bullet: BULLET } = makeLv().lv.symbol;

function runBuiltApp(path, files, { fs = makeFs(files), sys = makeSys(), console: out = console } = {}) {
  const env = makeLv();
  const src = readFileSync(path, "utf8");
  new Function("lv", "fs", "sys", "console", src)(env.lv, fs, sys, out);
  return { ...env, fs, sys };
}

// ---------------------------------------------------------------- leaving the app

it("leaving the app runs every cleanup once, while the widgets are there", async () => {
  const { ui, lv, sys, stats, timers } = leavable();
  const { h, render, useEffect, useInterval, useRef } = ui;
  const log = [];
  const Part = ({ name, children }) => {
    const w = useRef(null);
    useEffect(() => () => log.push(name + w.current.index()), []);
    useInterval(() => {}, 1000);
    return h("obj", { ref: w }, children);
  };
  const side = lv.obj(lv.screen()), pane = lv.obj(lv.screen());
  const gone = render(h(Part, { name: "gone" }), side);
  gone.unmount();
  const inside = { current: null };
  render([h(Part, { name: "a" }), h(Part, { name: "b" }, h("obj", { ref: inside }))], pane);
  render(h(Part, { name: "in b" }), inside.current);
  log.length = 0;
  const deleted = stats.deleted;
  sys.nextApp();
  eq(log, ["a0", "b1", "in b0"]);
  eq(inside.current, null, "refs are cleared");
  eq(timers.size, 0, "intervals are stopped");
  eq(stats.deleted, deleted, "the widgets are left for the firmware");
  sys.nextApp();
  eq(log.length, 3);
});

it("the app's own exit handlers run before the trees go", () => {
  const { ui, lv, sys } = leavable();
  const { h, render, useEffect } = ui;
  const log = [], w = { current: null };
  sys.onExit(() => log.push("first " + !!w.current));
  const App = () => {
    useEffect(() => sys.onExit(() => log.push("in an effect " + !!w.current)), []);
    useEffect(() => () => log.push("cleanup"), []);
    return h("label", { ref: w });
  };
  render(h(App), lv.obj(lv.screen()));
  sys.nextApp();
  eq(log, ["in an effect true", "first true", "cleanup"]);
});

it("firmware that has no sys.onExit() runs the runtime all the same", () => {
  const { ui, dump } = leavable({ onExit: undefined });
  ui.render(ui.h("label", { text: "up" }));
  eq(dump(), 'label "up"\n');
});

it("a cleanup that renders at the exit does not go on for ever", () => {
  const { ui, lv, sys } = leavable();
  const { h, render, useEffect } = ui;
  let times = 0;
  const Again = () => {
    useEffect(() => () => { if (++times < 100) render(h(Again), lv.obj(lv.screen())); }, []);
    return h("label", { text: "x" });
  };
  render(h(Again), lv.obj(lv.screen()));
  sys.nextApp();
  eq(times, 1);
});

it("the debounced save in the docs saves once, and when the component or the app goes", async () => {
  const [jsx] = docBlocks("docs/ui-runtime.md", "### Saving once a person stops changing it", "jsx");
  const code = transformJsx(jsx);
  for (const [how, wait] of [["app", 0], ["component", 0], ["app", 700], ["component", 700]]) {
    const { ui, lv, sys, screen, change, advance } = leavable();
    const fs = makeFs({});
    const Settings = new Function("lv", "fs", "sys", ...Object.keys(ui), code + "\nreturn Settings;")(lv, fs, sys, ...Object.values(ui));
    const tree = ui.render(ui.h(Settings), lv.obj(lv.screen()));
    await advance(2000);
    eq(fs.exists("/settings.json"), false, "nothing to save yet");
    const slider = screen.kids[0].kids[0];
    for (const v of [10, 20, 30]) { change(slider, v); await advance(200); }
    eq(fs.exists("/settings.json"), false, "still being dragged");
    await advance(wait);
    eq(fs.exists("/settings.json"), wait > 0, "after " + wait);
    if (wait) fs.remove("/settings.json");
    if (how === "app") sys.nextApp(); else tree.unmount();
    eq(fs.exists("/settings.json"), !wait, `${how} left after ${wait}`);
    if (!wait) eq(fs.read("/settings.json"), '{"level":30}');
  }
});

it("the tap-or-hold components in the docs do as the docs say", async () => {
  const blocks = docBlocks("docs/ui-runtime.md", "#### Tapping or holding", "jsx").slice(0, 2).map(jsx => transformJsx(jsx));
  const { ui, lv, screen, fire, advance } = leavable();
  const { Row, HoldButton } = new Function("lv", ...Object.keys(ui), blocks.join("\n") + "\nreturn { Row, HoldButton };")(lv, ...Object.values(ui));
  const log = [];

  const list = ui.render(ui.h(Row, { name: "a", onOpen: () => log.push("open"), onHold: () => log.push("hold") }));
  const touch = (...events) => { log.length = 0; for (const e of events) fire(screen.kids[0], e); return log.join(); };
  eq(touch("press", "release", "click"), "open");
  eq(touch("press", "longpress", "release", "click"), "hold");
  eq(touch("press", "release", "click"), "open", "the tap after it");
  list.unmount();

  log.length = 0;
  const tree = ui.render(ui.h(HoldButton, { ms: 1500, onHold: () => log.push("erase"), text: "Hold" }));
  const [button] = screen.kids;
  eq(button.props.text, "Hold", "the other props go to the button");
  fire(button, "press", 10, 10);
  await advance(1400);
  fire(button, "release", 10, 10);
  await advance(3000);
  fire(button, "press", 10, 10);
  fire(button, "pressing", 10, 60);
  await advance(3000);
  fire(button, "release", 10, 60);
  eq(log, [], "let go too early, and slid away");
  fire(button, "press", 90, 10);
  fire(button, "pressing", 95, 10);
  await advance(1500);
  eq(log, ["erase"]);
  fire(button, "release", 95, 10);
  fire(button, "press", 10, 10);
  tree.unmount();
  await advance(3000);
  eq(log, ["erase"], "taken away under the finger");
});

it("useReducer gives the state and a dispatch that stays the same, and renders once per change", async () => {
  const { ui, dump, patches } = fresh();
  const { h, render, useReducer } = ui;
  const seen = [], given = [];
  const reduce = (n, by) => { given.push([n, by]); return n + by; };
  let renders = 0;
  function App() {
    const [n, add] = useReducer(reduce, 5);
    seen.push(add);
    renders++;
    return h("label", null, "n " + n);
  }
  render(h(App));
  eq(dump(), 'label "n 5"\n');
  seen[0](1);
  seen[0](2);
  eq([given, renders], [[[5, 1], [6, 2]], 1], "each action goes on from the last, before any render");
  await settle();
  eq([dump(), renders, seen[1] === seen[0]], ['label "n 8"\n', 2, true]);
  patches.length = 0;
  seen[0](0);
  await settle();
  eq([renders, patches], [2, []], "the same state again renders nothing");
});

it("useReducer makes its first state with init, once, and takes a state that is a function for one", async () => {
  const { ui } = fresh();
  const { h, render, useReducer } = ui;
  const inits = [], states = [];
  let go;
  const f = () => { throw new Error("called"); }, g = () => { throw new Error("called"); };
  function App() {
    const [a, dispatch] = useReducer((s, x) => s + x, 2, n => { inits.push(n); return n * 10; });
    const [fn, set] = useReducer((_, next) => next, f);
    go = () => { dispatch(1); set(g); };
    states.push([a, fn === f, fn === g]);
    return null;
  }
  render(h(App));
  go();
  await settle();
  eq([inits, states], [[2], [[20, true, false], [21, false, true]]]);
});

it("useReducer runs the reducer of the last render, and not that of one that was gone over", async () => {
  const { ui, dump } = fresh();
  const { h, render, useReducer } = ui;
  let add, calls = 0;
  function App({ step, act }) {
    if (act && !calls++) tree.update(h(App, { step: 100 }));
    const [n, dispatch] = useReducer(s => s + step, 0);
    add = dispatch;
    return h("label", null, String(n));
  }
  const tree = render(h(App, { step: 1 }));
  add();
  await settle();
  tree.update(h(App, { step: 10, act: true }));
  add();
  await settle();
  eq(dump(), 'label "101"\n');
});

it("a reducer that throws does so in dispatch, and the state stays", async () => {
  const { ui, dump } = fresh();
  const { h, render, useReducer } = ui;
  let act;
  function App() {
    const [n, dispatch] = useReducer((s, a) => { if (a === "bad") throw new Error("no such action"); return s + 1; }, 0);
    act = dispatch;
    return h("label", null, String(n));
  }
  render(h(App));
  let caught = "";
  try { act("bad"); } catch (e) { caught = e.message; }
  await settle();
  eq([caught, dump()], ["no such action", 'label "0"\n']);
  act("good");
  await settle();
  eq(dump(), 'label "1"\n');
});

it("a dispatch that never settles is stopped like any state", () => reporting(async errors => {
  const { ui, dump } = fresh();
  const { h, render, useReducer, useEffect } = ui;
  function Loop() {
    const [n, next] = useReducer(s => s + 1, 0);
    useEffect(() => { next(); });
    return h("label", null, "up");
  }
  render(h(Loop));
  await settle();
  eq([dump(), errors], ['label "up"\n', ["[ui] runaway render: <Loop> stopped after 50 renders in a row, its state set by <Loop>"]]);
}));

// The example in the docs, with what it is given to run on.
function docExample(heading, names, env, more = {}) {
  const [jsx] = docBlocks("docs/ui-runtime.md", heading, "jsx");
  const scope = { ...env.ui, lv: env.lv, ...more };
  return new Function(...Object.keys(scope), transformJsx(jsx) + `\nreturn { ${names} };`)(...Object.values(scope));
}

it("the store in the docs is shared by its screens, and by what is no component", async () => {
  const env = fresh(), { ui, screen, fire, advance, timers } = env;
  const { h, render, useEffect } = ui;
  const { createStore, useStore, timer, reduce, App } = docExample("### State that several screens share", "createStore, useStore, timer, reduce, App", env);
  const texts = () => { const out = [], walk = w => { if (w.tag === "label" && !w.synthetic) out.push(w.props.text); w.kids.forEach(walk); }; walk(screen); return out; };
  const button = () => { let found; const walk = w => { if (w.tag === "button") found = w; w.kids.forEach(walk); }; walk(screen); return found; };
  const start = timer.get();
  const tree = render(h(App));
  await advance(0);
  const setup = texts();
  fire(button(), "click");
  await settle();
  eq(timer.get().running, true, "a button drives it");
  ok(JSON.stringify(texts()) !== JSON.stringify(setup), "and shows the other screen");
  await advance(3000);
  eq(timer.get().left, start.left - 3, "one tick a second, whichever screen is up");
  ok(texts().join().includes(String(start.left - 3)), "on the screen too: " + texts());
  timer.dispatch({ type: "stop" });
  await settle();
  eq(texts(), setup, "and so does what is no component");
  tree.unmount();
  timer.dispatch({ type: "start" });
  eq([timers.size, timer.get().running], [0, true], "without a component it is only a value");
  eq(reduce({ running: true, left: 1 }, { type: "tick" }), { running: false, left: start.left }, "the end");
  timer.dispatch({ type: "nothing it knows" });

  // What the hook has to get right, on a store of its own.
  const store = createStore((s, a) => a, "first");
  let renders = 0;
  const Shows = () => { renders++; return h("label", null, useStore(store)); };
  const Early = () => { useEffect(() => { store.dispatch("early"); }, []); return null; };
  const two = render([h(Early), h(Shows)]);
  await settle();
  eq(texts(), ["early"], "a change between the render and the effect of the hook is seen");
  renders = 0;
  store.dispatch("early");
  await settle();
  eq(renders, 0, "the same state again renders nothing");
  const heard = [], off = store.subscribe(s => { heard.push(s); off(); });
  store.subscribe(s => heard.push("then " + s));
  store.dispatch("later");
  store.dispatch("last");
  eq(heard, ["later", "then later", "then last"], "one that leaves as it is told keeps no other from hearing");
  two.unmount();
  store.dispatch("after");
  await settle();
  eq(texts(), [], "and nothing is left of it");
});

// What the tasks app waits after the last change, and what it says on the screen besides its list.
const SAVED = 1000;
const noteOf = screen => screen.kids.filter(w => w.tag === "label").map(w => w.props.text).join();

it("the built tasks app renders, reorders and persists", async () => {
  const { screen, dump, fire, stats, fs, advance } = runBuiltApp("app/apps/tasks.js", {});

  const list = screen.kids.find(w => w.tag === "list");
  ok(list, "the app rendered a list");
  eq(list.kids.map(r => r.props.text), [
    BULLET + "  Write one in JSX",
    BULLET + "  Reorder without a rebuild",
    BULLET + "  Read docs/ui-runtime.md",
    OK + "  Flash the firmware",
    OK + "  Push an app",
  ], "undone tasks first");

  // Tapping the first row marks it done, which sinks it past the other two
  // undone ones. Every row moves; none should be rebuilt.
  const created = stats.created, deleted = stats.deleted;
  const firstRow = list.kids[0];
  fire(firstRow, "click");
  await settle();

  // The sort is stable, so a task that has just been ticked joins the end of
  // the done group rather than the front of it.
  eq(list.kids.map(r => r.props.text), [
    BULLET + "  Reorder without a rebuild",
    BULLET + "  Read docs/ui-runtime.md",
    OK + "  Flash the firmware",
    OK + "  Push an app",
    OK + "  Write one in JSX",
  ], "the toggled task sank");
  eq(stats.created - created, 0, "widgets created by the reorder");
  eq(stats.deleted - deleted, 0, "widgets deleted by the reorder");
  eq(list.kids[4].id, firstRow.id, "the moved row is the same widget");

  await advance(SAVED);
  const saved = JSON.parse(fs.read("/tasks.json"));
  eq(saved.filter(t => t.done).length, 3, "done tasks written to storage");
});

it("the built tasks app replaces the screen from inside a click handler", async () => {
  const { screen, dump, fire } = runBuiltApp("app/apps/tasks.js", {});

  const clear = screen.kids.find(w => w.tag === "button");
  ok(clear, "the Clear done button is there while something is done");
  fire(clear, "click");
  await settle();

  // The confirm panel is up and the button that was tapped is gone — deleted
  // by the render its own handler triggered, which is only safe because the
  // render was deferred out of the dispatch.
  ok(clear.dead, "the tapped button was deleted");
  const panel = screen.kids.find(w => w.tag === "obj" && w.kids.some(k => k.tag === "obj"));
  ok(panel, "the confirm panel is up");

  const keep = [];
  const walk = w => { for (const k of w.kids) { if (k.tag === "button") keep.push(k); walk(k); } };
  walk(panel);
  eq(keep.map(b => b.kids.find(c => c.synthetic)?.props.text), ["Clear", "Keep"], "the two choices");

  fire(keep[0], "click");
  await settle();
  const list = screen.kids.find(w => w.tag === "list");
  eq(list.kids.map(r => r.props.text), [
    BULLET + "  Write one in JSX",
    BULLET + "  Reorder without a rebuild",
    BULLET + "  Read docs/ui-runtime.md",
  ], "the done tasks were cleared");
  ok(!screen.kids.some(w => w.tag === "button"), "and the Clear button went with them");
});

it("the built tasks app starts from whatever is on the card", () => {
  const stored = JSON.stringify([{ id: 9, text: "From storage", done: false }]);
  const { screen } = runBuiltApp("app/apps/tasks.js", { "/tasks.json": stored });
  const list = screen.kids.find(w => w.tag === "list");
  eq(list.kids.map(r => r.props.text), [BULLET + "  From storage"], "rows from the stored file");
});

it("the built tasks app saves nothing over a store that it could not read", async () => {
  const LEFT = "tasks: could not read /tasks.json, so it is left as it is and no change is saved";
  const stored = JSON.stringify([{ id: 9, text: "From storage", done: false }]);
  const large = JSON.stringify([{ id: 9, text: "x".repeat(256 * 1024), done: false }]);
  const NOTE = "Changes are not saved";
  // Starts the app, taps the first row, leaves, and returns what is stored after each, what was
  // said, and what the screen says at the start and after the tap.
  const use = async (files, fs = makeFs(files)) => {
    const said = [], say = (...a) => said.push(a.join(" "));
    const { screen, fire, advance, sys } = runBuiltApp("app/apps/tasks.js", files, { fs, console: { log: say, error: say } });
    const list = screen.kids.find(w => w.tag === "list");
    const notes = [noteOf(screen)];
    await advance(SAVED);
    const started = files["/tasks.json"];
    fire(list.kids[0], "click");
    await advance(SAVED);
    notes.push(noteOf(screen));
    const tapped = files["/tasks.json"];
    fire(list.kids[0], "click");
    await settle();
    sys.nextApp();
    return { rows: list.kids.length, started, tapped, left: files["/tasks.json"], said, notes };
  };

  const files = { "/tasks.json": stored }, fs = makeFs(files);
  const mend = fs.fail("read");
  const untouched = { rows: 5, started: stored, tapped: stored, left: stored, said: [LEFT], notes: [NOTE, NOTE] };
  eq(await use(files, fs), untouched, "a read that fails");
  mend();
  const open = fs.fail("open");
  eq(await use(files, fs), untouched, "one that cannot be opened");
  open();
  const shut = [fs.fail("read"), fs.fail("size")];
  eq(await use(files, fs), untouched, "one that can be opened again when the app would save");
  for (const undo of shut) undo();
  const again = await use(files, fs);
  eq([again.rows, again.started, again.said, again.notes], [1, stored, [], ["", ""]], "the next start reads it");
  eq(JSON.parse(again.tapped), [{ id: 9, text: "From storage", done: true }], "and saves");

  eq(await use({ "/tasks.json": large }),
    { rows: 5, started: large, tapped: large, left: large, said: ["tasks: file larger than the 262144 byte read limit", LEFT], notes: [NOTE, NOTE] }, "one too large to read");

  // With no storage the other calls throw. Where only available() says so, what is stored all the same shows.
  for (const [name, take] of [["no storage at all", fs => fs.unmount()], ["storage that says it is not there", fs => { fs.available = () => false; }]]) {
    const files = {}, none = makeFs(files);
    take(none);
    eq(await use(files, none), { rows: 5, started: undefined, tapped: undefined, left: undefined, said: [], notes: [NOTE, NOTE] }, name);
    eq(files, {}, `${name}: nothing is stored under any name`);
  }

  // Here there is no list to lose, so the demo list is stored.
  for (const [name, files, lines] of [["no file", {}, 0], ["an empty one", { "/tasks.json": "" }, 0], ["a damaged one", { "/tasks.json": '[{"id":9,' }, 1]]) {
    const { started, tapped, said, notes } = await use(files);
    eq(notes, ["", ""], `${name}: nothing on the screen`);
    eq([JSON.parse(started).length, JSON.parse(tapped).filter(t => t.done).length], [5, 3], name);
    eq([said.length, said.includes(LEFT)], [lines, false], `${name}: what is said`);
  }
});

it("the built tasks app keeps the old list when a save fails, and says so each time", async () => {
  const LOST = "tasks: could not write /tasks.json, so the list may not be saved";
  const NOTE = "The last save failed";
  const STORE = "/tasks.json", BESIDE = "/tasks.json.new";
  const list = done => JSON.stringify([{ id: 9, text: "From storage", done }]);
  const open = (files, fs = makeFs(files)) => {
    const said = [];
    const { screen, fire, advance, sys } = runBuiltApp("app/apps/tasks.js", files, { fs, console: { log: s => said.push(s), error: s => said.push(s) } });
    const list = screen.kids.find(w => w.tag === "list"), row = () => list.kids[0], height = list.props.h;
    return {
      said, files, fs, text: () => row().props.text, wait: () => advance(SAVED),
      // The list makes room for what the screen says, and takes it back.
      note: () => { const note = noteOf(screen); eq(list.props.h, height - (note ? 20 : 0), `room for "${note}"`); return note; },
      tap: async (wait = SAVED) => { fire(row(), "click"); await (wait ? advance(wait) : settle()); },
      leave: () => sys.nextApp(),
    };
  };

  // What a save that fails leaves, and what the next start shows and leaves.
  for (const [name, failure, left, next] of [
    ["a write", ["write", { part: 4 }], { [STORE]: list(false) }, false],
    ["the old file's removal", ["remove", { path: STORE }], { [STORE]: list(false), [BESIDE]: list(true) }, false],
    ["the rename", ["rename"], { [BESIDE]: list(true) }, true],
  ]) {
    // With a change and a pause, and with a change that is saved when the app is left.
    for (const [how, change] of [["", a => a.tap()], [" at the exit", async a => { await a.tap(0); a.leave(); }]]) {
      const app = open({ [STORE]: list(false) });
      await app.wait();
      eq(app.note(), "", "nothing is wrong yet");
      const mend = app.fs.fail(...failure);
      await change(app);
      eq([app.said, app.files], [[LOST], left], `${name} fails${how}`);
      const later = open({ ...app.files });
      await later.wait();
      eq([later.text(), later.files, later.said], [(next ? OK : BULLET) + "  From storage", { [STORE]: list(next) }, []], `${name} failed${how}: the next start`);
      if (how) continue;
      eq(app.note(), NOTE, `${name} fails: what the screen says`);
      await app.wait();
      eq(app.said, [LOST], `${name} fails: no other try before the next change`);
      await app.tap();
      eq([app.said, app.note()], [[LOST, LOST], NOTE], `${name} fails again`);
      mend();
      await app.tap();
      eq([app.said.length, app.files, app.note()], [2, { [STORE]: list(true) }, ""], `${name} works again: the next change is saved, in one file`);
    }
  }

  // Leaving tries once more what could not be saved.
  const again = open({ [STORE]: list(false) });
  const mend = again.fs.fail("write");
  await again.tap();
  mend();
  again.leave();
  eq([again.said, again.files], [[LOST], { [STORE]: list(true) }], "a save that failed, at the exit");

  const files = {}, full = makeFs(files);
  full.fail("write", { part: 4 });
  const first = open(files, full);
  await first.wait();
  eq([first.said, first.files, first.note()], [[LOST], {}, NOTE], "the first list cannot be written");
});

it("the built tasks app saves a burst of taps once, when it is over or when the app is left", async () => {
  const STORE = "/tasks.json";
  const list = (...done) => JSON.stringify(done.map((d, i) => ({ id: i + 1, text: "task " + (i + 1), done: d })));
  const open = async files => {
    const fs = makeFs(files), wrote = [], write = fs.write;
    fs.write = (path, text) => { wrote.push(text); return write(path, text); };
    const env = runBuiltApp("app/apps/tasks.js", files, { fs });
    await env.advance(SAVED);
    eq(wrote, [], "a start writes nothing");
    const row = n => env.screen.kids.find(w => w.tag === "list").kids.find(r => r.props.text.endsWith("task " + n));
    return { ...env, wrote, tap: n => env.fire(row(n), "click") };
  };
  const start = () => open({ [STORE]: list(false, false, false) });

  const app = await start();
  for (const n of [1, 2, 3]) { app.tap(n); await app.advance(SAVED - 10); }
  eq([app.wrote, app.fs.read(STORE)], [[], list(false, false, false)], "each tap puts the save off");
  await app.advance(10);
  eq(app.wrote, [list(true, true, true)], "one save, a second after the last");
  app.tap(2);
  await app.advance(SAVED);
  eq(app.wrote, [list(true, true, true), list(true, false, true)], "and one for the next change");
  app.sys.nextApp();
  await app.advance(5 * SAVED);
  eq(app.wrote.length, 2, "nothing is left for the exit");

  const quick = await start();
  for (const n of [1, 2]) { quick.tap(n); await quick.advance(100); }
  quick.tap(3);
  await settle();   // as the firmware does: promise work that is due comes before the app is left
  quick.sys.nextApp();
  eq([quick.wrote, quick.fs.exists(STORE + ".new")], [[list(true, true, true)], false], "left right after the last tap");
  eq(quick.timers.size, 0, "and no timer is left to do it again");
  await quick.advance(5 * SAVED);
  eq(quick.wrote.length, 1, "which none does");

  const back = await start();
  for (const wait of [100, SAVED]) { back.tap(1); await back.advance(wait); }
  back.sys.nextApp();
  eq(back.wrote, [], "a tap that is taken back changes nothing");
});

it("the built tasks app saves after the delay on a board that has no sys.onExit()", async () => {
  const files = { "/tasks.json": JSON.stringify([{ id: 9, text: "From storage", done: false }]) };
  const said = [], say = (...a) => said.push(a.join(" "));
  const sys = makeSys({ onExit: undefined });
  const { screen, fire, advance, timers } = runBuiltApp("app/apps/tasks.js", files, { sys, console: { log: say, error: say } });
  const done = () => JSON.parse(files["/tasks.json"])[0].done;
  const tap = () => fire(screen.kids.find(w => w.tag === "list").kids[0], "click");
  await advance(SAVED);
  tap();
  await advance(SAVED - 10);
  eq([done(), timers.size], [false, 1], "not yet");
  tap();
  await settle();
  eq(timers.size, 1, "another change stops the timer of the one before");
  tap();
  await advance(SAVED);
  eq([done(), timers.size], [true, 0], "the last change is saved");
  eq([said, noteOf(screen)], [[], ""], "and nothing is said, over serial or on the screen");
});

it("the built tasks app finds the right list after a save that was cut off, and writes no more than it must", async () => {
  const STORE = "/tasks.json", BESIDE = "/tasks.json.new";
  const list = text => JSON.stringify([{ id: 9, text, done: false }]);
  const start = async (files, fs = makeFs(files)) => {
    const wrote = [], said = [], say = (...a) => said.push(a.join(" ")), write = fs.write;
    fs.write = (path, text) => { wrote.push(path); return write(path, text); };
    const { screen, fire, advance } = runBuiltApp("app/apps/tasks.js", files, { fs, console: { log: say, error: say } });
    await advance(SAVED);
    const rows = screen.kids.find(w => w.tag === "list").kids;
    const out = { rows: rows.map(r => r.props.text.slice(3)), files: { ...files }, wrote: [...wrote], said };
    fire(rows[0], "click");
    await advance(SAVED);
    return { ...out, later: wrote.slice(out.wrote.length), tapped: files };
  };
  const one = { [STORE]: list("old") }, fresh = { [STORE]: list("new") };
  for (const [name, files, want] of [
    ["nothing was cut off", { ...one }, one],
    ["in the write", { ...one, [BESIDE]: list("new").slice(0, 9) }, one],
    ["before the old file went", { ...one, [BESIDE]: list("new") }, one],
    ["before the new one had its name", { [BESIDE]: list("new") }, fresh],
  ]) {
    const { rows, files: left, wrote, said, later, tapped } = await start(files);
    eq([rows, left, wrote, said], [[JSON.parse(want[STORE])[0].text], want, [], []], name);
    eq([later, Object.keys(tapped), JSON.parse(tapped[STORE])[0].done], [[BESIDE], [STORE], true], `${name}: the next change`);
  }

  // A list that cannot be given its name again is left where it is, and nothing is saved over it.
  const files = { [BESIDE]: list("new") }, fs = makeFs(files);
  const mend = fs.fail("rename");
  const stuck = await start(files, fs);
  eq([stuck.rows.length, stuck.wrote, stuck.later, stuck.tapped], [5, [], [], { [BESIDE]: list("new") }], "a start that cannot rename");
  eq(stuck.said, ["tasks: could not read /tasks.json, so it is left as it is and no change is saved"], "which is said");
  mend();
  eq((await start(files)).rows, ["new"], "the next start has it");

  // The first list of all, cut off in the middle: there is none to lose.
  const cut = await start({ [BESIDE]: '[{"id":9,' });
  eq([cut.rows.length, cut.wrote, Object.keys(cut.files), JSON.parse(cut.files[STORE]).length], [5, [BESIDE], [STORE], 5], "a part of a first list");
});

it("the built weather app says why it shows the default place", async () => {
  const CONFIG = "/config/weather.json";
  const config = JSON.stringify({ name: "Testville", lat: 1.5, lon: -2.5 });
  const use = async (files, fail) => {
    const env = makeLv(), fs = makeFs(files), said = [];
    if (fail) fs.fail(fail, { path: CONFIG });
    const wifi = { status: () => ({ connected: false }) };
    new Function("lv", "fs", "sys", "wifi", "console", readFileSync("app/apps/weather.js", "utf8"))(
      env.lv, fs, makeSys(), wifi, { log: (...a) => said.push(a.join(" ")) });
    await settle();
    return { place: ["Testville", "Philadelphia, PA"].filter(name => env.dump().includes(name)).join(), said, left: files[CONFIG] };
  };
  const UNREAD = "weather: could not read /config/weather.json, using default";
  const DEFAULT = "weather: Philadelphia, PA (39.95, -75.17)";
  for (const fail of ["read", "open"])
    eq(await use({ [CONFIG]: config }, fail), { place: "Philadelphia, PA", said: [UNREAD, DEFAULT], left: config }, fail + " fails");
  eq(await use({ [CONFIG]: config }), { place: "Testville", said: ["weather: Testville (1.5, -2.5)"], left: config }, "one that is read");
  eq(await use({}), { place: "Philadelphia, PA", said: [DEFAULT], left: undefined }, "no file is no error");
});

// A finger on the widget that shows a text: of a row or a button, and not the label in it.
function press(env, text, event) {
  const found = [];
  const look = node => { for (const kid of node.kids) { if (kid.props.text === text) found.push(kid); look(kid); } };
  look(env.screen);
  if (!found.length) throw new Error(`nothing says "${text}" in\n${env.dump()}`);
  env.fire(found[0], event);
  env.tick();
}

it("the built wifi app says when a network could not be stored, and does not wait for it", async () => {
  for (const stored of [true, false]) {
    const env = makeLv(), { deliver, ...wifi } = makeWifi();
    if (!stored) wifi.save = () => false;
    new Function("lv", "sys", "wifi", "console", readFileSync("app/apps/wifi.js", "utf8"))(env.lv, makeSys(), wifi, { log() {}, error: console.error });
    const turn = async () => { for (let i = 0; i < 3; i++) await settle(); };
    press(env, "Scan", "click");
    await turn();
    deliver();
    await turn();
    press(env, "guest   ||", "click");
    await turn();
    eq([env.dump().includes("Could not be stored"), env.dump().includes("guest\\n0s")], [!stored, stored], stored ? "stored" : "not stored");
    if (stored) continue;
    press(env, "Try again", "click");
    await turn();
    eq(env.dump().includes("Choose a network"), true, "and it can be picked again");
  }
});

it("the built launcher shows the pin there is when it could not be cleared", async () => {
  for (const cleared of [true, false]) {
    const env = makeLv(), sys = makeSys(), fs = makeFs({ "/apps/clock.js": "" });
    sys.pin("/apps/clock.js");
    if (!cleared) sys.unpin = () => false;
    new Function("lv", "sys", "fs", "console", readFileSync("app/app.js", "utf8"))(env.lv, sys, fs, { log() {}, error: console.error });
    press(env, "Clock", "longpress");
    for (let i = 0; i < 3; i++) await settle();
    eq(env.dump().includes("pinned: Clock"), !cleared, cleared ? "cleared" : "not cleared");
  }
});

// ---------------------------------------------------------------- run

for (const [name, fn] of tests) await test(name, fn);

if (failed) {
  console.error("");
  for (const [name, e] of failures) {
    console.error(`FAIL  ${name}`);
    console.error("      " + String(e.message).split("\n").join("\n      "));
  }
  console.error(`\n${failed} failed, ${passed} passed`);
  process.exit(1);
}
console.log(`ok — ${passed} reconciler tests passed`);
