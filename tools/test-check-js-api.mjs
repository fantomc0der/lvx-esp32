// test-check-js-api.mjs — the widget-kind and prop checks' tests.
//
//   node tools/test-check-js-api.mjs
//
// Two halves, and the second is the one that earns the feature. One: the
// constraint tables really are read out of the C, so they cannot drift from the
// firmware. Two: the scan finds a real mistake and, much more importantly,
// stays quiet everywhere its evidence is thin — a `.push(` in a string, in a
// comment, in a regex, on an array, on a function parameter, on a variable that
// was reassigned. A checker that cries wolf is worse than no checker, because
// the next red result gets ignored.

import { readFileSync, readdirSync, mkdtempSync, writeFileSync, rmSync } from "node:fs";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { execFileSync, spawnSync } from "node:child_process";
import { deriveModel, findWrongKindCalls } from "./widget-methods.mjs";
import { derivePropModel, deriveJsxModel, findBadProps, findBadJsxProps,
         describeBadProp } from "./widget-props.mjs";

let passed = 0;
const failures = [];

function eq(actual, expected, what) {
  const a = JSON.stringify(actual), b = JSON.stringify(expected);
  if (a === b) { passed++; return; }
  failures.push([what, b, a]);
}

function ok(cond, what) {
  if (cond) { passed++; return; }
  failures.push([what, "true", "false"]);
}

// ---------------------------------------------------------------- the C table

const SRC = "firmware/lvgl-js-bindings/src";
const cSource = readdirSync(SRC)
  .filter(f => f.endsWith(".cpp"))
  .map(f => readFileSync(join(SRC, f), "utf8"))
  .join("\n");

const model = deriveModel(cSource);

// Every maker resolves to the LVGL class it builds. If this drops a tag, the
// tool has stopped seeing part of the widget vocabulary.
eq(model.classOfTag.get("label"), "label", "lv.label builds an lv_label");
eq(model.classOfTag.get("button"), "button", "lv.button builds an lv_button");
eq(model.classOfTag.get("switch"), "switch", "lv.switch builds an lv_switch");
eq(model.classOfTag.size, 17, "all 17 makers are mapped");

// The restrictions, as the methods themselves state them.
const only = m => [...(model.classesOfMethod.get(m) ?? [])].sort();
eq(only("push"), ["chart"], "push() is chart-only");
eq(only("add"), ["list"], "add() is list-only");
eq(only("addTab"), ["tabview"], "addTab() is tabview-only");
eq(only("target"), ["keyboard"], "target() is keyboard-only");

// The methods that work on anything must not pick up a restriction, or every
// script using them starts failing.
for (const m of ["set", "on", "value", "clean", "delete", "index", "bounds"]) {
  ok(!model.classesOfMethod.has(m), `${m}() is not restricted to a kind`);
}

// The failure mode that matters most: a table this stops recognising must stop
// the tool, not empty out. An empty table accepts every script, so the check
// would go quiet at exactly the moment the C stopped matching its assumptions.
function throws(cSrc, what) {
  try {
    deriveModel(cSrc);
    failures.push([what, "an error", "no error"]);
  } catch {
    passed++;
  }
}
throws("", "nothing to read at all");
throws(cSource.replace("kMakers[]", "kWidgets[]"), "the maker table renamed");
throws(cSource.replaceAll("wproto", "widgetProto"), "the prototype renamed");
throws(cSource.replaceAll("lv_obj_check_type", "lv_obj_is_kind"), "the guards renamed");

// ---------------------------------------------------------------- the scan

const scan = src => findWrongKindCalls(src, model);

// Reports exactly the methods named, in order.
function flags(src, expected, what) {
  eq(scan(src).map(p => `${p.receiver}.${p.method}`), expected, what);
}
const quiet = (src, what) => flags(src, [], what);

// ---- what it must catch

flags(`lv.label(p, {}).push(3)`, ["lv.label().push"], "the issue's own example");
flags(`const l = lv.label(s, {});\nl.push(3);`, ["l.push"], "through a local");
flags(`const l = lv.label(s, {});\nl.add("x");`, ["l.add"], "add() on a non-list");
flags(`const o = lv.obj(s, {});\no.addTab("t");`, ["o.addTab"], "addTab() on a non-tabview");
flags(`const b = lv.button(s, {});\nb.target(t);`, ["b.target"], "target() on a non-keyboard");

// .set() and .on() hand the widget back, so the kind survives them.
flags(`lv.label(p, {}).set({w: 4}).push(3)`, ["lv.label().push"], "through a chained set()");
flags(`const l = lv.label(s, {});\nl.set({}).on("click", f).push(1);`,
      ["l.push"], "through a chain on a local");

flags(`const l = lv.label(s, {});\nl?.push(3);`, ["l.push"], "through optional chaining");

// A substitution is code, and the transform that produced it is not going to
// have made it any safer.
flags("const l = lv.label(s, {});\nconst t = `${l.push(3)}`;", ["l.push"],
      "inside a template substitution");

// Two wrong calls are two reports, at their own lines.
eq(scan(`const l = lv.label(s, {});\nl.push(1);\nl.add("x");`).map(p => p.line),
   [2, 3], "each report carries its line");

// ---- what it must not catch

quiet(`lv.chart(p, {}).push(3)`, "push() on a chart is fine");
quiet(`const c = lv.chart(s, {});\nc.set({}).push(3);`, "a chart through a chain");
quiet(`const t = lv.tabview(s, {});\nt.addTab("a");`, "addTab() on a tabview");
quiet(`const l = lv.list(s, {});\nl.add("row");`, "add() on a list");
quiet(`const k = lv.keyboard(s, {});\nk.target(ta);`, "target() on a keyboard");

quiet(`const rows = [];\nrows.push(1);`, "an array is not a widget");
quiet(`const l = lv.label(s, {});\nl.value("x");\nl.set({}).index(2);\nl.bounds();`,
      "the unrestricted methods work on any kind");

// A widget that came from somewhere this scan cannot follow.
quiet(`const row = list.add("x");\nrow.push(1);`, "a widget from .add()");
quiet(`const l = lv.label(s, {});\nl.parent.push(1);`, "a property is not the local");
quiet(`chart.current.push(1);`, "a ref's .current");
quiet(`const t = lv.timer(10, f);\nt.push(1);`, "lv.timer() is not a maker");
quiet(`const s = lv.screen();\ns.push(1);`, "lv.screen() has no declared kind");

// Rebinding. Each of these makes the name mean something the scan cannot pin
// down, so it has to stop trusting the name entirely.
quiet(`let w = lv.label(s, {});\nw = lv.chart(s, {});\nw.push(1);`, "reassigned");
quiet(`function f(l) { l.push(1); }\nconst l = lv.label(s, {});`, "a function parameter");
quiet(`const go = l => l.push(1);\nconst l = lv.label(s, {});`, "an arrow parameter");
quiet(`const m = { run(l) { l.push(1); } };\nconst l = lv.label(s, {});`, "a method parameter");
quiet(`const l = lv.label(s, {});\nfor (const l of xs) l.push(1);`, "rebound by for-of");
quiet(`if (a) { const l = lv.label(s, {}); } else { const l = lv.chart(s, {}); }\nl.push(1);`,
      "two declarations that disagree");
quiet(`const { l } = obj;\nl.push(1);`, "a destructured name");

// A name is still trusted when the file only ever says one thing about it,
// even in two places — otherwise the check would be worth very little in a
// file that builds several screens.
flags(`{ const l = lv.label(s, {}); l.set({}); }\n{ const l = lv.label(s, {}); l.push(1); }`,
      ["l.push"], "two declarations that agree");

// Things that only look like code.
quiet(`const l = lv.label(s, {});\nconsole.log("l.push(3)");`, "inside a string");
quiet(`const l = lv.label(s, {});\n// l.push(3)`, "inside a line comment");
quiet(`const l = lv.label(s, {});\n/* l.push(3) */`, "inside a block comment");
quiet(`const l = lv.label(s, {});\nconst re = /l\\.push\\(/;`, "inside a regex literal");
quiet("const l = lv.label(s, {});\nconst t = `l.push(3)`;", "inside a template literal");

// A regex holding an unbalanced quote used to be the thing that derailed a
// scanner like this one.
quiet(`const l = lv.label(s, {});\nconst re = /it's/;\nconst c = lv.chart(s, {});\nc.push(1);`,
      "a regex holding an apostrophe");

// The opt-out, which app/selftest.js needs: calling the wrong method is the
// test there.
quiet(`const o = lv.obj(s, {});\no.push(1);  // check-js-api: wrong kind on purpose`,
      "a line marked on purpose");
flags(`const o = lv.obj(s, {});\no.push(1);\no.add("x");  // check-js-api: wrong kind on purpose`,
      ["o.push"], "the marker covers only its own line");

// ---------------------------------------------------------------- the prop table

const props = derivePropModel(cSource, model);
const kinds = (key, from = props) => {
  if (!from.all.has(key)) return "absent";
  const k = from.all.get(key);
  return k ? [...k].sort().join(" ") : "any";
};

eq(kinds("w"), "any", "w is read for every widget");
eq(kinds("x"), "any", "x, read together with align and y, is for every widget");
eq(kinds("color"), "any", "color has a case for the led and one for the rest");
eq(kinds("points"), "chart", "points sits in the chart's block");
eq(kinds("options"), "dropdown roller", "options sits in a block for two kinds");
eq(kinds("visibleRows"), "roller", "a kind tested through a named bool");
eq(kinds("infinite"), "roller", "a read nested in another prop's");
eq(kinds("range"), "arc bar chart slider", "a chain of tests with no final else");
eq(kinds("text"), "button checkbox label", "the kinds a helper handles");
eq(kinds("value"), "arc bar checkbox dropdown led roller slider switch textarea",
   "the kinds a helper handles, over two reads");
eq(kinds("seriesColor"), "chart", "a key only the maker reads");
ok(!props.set.has("seriesColor"), "and .set() does not");
eq(kinds("textAlign"), "absent", "a key nothing reads");

// Changes to apply_props(), with nothing else touched.
const withProp = code => derivePropModel(cSource.replace('  v = get("pad");', `${code}\n  v = get("pad");`), model);
const FREE = "JS_FreeValue(ctx, v);";
eq(kinds("opa", withProp(`v = get("opa"); if (has(v)) lv_obj_set_style_opa(obj, 1, 0); ${FREE}`)),
   "any", "a new prop is picked up");
eq(kinds("opa", withProp(`if (lv_obj_check_type(obj, &lv_bar_class)) { v = get("opa"); if (has(v)) f(obj); ${FREE} }`)),
   "bar", "a new prop inside a type test");
eq(kinds("opa", withProp(`v = get("opa"); if (has(v) && lv_obj_check_type(obj, &lv_led_class)) f(obj); ${FREE}`)),
   "led", "a type test inside a larger condition");
eq(kinds("opa", withProp(`v = JS_GetPropertyStr(ctx, props, "opa"); if (has(v)) f(obj); ${FREE}`)),
   "any", "a new prop read without the get() shorthand");
eq(kinds("opa", withProp(`v = get("opa"); if (has(v) || lv_obj_check_type(obj, &lv_led_class)) f(obj); ${FREE}`)),
   "any", "a type test that does not have to hold");
eq(kinds("opa", withProp(`v = get("opa"); if (!lv_obj_check_type(obj, &lv_led_class)) f(obj); ${FREE}`)),
   "any", "a negated type test");
eq(kinds("opa", withProp(`v = get("opa"); if (lv_obj_check_type(obj, &lv_led_class)) f(obj); else g(obj); ${FREE}`)),
   "any", "an else that handles the rest");
eq(kinds("opa", withProp(`v = get("opa"); if (lv_obj_check_type(obj, &lv_led_class)) f(obj); ${FREE} g(obj, n);`)),
   "any", "a use after the value is freed");
eq(kinds("opa", withProp(`v = get("opa"); if (has(v)) elsewhere(obj); ${FREE}`)),
   "any", "a helper this source does not define");

function propsThrow(cSrc, what) {
  try {
    derivePropModel(cSrc, model);
    failures.push([what, "an error", "no error"]);
  } catch {
    passed++;
  }
}
propsThrow(cSource.replaceAll("apply_props", "set_props"), "apply_props() renamed");
propsThrow(cSource.replaceAll("js_lv_make", "js_make"), "the maker renamed");
propsThrow(cSource.replaceAll("lv_obj_check_type", "lv_obj_is_kind"), "the type tests renamed");
propsThrow(cSource.replace('  v = get("pad");', '  v = get(name);'), "a key that is not a literal");
propsThrow(cSource.replace('  v = get("pad");', '  more_props(ctx, obj, props);\n  v = get("pad");'),
           "props handed to a function that could read more keys");

// ---------------------------------------------------------------- the prop scan

const badProps = src => findBadProps(src, props, model);
const badKeys = (src, expected, what) => eq(badProps(src).map(p => p.key), expected, what);
const propsQuiet = (src, what) => badKeys(src, [], what);

// ---- what it must catch

badKeys(`lv.label(p, { textAlign: "center" })`, ["textAlign"], "an unknown key to a maker");
badKeys(`const l = lv.label(p, {});\nl.set({ opacity: 1 });`, ["opacity"], "an unknown key to .set()");
badKeys(`lv.label(p, {}).on("click", f).set({ gap: 1 })`, ["gap"], "through a chain");
badKeys(`lv.label(p, { points: 8 })`, ["points"], "a chart prop on a label");
badKeys(`lv.label(p, { "gap": 1, wrap, onClick() { go(1, 2); } })`, ["gap", "wrap", "onClick"],
        "quoted, shorthand and method keys");
badKeys(`lv.label(f(a, b), { gap: 1 })`, ["gap"], "after a parent with commas in it");
badKeys(`lv.label(p, { ...base, gap: 1, [k]: 2 })`, ["gap"], "beside a spread and a computed key");
badKeys(`const c = lv.chart(p, { seriesColor: 1 });\nc.set({ seriesColor: 2 });`, ["seriesColor"],
        "a creation-only key in .set()");
eq(badProps(`lv.label(p, {\n  w: 1,\n  gap: 2,\n})`).map(p => p.line), [3], "at the key's own line");

const said = src => badProps(src).map(describeBadProp).join("; ");
eq(said(`lv.obj(p, { flexAling: "center" })`),
   `"flexAling" on lv.obj() is not a prop, did you mean "flexAlign"?`, "a typo gets a suggestion");
eq(said(`lv.obj(p, { gap: 4 })`), `"gap" on lv.obj() is not a prop`, "a name near nothing does not");
eq(said(`lv.label(p, { pionts: 4 })`), `"pionts" on lv.label() is not a prop`,
   "nor is a prop of another widget suggested");
eq(said(`const l = lv.label(p);\nl.set({ points: 8 });`),
   `"points" does nothing on l (an lv.label): only lv.chart can use it`, "a wrong kind names the right one");
ok(/only read when the widget is created/.test(said(`lv.chart(p).set({ seriesColor: 2 })`)),
   "a creation-only key is explained");

// ---- what it must not catch

propsQuiet(`lv.chart(p, { points: 8, seriesColor: "#fff", w: "50%" })`, "valid keys");
propsQuiet(`lv.label(p, { text: f({ gap: 1 }), x: a ? 1 : 2, y: (1, 2) })`, "names inside a value");
propsQuiet("lv.label(p, { text: `${a, gap, b}`, w: 1 })", "a comma inside a template substitution");
propsQuiet(`lv.label(p, opts)`, "props in a variable");
propsQuiet(`lv.label(...args, { gap: 1 })`, "a spread argument");
propsQuiet(`lv.label(p, { gap: 1 }.x)`, "a literal that is not the argument");
propsQuiet(`lv.label(p, { get text() { return 1; } })`, "an accessor");
propsQuiet(`function f(l) { l.set({ gap: 1 }); }`, "a widget of unknown kind");
propsQuiet(`cache.set({ gap: 1 })`, "a .set() on something else");
propsQuiet(`lv.timer(5, { gap: 1 })`, "a call that makes no widget");
propsQuiet(`lv.label(p, { gap: 1 });  // check-js-api: ignored prop on purpose`, "a line marked on purpose");
badKeys(`lv.label(p, { gap: 1 });  // check-js-api: wrong kind on purpose`, ["gap"],
        "the methods' marker does not cover props");

// ---- JSX

const uiSource = readFileSync("app/lib/ui.js", "utf8");
const jsx = deriveJsxModel(uiSource, props, model);
const inJsx = src => findBadJsxProps(src, jsx, "test.jsx");
const badAttrs = (src, expected, what) => eq(inJsx(src).map(p => p.key), expected, what);
const saidJsx = src => inJsx(src).map(describeBadProp).join("; ");

eq(saidJsx(`<label flexAling="center" />`),
   `"flexAling" on <label> is not a prop, did you mean "flexAlign"?`, "a mistyped attribute");
eq(saidJsx(`<label points={8} />`), `"points" does nothing on <label>: only <chart> can use it`,
   "a chart attribute on a label");
eq(saidJsx(`<label name="x" />`), `"name" does nothing on <label>: only <tab> can use it`,
   "the runtime's own prop on another tag");
eq(saidJsx(`<button onClik={f} />`), `"onClik" on <button> is not a prop, did you mean "onClick"?`,
   "a mistyped event");
badAttrs(`<obj {...rest} gap={1}><label wrap>{x ? <led opacity={1} /> : null}</label></obj>`,
         ["gap", "wrap", "opacity"], "nested elements, bare attributes, and beside a spread");
badAttrs(`<tabview><tab label="a" /></tabview>`, ["label"], "an unknown attribute on a parent-made tag");
eq(inJsx(`<obj {...rest}\n  w={1}\n  gap={2}\n/>`).map(p => p.line), [3], "at the attribute's own line");

badAttrs(`<button key={1} ref={r} children="x" onClick={f} onLongPress={g} w={4} text="a" />`, [],
         "event props, key, ref and valid props");
badAttrs(`<chart seriesColor="#fff" />`, [], "a creation-only prop");
badAttrs(`<list><row text="a" onClick={f} /></list>`, [], "a row's text");
badAttrs(`<tabview><tab name="a" pad={2} /></tabview>`, [], "a tab's name");
badAttrs(`<obj {...{ gap: 1 }} />`, [], "a spread");
badAttrs(`<Card gap={1} /> `, [], "a component's props");
badAttrs(`const s = "<label gap={1} />"; // <label gap={1} />`, [], "a string and a comment");
badAttrs(`<label\n  gap={1}  // check-js-api: ignored prop on purpose\n  wrap\n/>`, ["wrap"],
         "a marked attribute, and only that line");
badAttrs(`<label gap={1} /* check-js-api: ignored prop on purpose */ />`, [], "marked in a block comment");

for (const name of ["NOT_A_PROP", "EVENTS", "PARENT_MADE", "addTab"]) {
  let threw = false;
  try { deriveJsxModel(uiSource.replaceAll(name, "moved"), props, model); } catch { threw = true; }
  ok(threw, `${name} missing from the runtime stops the tool`);
}

// ---------------------------------------------------------------- end to end

// The acceptance criterion as written: a bad script fails the actual tool.
const dir = mkdtempSync(join(tmpdir(), "check-js-api-"));
try {
  writeFileSync(join(dir, "bad.js"), `const l = lv.label(lv.screen(), {});\nl.push(3);\n`);
  let code = 0, output = "";
  try {
    // Piped, not inherited: the failure it prints is the expected result here,
    // and letting it through would read as this test's own output.
    execFileSync(process.execPath, ["tools/check-js-api.mjs", dir],
                 { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
  } catch (e) {
    code = e.status;
    output = (e.stdout ?? "") + (e.stderr ?? "");
  }
  eq(code, 1, "the tool exits 1 on a wrong-kind call");
  ok(/\.push\(\) only works on lv\.chart/.test(output), "and says what would have accepted it");

  // The same for props, in each kind of file the tool reads.
  for (const [name, text, expected] of [
    ["bad.js", `const l = lv.label(lv.screen(), {});\nl.set({ gap: 1 });\n`, /bad\.js:2  "gap" on l /],
    ["bad.jsx", `const a = 1;\nrender(<label gap={1} />);\n`, /bad\.jsx:2  "gap" on <label>/],
    ["broken.jsx", `render(<label>);\n`, /broken\.jsx:\d+: unterminated/],
  ]) {
    const only = mkdtempSync(join(dir, "props-"));
    writeFileSync(join(only, name), text);
    const r = spawnSync(process.execPath, ["tools/check-js-api.mjs", only], { encoding: "utf8" });
    eq(r.status, 1, `the tool exits 1 on ${name}`);
    ok(expected.test(r.stderr), `and says where in ${name}`);
  }
} finally {
  rmSync(dir, { recursive: true, force: true });
}

// ---------------------------------------------------------------- report

if (failures.length) {
  for (const [what, expected, actual] of failures) {
    console.log(`FAIL ${what}\n  expected: ${expected}\n  actual:   ${actual}`);
  }
  console.log(`\n${passed} passed, ${failures.length} failed`);
  process.exit(1);
}
console.log(`ok — ${passed} checks passed`);
