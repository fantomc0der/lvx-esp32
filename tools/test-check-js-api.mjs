// test-check-js-api.mjs — the widget-kind, prop, character, path and box checks' tests.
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
import { compileFunction } from "node:vm";
import { deriveModel, findWrongKindCalls, findWrongParents, tokenize, walkWidgetCalls } from "./widget-methods.mjs";
import { derivePropModel, deriveJsxModel, findBadProps, findBadJsxProps, findWrongJsxParents,
         describeBadProp, describeWrongJsxParent } from "./widget-props.mjs";
import { SYMBOLS, deriveSymbols, findUnknownSymbols, findUndrawable, describeUndrawable }
  from "./font-glyphs.mjs";
import { findControlChars, describeControlChar } from "./path-chars.mjs";
import { findBoxProps, findJsxBoxProps, describeBoxProp } from "./box-props.mjs";
import { transformJsx } from "./jsx.mjs";
import { KEYWORDS, PUNCTUATORS } from "./js-tokens.mjs";
import { CAN_BE_DISABLED, MADE_WITHOUT, MADE_FLEX, RAISES, makeLv } from "./lv-mock.mjs";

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
eq(model.classOfTag.size, 18, "all 18 makers are mapped");
eq(model.tagOfClass.get("obj"), "obj", "a class that two makers share goes by the first");

// The restrictions, as the methods themselves state them.
const only = m => [...(model.classesOfMethod.get(m) ?? [])].sort();
eq(only("push"), ["chart"], "push() is chart-only");
eq(only("add"), ["list"], "add() is list-only");
eq(only("addTab"), ["tabview"], "addTab() is tabview-only");
for (const m of ["open", "close", "isOpen"]) eq(only(m), ["dropdown"], `${m}() is dropdown-only`);
eq(only("target"), ["keyboard"], "target() is keyboard-only, its textarea guard being on the argument");

// The methods that work on anything must not pick up a restriction, or every
// script using them starts failing.
for (const m of ["set", "on", "value", "clean", "delete", "index", "bounds"]) {
  ok(!model.classesOfMethod.has(m), `${m}() is not restricted to a kind`);
}

// clean() names the kinds it refuses instead.
eq([...model.refusedByMethod].map(([m, c]) => [m, [...c].sort()]), [["clean", ["roller", "tabview", "textarea"]]],
   "clean() is the one method that refuses kinds");

// And so does a maker, about its parent.
eq([...model.refusedParents].sort(), ["roller", "tabview", "textarea"], "the kinds nothing can be made inside");

// The failure mode that matters most: a table this stops recognising must stop
// the tool, not empty out. An empty table accepts every script, so the check
// would go quiet at exactly the moment the C stopped matching its assumptions.
function throws(cSrc, what, saying = "") {
  try {
    deriveModel(cSrc);
    failures.push([what, "an error", "no error"]);
  } catch (e) {
    ok(e.message.includes(saying), `${what}, as "${saying}"`);
  }
}
throws("", "nothing to read at all");
throws(cSource.replace("kMakers[]", "kWidgets[]"), "the maker table renamed");
throws(cSource.replace("cls = &lv_led_class;", "cls = &lv_bar_class;"), "a maker whose props are read for another class");
throws(cSource.replaceAll("wproto", "widgetProto"), "the prototype renamed");
throws(cSource.replaceAll("lv_obj_check_type", "lv_obj_is_kind"), "the guards renamed");
throws(cSource.replaceAll("kMadeOfParts[]", "kParts[]"), "the table of kinds made of parts renamed", "unrecognised class guard");
throws(cSource.replace('{&lv_roller_class, "roller"}', '{&lv_roller_class, "picker"}'), "a kind called what no maker is");
throws(cSource.replace('{&lv_roller_class, "roller"}', '{&lv_roller_class, "arc"}'), "or what another one is");
throws(cSource.replace("if (made_of_parts(obj))", "if (made_of_parts(obj) && argc)"), "that table used with a second condition");
throws(cSource.replace("if (made_of_parts(obj))", "if (is_made_up(obj))"), "clean() refusing nothing the tool can see");
throws(cSource.replace("made_of_parts(parent)", "is_made_up(parent)"), "nor a maker");
throws(cSource.replace("const char *kind = made_of_parts(parent)", "!lv_obj_check_type(parent, &lv_obj_class)"),
       "a maker that names the parent it takes", "js_lv_make names");

// A guard written into js_widget_index, which has none, in the shapes one could take.
const INDEX = /(JSValue js_widget_index\(JSContext[^{]*\{)/;
const guarded = code => cSource.replace(INDEX, (_, head) => `${head}\n  ${code}\n`);
const refusedBy = code => [...(deriveModel(guarded(code)).refusedByMethod.get("index") ?? [])].sort();
const THROW = 'return JS_ThrowTypeError(ctx, "no");';
eq(refusedBy(`if (lv_obj_check_type(w, &lv_arc_class)) ${THROW}`), ["arc"], "a refusal on another receiver name");
eq(refusedBy(`if (lv_obj_check_type(obj, &lv_arc_class)) { ${THROW} }`), ["arc"], "a braced refusal");
eq(refusedBy('if (lv_obj_check_type(obj, &lv_arc_class)) return JS_ThrowRangeError(ctx, "no");'), ["arc"],
   "a refusal with another error");
eq(refusedBy(`if (lv_obj_check_type(obj, &lv_arc_class)) ${THROW}
  if (lv_obj_check_type(obj, &lv_led_class)) ${THROW}`), ["arc", "led"], "two refusals in one method");
eq(refusedBy(`if (lv_obj_check_type(obj, &lv_arc_class) || lv_obj_check_type(obj, &lv_led_class)) ${THROW}`),
   ["arc", "led"], "two kinds in one refusal");
eq(refusedBy(`lv_obj_t *other = jsvm_arg_widget(ctx, argv[0]);
  if (lv_obj_check_type(other, &lv_arc_class)) ${THROW}`), [], "a refusal of an argument");
ok(!deriveModel(guarded(`lv_obj_t *other = jsvm_arg_widget(ctx, argv[0]);
  if (lv_obj_check_type(other, &lv_arc_class)) ${THROW}`)).refusedParents.has("arc"), "which is no maker's parent");
for (const [cond, what] of [
  ["lv_obj_has_class(obj, &lv_arc_class)", "a refusal by lv_obj_has_class"],
  ["lv_obj_check_type(obj, &lv_arc_class) && argc > 0", "a refusal with a second condition"],
  ["argc > 0 || lv_obj_check_type(obj, &lv_arc_class)", "a refusal joined to something else"],
  ["lv_obj_check_type(obj, &lv_arc_class) || is_odd(obj)", "or the other way round"],
  ["!lv_obj_check_type(obj, &lv_arc_class) && !lv_obj_check_type(obj, &lv_led_class)", "a guard taking two kinds"],
  ["lv_obj_check_type(obj, &lv_arc_class) || lv_obj_check_type(other, &lv_led_class)", "a refusal over two widgets"],
]) throws(guarded(`if (${cond}) ${THROW}`), what);
throws(`${cSource}\nstatic JSValue refuse(JSContext *ctx, lv_obj_t *obj) {
  if (lv_obj_check_type(obj, &lv_arc_class)) ${THROW}\n}`, "a refusal in a helper");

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

for (const tag of ["roller", "tabview", "textarea"])
  flags(`const w = lv.${tag}(s, {});\nw.clean();`, ["w.clean"], `clean() on a ${tag}`);
quiet(`const o = lv.obj(s, {});\no.clean();\nlv.list(s, {}).clean();`, "clean() on a container");
quiet(`const w = lv.roller(s, {});\nw.clean();   // check-js-api: wrong kind on purpose`, "a refused clean() on purpose");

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
quiet(`const l = lv.label(s, {});\nclass A { #l; f() { this.#l.push(1); } }`, "nor is a private one");
quiet(`class A { #lv; f() { this.#lv.label(s, {}).push(1); } }`, "and a private lv is not the global");
flags(`const l = lv.label(s, {});\nclass A { #l = 1; f() { l.push(1); } }`, ["l.push"], "a private field leaves the local alone");
quiet(`chart.current.push(1);`, "a ref's .current");
quiet(`const t = lv.timer(10, f);\nt.push(1);`, "lv.timer() is not a maker");
quiet(`const s = lv.screen();\ns.push(1);`, "lv.screen() has no declared kind");

// Rebinding. Each of these makes the name mean something the scan cannot pin
// down, so it has to stop trusting the name entirely.
quiet(`let w = lv.label(s, {});\nw = lv.chart(s, {});\nw.push(1);`, "reassigned");
quiet(`function f(l) { l.push(1); }\nconst l = lv.label(s, {});`, "a function parameter");
quiet(`const go = l => l.push(1);\nconst l = lv.label(s, {});`, "an arrow parameter");
quiet(`const m = { run(l) { l.push(1); } };\nconst l = lv.label(s, {});`, "a method parameter");
quiet(`class A { #run(l) { l.push(1); } }\nconst l = lv.label(s, {});`, "a private method's parameter");
quiet(`class A { #if(l) { l.push(1); } }\nconst l = lv.label(s, {});`, "or that of one named like a keyword");
flags(`const l = lv.label(s, {});\nx.run(l)\n{ l.push(1); }`, ["l.push"], "a call before a block has no parameters");
quiet(`const l = lv.label(s, {});\nfor (const l of xs) l.push(1);`, "rebound by for-of");
quiet(`if (a) { const l = lv.label(s, {}); } else { const l = lv.chart(s, {}); }\nl.push(1);`,
      "two declarations that disagree");
quiet(`const { l } = obj;\nl.push(1);`, "a destructured name");

// Forms that bind or assign a name, which is NAME in each, written out. Inside it, l is
// not the label outside when NAME is l, and still is when NAME is any other. The braces
// and the assignments are gone through in every position further down. These and those
// are what the scan is known to see; shadowedNames() says what it is known to miss.
const PATTERNS = ["{ NAME }", "{ a: NAME }", "{ a: { NAME } }", "{ NAME = 1 }", "{ ...NAME }", "[NAME]", "[, NAME = 1]", "[...NAME]"];
const METHODS = ["f", "if", "while", "for", "switch", "with", "catch", "function", "class", "return", "do", "else", "import",
                 "let", "get", "set", "static", "async", "await", "of", "yield", "'if'", "1", "[x]", "['if']"];
const forms = [
  ...["NAME", "a, NAME", "NAME = 1", "a = (1), NAME", "...NAME", ...PATTERNS].flatMap(list => [
    `function f(${list}) { l.push(1); }`,
    `x = function (${list}) { l.push(1); };`,
    `x = function* (${list}) { l.push(1); };`,
    `async function f(${list}) { l.push(1); }`,
    `x = async function* f(${list}) { l.push(1); };`,
    `x = (${list}) => l.push(1);`,
    `x = async (${list}) => { l.push(1); };`,
    `x = { if(${list}) { l.push(1); } };`,
    `x = class { static if(${list}) { l.push(1); } };`,
  ]),
  "x = NAME => l.push(1);",
  "x = async NAME => { l.push(1); };",
  "try { } catch (NAME) { l.push(1); }",
  ...PATTERNS.flatMap(p => [
    `try { } catch (${p}) { l.push(1); }`,
    `let ${p} = x; l.push(1);`,
    `var a = 1, ${p} = x; l.push(1);`,
    `(${p} = x); l.push(1);`,
    ...["const ", "let ", "var ", ""].map(kind => `for (${kind}${p} of x) l.push(1);`),
    `for (const ${p} in x) l.push(1);`,
    `for await (const ${p} of x) l.push(1);`,
    `for await (${p} of x) l.push(1);`,
  ]),
  ...METHODS.flatMap(name => [
    ...["", "async ", "*", "async *"].flatMap(kind => [
      `x = { ${kind}${name}(NAME) { l.push(1); } };`,
      `x = { a: 1, ${kind}${name}(NAME) { l.push(1); } };`,
      `class A { ${kind}${name}(NAME) { l.push(1); } }`,
      `class A { a = 1; static ${kind}${name}(NAME) { l.push(1); } }`,
    ]),
    `x = { get a() { }, set ${name}(NAME) { l.push(1); } };`,
    `class A { a() { } static set ${name}(NAME) { l.push(1); } }`,
  ]),
  ...["#if", "async #if", "*#if"].map(name => `class A { ${name}(NAME) { l.push(1); } }`),
  // Wherever an object literal or a class can be.
  ...["f({ M })", "x = [{ M }]", "x = { a: { M } }", "x = { default: { M } }", "x = { case: { M } }", "x = y ? { M } : { }",
      "x = y ? z : { M }", "x = y ? x.default : { M }", "x = y ? x.case.b : { M }", "x = y || { M }", "return { M }", "switch (x) { case y, { M }: }",
      "x = () => ({ M })", "yield { M }", ";`${{ M }}`", "x = { ...{ M } }", "for (const a of { M }) ;", "for (;; { M }) break;", "for (; { M };) break;",
      "switch (x) { case y: x = { a: { M } } }", "x = class { M }", "class A extends B { M }", "class A extends f(x) { M }",
      "class A extends f({ }) { M }", "class A extends class { } { M }", "class A extends function () { } { M }",
      "class A extends class { M } { }", "x = class extends (y, z) { M }", "class A { static { x = { M }; } }",
  ].map(where => where.replace("M", () => "if(NAME) { l.push(1); }")),
  "{ function NAME() { } l.push(1); }",
  "{ function* NAME() { } l.push(1); }",
  "{ async function NAME() { } l.push(1); }",
  "{ async function* NAME() { } l.push(1); }",
  "x = function NAME() { l.push(1); };",
  "x = function* NAME() { l.push(1); };",
  "{ class NAME { } l.push(1); }",
  "x = class NAME { a = l.push(1); };",
  "x = class NAME extends y { a = l.push(1); };",
  ...["let", "var"].flatMap(kind => [
    `{ ${kind} NAME; l.push(1); }`,
    `{ ${kind} a, NAME; l.push(1); }`,
    `{ ${kind} a = f(1, [2]), b = { c: 1 }, NAME
l.push(1); }`,
    `for (${kind} a = 1, NAME; ;) l.push(1);`,
  ]),
  "{ const NAME = x; l.push(1); }",
  "{ const a = 1, NAME = x; l.push(1); }",
  "for (let NAME = x; ;) l.push(1);",
  ...["const ", "let ", "var ", ""].flatMap(kind => ["of", "in"].map(word => `for (${kind}NAME ${word} x) { l.push(1); }`)),
  "for await (const NAME of x) l.push(1);",
  "for await (NAME of x) l.push(1);",
  "for (var a in NAME = x) l.push(1);",
  "NAME = x; l.push(1);",
  "NAME ??= x; l.push(1);",
  "NAME++; l.push(1);",
  "y.let\nNAME = x; l.push(1);",
  ...["(NAME) = x;", "((NAME)) += x;", "(NAME) &&= x;", "(NAME) ??= x;", "(NAME)++;", "++NAME;", "--(NAME);", "f(++NAME).x;", "y = (a, --NAME).x;"]
    .map(code => code + " l.push(1);"),
  // A pattern after what does not make it an index.
  ...["if (1) [NAME] = x;", "if (1) ; else [NAME] = x;", "do [NAME] = x; while (0)", "for (a of [NAME] = x) ;",
      "for (a in [NAME] = x) ;", "switch (1) { case [NAME] = x: }", "yield [NAME] = x;", "let a\n[NAME] = x;",
      "for (;;) { break\n[NAME] = x; }", "a = [NAME] = x;", "a++\n;[NAME] = x;", "{ }\n[NAME] = x;"].map(code => code + " l.push(1);"),
  "function f() { return [NAME] = x; l.push(1); }",
  "function f() { throw [NAME] = x; l.push(1); }",
  // The start of a substitution follows neither the one before it nor the template's tag.
  ...["${f()}", "${{ }}", "${p.catch}", "${p.else}", "${a} ${p.do}", "${p.try}", "${p.finally}", "${p.static}"].flatMap(before =>
    ["if", "'go'", "1", "[k]"].map(name => `x = \`${before}\${{ ${name}(NAME) { l.push(1); } }}\`;`)),
  ...["f", "a.b", "a[0]", "f()", "typeof ", "x = ", "x = a + "].flatMap(tag =>
    ["{ NAME }", "[NAME]"].map(p => `${tag}\`\${${p} = y}\`; l.push(1);`)),
  ...["${a}", "${1}", "${x[0]}", "${'a'}", "${a.of}", "${f()}", "${a} ${1}"].flatMap(before =>
    ["{ NAME }", "[NAME]"].map(p => `x = \`${before}\${${p} = y}\`; l.push(1);`)),
];
for (const form of new Set(forms)) {
  const at = name => `const l = lv.label(s, {});\nx = async function* () { ${form.replace(/\bNAME\b/g, name)} };`;
  let error = null;
  try { compileFunction(at("l")); } catch (e) { error = e.message; }
  eq(error, null, `JavaScript takes ${form}`);
  quiet(at("l"), `l bound by ${form}`);
  flags(at("other"), ["l.push"], `l left alone by ${form}`);
}
// Only a module can have these, so they are not compiled.
for (const form of ['import NAME from "x";', 'import a, { NAME } from "x";', 'import { a as NAME } from "x";',
                    'import * as NAME from "x";', 'import a, * as NAME from "x";', "export default [NAME] = x;",
                    "export default { if(NAME) { l.push(1); } };"]) {
  const at = name => `${form.replace("NAME", name)}\nfunction f() { const l = lv.label(s, {}); }\nl.push(1);`;
  quiet(at("l"), `l bound by ${form}`);
  ok(scan(at("other")).length > 0, `l left alone by ${form}`);
}

quiet(`[l] = x;\nfunction f() { const l = lv.label(s, {}); }\nl.push(1);`, "a pattern that starts the file");
// Brackets that do not match end the search.
for (const code of ["class A extends f(]", "let a = f(]", "f(]; for (a of f(])) b;"]) quiet(code, `${code} does not hang the scan`);

// What only mentions the name binds nothing.
const mentions = [
  "try { } catch { l.push(1); }",
  "l: for (;;) { l.push(1); break l; }",
  "x = { l() { } }; l.push(1);",
  "x = { l: 1 }; l.push(1);",
  "x[l] = 1; l.push(1);",
  "x.of[l] = 1; l.push(1);",
  "x[0][l] = 1; l.push(1);",
  "'x'[l] = 1; l.push(1);",
  "for (x[l] of y) l.push(1);",
  "for (x.l of y) l.push(1);",
  "for (const a of l) l.push(1);",
  "let a = f(1, l); l.push(1);",
  "let a = 1; f(), l; l.push(1);",
  "for (let a = 1; a; a++, l) l.push(1);",
  "import(l); l.push(1);",
  "import(x), l.push(1);",
  "x = { import: l, y: 1 }; l.push(1);",
  "if (1) { let a = 1 } f(), l; l.push(1);",
  "if (l in x) l.push(1);",
  "x = 2 * (l); l.push(1);",
  // A condition is no list of parameters, in any block.
  ...["if (l) { l.push(1); }", "while (l) { l.push(1); }", "for (; l;) { l.push(1); }", "switch (l) { case 1: l.push(1); }"]
    .flatMap(code => ["M", "{ M }", "; { M }", "{ } { M }", "if (1) { M }", "if (1) ; else { M }", "do { M } while (0)", "try { M } finally { }",
                      "try { } catch { M }", "try { } finally { M }", "x = () => { M };", "x = { f() { M } };",
                      "class A { static { M } }", "class A { f() { M } }", "class A { } if (1) { M }", "x.class = function () { M };",
                      "x = { class: 1 }; if (1) { M }", "if (1) { x = { class: 1 } } if (1) { M }", "x = [y.class]; if (1) { M }",
                      "switch (x) { case 1: { M } }", "switch (x) { case y.z: { M } }", "switch (x) { default: { M } }",
                      "switch (x) { case 1: f({ }); default: { M } }"]
      .map(where => where.replace("M", () => code))),
];
for (const form of mentions) {
  const src = `const l = lv.label(s, {});\nx = async function* () { ${form} };`;
  let error = null;
  try { compileFunction(src); } catch (e) { error = e.message; }
  eq(error, null, `JavaScript takes ${form}`);
  flags(src, ["l.push"], `not bound by ${form}`);
}

// A name is still trusted when the file only ever says one thing about it,
// even in two places — otherwise the check would be worth very little in a
// file that builds several screens.
flags(`{ const l = lv.label(s, {}); l.set({}); }\n{ const l = lv.label(s, {}); l.push(1); }`,
      ["l.push"], "two declarations that agree");

// All of those again in a template, where the first token of a substitution comes after
// the last of the one before it, or after the tag, and follows neither. A form that is
// an expression, or that one starts, is put there as it is, and any other in a function.
{
  const compiles = code => {
    try { compileFunction(`x = async function* () { ${code} };`); return true; } catch { return false; }
  };
  const befores = ["${f()}", "${{}}", "${p.catch}", "${a}", "${1}", "${x[0]}"];
  const spots = [];
  for (const tag of ["", "f", "a.b", "a[0]"]) {
    for (const before of ["", ...befores, ...befores.map(b => "${a}" + b), ...befores.map(b => b + " and ${f()} ")]) {
      const after = ["", "${(3)}", "${{}} ${[0]}"][spots.length % 3];
      spots.push([`${tag}\`${before}\${`, `}${after}\``]);
    }
  }
  let whole = 0;
  let turn = 0;
  const everywhere = (form, outcomes) => {
    const [, value, code, rest = ""] = form.match(/^(x = )?([^]*?)(?:;( l\.push\(1\);)?)?$/);
    // A block would be read as an object literal there.
    const bare = (value || code[0] !== "{") &&
      [code.replace(/^\(([^]*)\)$/, "$1"), code].find(c => compiles(`[${c}];`));
    if (bare) whole++;
    turn++;
    const [inside, outside] = bare ? [bare, rest] : [`async function* () { ${form} }`, ""];
    // Half of the places for each form, the other half for the next.
    const wrong = spots.filter((_, k) => k % 2 === turn % 2).map(([before, after]) => `x = async function* () { ${before}${inside}${after};${outside} };`)
      .filter(code => !compiles(code.replace(/\bNAME\b/g, "l")) ||
        outcomes.some(([name, expected]) =>
          scan(`const l = lv.label(s, {});\n${code.replace(/\bNAME\b/g, name)}`).map(p => p.method).join() !== expected));
    eq(wrong.slice(0, 3), [], `in a template: ${form}`);
  };
  for (const form of new Set(forms)) everywhere(form, [["l", ""], ["other", "push"]]);
  for (const form of mentions) everywhere(form, [["l", "push"]]);
  ok(whole > 300, "most forms are put in a substitution as they are");
}
// Nor does the start of a substitution go on with what the one before it ends with.
quiet("const l = lv.label(s, {});\nx = `${l.push}${(3)}`;", "a method and parentheses in two substitutions");
quiet("x = `${lv.label(s, {}).push}${(3)}`;", "or one of a new widget");
quiet("x = `${lv.label}${(s)}`.push(3);", "or a maker");
flags("const l = lv.label(s, {});\nx = `${a}${l.push(3)}${(3)}`;", ["l.push"], "a call that is whole");

// ---- the same, generated
//
// For the names and braces that shadowedNames() has to tell apart by the tokens around
// them. JavaScript says what each case is: whether it compiles, and whether a `{` there
// opens an object literal, a class or a block.
{
  // Not compileFunction(), which stops Node on an error in some of these.
  const inFunction = code => `x = async function* () { ${code}\n};`;
  const compiles = code => { try { new Function(inFunction(code)); return true; } catch { return false; } };
  const reports = code => scan(`const l = lv.label(s, {});\n${code}`).length;
  const put = (at, code) => at.replace("M", () => code);

  // Each compiles for what it is the inside of, and for nothing else.
  const INSIDES = { object: "{ a() { }, b() { } }", class: "{ a() { } static b() { } }", block: "{ if (1) ; }" };
  const kindAt = at => Object.keys(INSIDES).filter(kind => compiles(put(at, INSIDES[kind]))).join(" and ");

  // ---- positions: M is where the `{` goes

  const positions = { object: new Set(), class: new Set(), block: new Set() };
  for (const [kind, list] of Object.entries({
    object: [
      "x = M;", "(M);", "x = (M);", "x = ((M));", "f(M);", "f(y, M);", "f(...M);", "new f(M);", "x = [M];", "x = [y, M];", "x = [...M];", "x = [, M];",
      "x = { a: M };", "x = { ...M };", "x = { [M]: 1 };", "x = { [M]() { } };", "x = { a: y, b: M };", "x = { default: M };", "x = { case: M };",
      "for (M;;) ;", "for (; M;) ;", "for (;; M) ;", "for (let a = M;;) ;", "for (let a = 1; M; a++) ;", "for (let a = 1; a; M) ;",
      "for (;\nM;) ;", "for (; y; y, M) ;", "for (const a of M) ;", "for (a of M) ;", "for (const a in M) ;", "for (a in M) ;",
      "for await (const a of M) ;", "for await (a of M) ;", "for (f(M).a of y) ;",
      "if (M) ;", "while (M) ;", "switch (M) { }", "do ; while (M)", "with (M) ;", "if (y) ; else (M);",
      "switch (x) { case M: }", "switch (x) { case y, M: }", "switch (x) { case y ? z : M: }", "switch (x) { case y: x = M }",
      "let a = M;", "let a, b = M;",
      "class A { a = M }", "class A { static a = M; }", "class A { #a = M }", "class A { 'a' = M }", "class A { [M]; }", "class A { [M]() { } }",
      "class A { static { x = M; } }", "class A { static { f(M); } }", "class A extends M { }", "class A extends M.a { }",
      "x = `${M}`;", "x = `${y}${M}`;", "f`${M}`;", "x = `${`${M}`}`;",
      "return M;", "return M.a;", "throw M;", "yield M;", "yield* M;", "await M;", "x = typeof M;", "void M;", "delete M.a;", "new M.a;",
      "x = y in M;", "x = y instanceof M;", "x = M ? y : z;", "x = y ? M : z;", "x = y ? z : M;", "x = y ? z.default : M;", "x = y ? z.case.b : M;",
      "x = () => (M);", "x = a => (M);", "x = async () => (M);", "x = y => z, M;", "import(M);", "x = y?.[M];", "x = y[M];", "x = y?.(M);",
      "if (y) x = M;", "a: x = M;", "x = y\n+ M;", "x =\nM;", "return y,\nM;",
    ],
    class: [
      "class A M", "class A\nM", "x = class M;", "x = class A M;", "class A extends B M", "class A extends B.c M", "class A extends B[0] M",
      "class A extends f(x) M", "class A extends f({ }) M", "class A extends f(x).g(y) M", "class A extends (x, y) M", "class A extends f`x` M",
      "class A extends f`${{ }}` M", "class A extends class { } M", "class A extends function () { } M", "class A extends class { }.f(x) M",
      "class A extends { }.f(x) M", "x = class extends { }.f(x) M;", "class A extends { }.a M", "class A extends { }[0](x) M", "class A extends { }?.f(x) M", "class A extends null M",
      "class A extends { }`x`.f(x) M", "class A extends { }`${x}`.f(x) M",
      "class A extends function () { }.bind(x) M", "class A extends class extends B { } M", "class A extends [].f(x) M", "class A extends new f(x) M",
      "if (1) { class A M }", "x = { a: class M };", "x = `${class M}`;", "x = y => class M;", "x = [class A extends f(x) M];", "a: { class A extends f(x) M }",
    ],
    block: [
      "M", "; M", "{ M }", "{ } M", "if (1) M", "if (1) ; else M", "if (f(1)) M", "while (0) M", "do M while (0)", "for (;;) M", "for (;;) { ; M }",
      "for (const a of x) M", "for (let a = f(1); a; a++) M", "for await (const a of x) M", "with (x) M", "try M finally { }", "try { } catch M",
      "try { } catch (e) M", "try { } finally M", "switch (x) { case 1: M }", "switch (x) { case 'a': M }", "switch (x) { case y.z: M }",
      "switch (x) { default: M }", "switch (x) { case 1: f({ }); default: M }", "switch (x) { case 1: ; M }", "x = () => M;", "x = async a => M;",
      "f(() => M);", "for (; f(() => M);) ;", "for (; f(function () { ; M });) ;", "function f() M", "x = function () M;", "x = function* f() M;",
      "x = { f() M };", "x = { get a() M };", "x = { if() M };", "class A { f() M }", "class A { static M }", "class A { static { ; M } }",
      "class A { } M", "class A { } if (1) M", "class A extends B { } if (1) M", "x.class = function () M;", "x = [y.class]; if (1) M",
      "x = { class: 1 }; if (1) M", "if (1) { x = { class: 1 } } if (1) M", "do ; while (0) M", "x = `${() => M}`;", "x = `${function () M}`;",
    ],
  })) {
    eq(list.filter(at => kindAt(at) !== kind), [], `what JavaScript takes for the inside of a ${kind}`);
    for (const at of list) positions[kind].add(at);
  }

  // A list of parameters and a pattern are searched whole, and so are the parentheses
  // before the body of a class, so that a name which only a method in one of these binds
  // is taken for bound in the rest of the file too. That costs reports and makes none.
  const searched = ["for (const { a = M } of y) ;", "function f(a = M) { }", "x = (a = M) => y;", "x = ({ a = M }) => y;", "x = { f(a = M) { } };",
                    "try { } catch ({ a = M }) { }", "let { a = M } = y;", "[x = M] = y;", "({ a: x = M } = y);", "({ [M]: x } = y);",
                    "class A extends f(M) { }", "x = class extends (M) { };"];
  eq(searched.filter(at => kindAt(at) !== "object"), [], "what JavaScript takes for an object literal in a pattern");

  // After every keyword and punctuator, wherever that can be put together from these.
  const AROUND = [
    ["", ["", " while (0)", " catch { }", " finally { }", " : z"]], ["x ", ["", ")", "]", " : z", ".a"]], ["x = ", ["", " : z", ")", "]"]], ["x = y ", ["", " : z"]],
    ["if (1) ", [""]], ["if (1) ; ", [""]], ["if (", [") ;"]], ["while (", [") ;"]], ["do ; while (0", [""]], ["try { } ", [""]],
    ["switch (x) { ", [": }", " }"]], ["switch (x) { case y", [": }", " }"]], ["for (", [";;) ;", " of y) ;"]], ["for (x ", [") ;"]],
    ["for (let a ", [") ;", ";;) ;"]], ["for (;", [") ;", ";) ;"]], ["for await (x ", [") ;"]], ["class A { ", [" }", "]; }"]], ["class A { a ", [" }"]],
    ["class A ", ["", " { }"]], ["x = class ", ["", " { }"]], ["class A extends y ", [""]], ["f(", [")"]], ["x = [", ["]"]], ["x = [y", ["]"]],
    ["x = { ", [" }", "]: 1 }"]], ["x = { a ", [" }", ") { } }"]], ["x = () ", [""]], ["x = `$", ["}`"]], ["x = (y ", [")"]],
  ];
  const ends = [];   // of each position found: whether it is a block, and what is before it
  const bare = [];   // the tokens that no object literal can follow in any of those
  for (const token of [...KEYWORDS, ...PUNCTUATORS]) {
    let found = false;
    const look = (before, sp, after) => {
      const at = `${before}${token}${sp}M${after}`;
      const kind = kindAt(at);
      if (!positions[kind]) return;   // it takes none of them, or all, as the text of a template
      if (kind === "object") found = true;
      if (kind === "block") ends.push({ at, doubt: sp === "\n" || token === ":" });
      else positions[kind].add(at);
    };
    for (const [before, afters] of AROUND) for (const after of afters) look(before, " ", after);
    for (const [before, after] of [["", ""], ["x ", ""], ["x = ", ""], ["x = y ", ""], ["f(", ")"], ["for (;", ";) ;"]]) look(before, "\n", after);
    if (!found) bare.push(token);
  }
  // A new keyword is either here or has a position.
  eq(bare.join(" "), "null false true if else var this do while for break continue switch default try catch finally function debugger with class " +
     "const enum export import super using implements interface let package private protected public static } ) ] . ++ -- ?. => # @",
     "the tokens that no object literal follows");

  const METHODS = ["if(NAME) { B }", "while(NAME) { B }", "for(NAME) { B }", "switch(NAME) { B }", "'go'(NAME) { B }", "1(NAME) { B }", "[k](NAME) { B }",
                   "get a() { return 1; }C set if(NAME) { B }", "a() { }C async *if(NAME) { B }"];
  for (const kind of ["object", "class"]) {
    ok(positions[kind].size > (kind === "object" ? 300 : 30), `there are positions for an ${kind}: ${positions[kind].size}`);
    for (const method of METHODS) {
      const inside = `{ ${method.replace("C", kind === "object" ? "," : "").replace("B", "l.push(1);")} }`;
      const wrong = [...positions[kind]].filter(at => {
        const code = name => inFunction(put(at, inside.replace("NAME", name)));
        return !compiles(put(at, inside.replace("NAME", "l"))) || reports(code("l")) !== 0 || reports(code("other")) !== 1;
      });
      if (kind === "object") wrong.push(...searched.filter(at => reports(inFunction(put(at, inside.replace("NAME", "l"))))));
      eq(wrong.slice(0, 3), [], `${method} in an ${kind}`);
    }
    // A getter binds nothing.
    eq([...positions[kind]].filter(at => reports(inFunction(put(at, "{ get if() { l.push(1); } }"))) !== 1).slice(0, 3), [], `a getter in an ${kind}`);
  }
  // In a block these are statements, which bind nothing. One that could be an object
  // literal by the tokens before it is not looked at that closely, and goes unreported.
  for (const code of ["if (l) { l.push(1); }", "while (l) { l.push(1); }", "for (; l;) { l.push(1); }", "switch (l) { case 1: l.push(1); }"]) {
    const missed = list => list.filter(at => reports(inFunction(put(at, `{ ${code} }`))) !== 1).slice(0, 3);
    eq(missed([...positions.block]), [], `${code} in a block`);
    eq(missed(ends.filter(e => !e.doubt).map(e => e.at)), [], `${code} in a block after any token`);
  }

  // ---- targets: what gives a name another value

  // An assignment is what JavaScript takes after a property and not after a number.
  const ASSIGN = PUNCTUATORS.filter(op => compiles(`x.a ${op} y;`) && !compiles(`1 ${op} y;`));
  const BINARY = PUNCTUATORS.filter(op => compiles(`1 ${op} y;`) && compiles(`y ${op} (1);`));
  const UNARY = [...KEYWORDS, ...PUNCTUATORS].filter(op => compiles(`x = ${op} 1;`) || compiles(`${op} y.a;`) && !compiles(`${op} 1;`) && !compiles(`let ${op};`));
  eq([ASSIGN.length, ASSIGN.includes("="), ASSIGN.includes(">>>="), BINARY.includes("==="), BINARY.includes("+")], [16, true, true, true, true], "the operators");

  const WRAPS = ["NAME", "(NAME)", "((NAME))"];
  const PATTERNS = [...WRAPS.flatMap(w => [`[${w}]`, `[y.a, ${w}]`, `[...${w}]`, `[${w} = 1]`, `[[${w}]]`, `{ a: ${w} }`, `{ a: ${w} = 1 }`, `{ ...${w} }`,
                                           `{ a: [{ b: ${w} }] }`]), "{ NAME }", "{ NAME = 1 }", "{ b: y.a, NAME }"];
  const patterns = PATTERNS.map(p => `${p} = y`);
  const bareName = patterns.filter(p => !p.includes("(")), inParentheses = patterns.filter(p => p.includes("("));
  const simple = WRAPS.flatMap(w => [...ASSIGN.flatMap(op => [`${w} ${op} y`, `${w}\n${op} y`]), `${w}++`, `${w}--`, `++${w}`, `--${w}`, `++\n${w}`, `y + ++${w}`]);
  const loops = [...WRAPS, ...PATTERNS].flatMap(t => ["for (T of y) ;", "for (T in y) ;", "for await (T of y) ;"].map(loop => loop.replace("T", () => t)));
  const outcome = (code, name) => reports(`${inFunction(code.replace(/\bNAME\b/g, name))}\nl.push(1);`);
  const check = (what, cases) => {
    const wrong = cases.filter(code => !compiles(code.replace(/\bNAME\b/g, "l")) || outcome(code, "l") !== 0 || outcome(code, "other") !== 1);
    eq(wrong.slice(0, 3), [], what);
  };
  for (const at of ["M", "{ M }", "if (1) M", "x = async () => { M };", "x = { f() { } }; M", "a: M", "x\nM"]) check(`a loop in ${at}`, loops.map(code => put(at, code)));
  // Every expression goes where an object literal can, in parentheses if it has to. What is
  // before a pattern matters to the scan, so each position gets every pattern. The others
  // are read without looking there, so it gets one in seven of those, and of the patterns
  // with parentheses in them, which only the inside tells apart, one in three.
  const spots = [...positions.object, "M;", "{ M }", "if (1) M;", "if (1) ; else M;", "do M; while (0)", "let a\nM;", "x = () => M;"];
  const whole = new Set();
  const expressions = spots.flatMap((at, n) => [...bareName, ...inParentheses.filter((_, k) => k % 3 === n % 3), ...simple.filter((_, k) => k % 7 === n % 7)].map(code => {
    const plain = put(at, code);
    // Before a .a or a (x) it would be another expression.
    if (/M[.(]/.test(at) || !compiles(plain.replace(/\bNAME\b/g, "l"))) return put(at, `(${code})`);
    whole.add(code);
    return plain;
  }));
  check("an assignment in every position", expressions);
  eq([...patterns, ...simple].filter(code => !whole.has(code)), [], "each is somewhere without parentheses");

  // What only mentions the name, which must go on being reported.
  const uses = [
    ...BINARY.flatMap(op => [`l ${op} y;`, `(l) ${op} y;`, `y ${op} l;`, `y ${op} (l);`]),
    ...UNARY.filter(op => op !== "++" && op !== "--").flatMap(op => [`x = ${op} l;`, `x = ${op} (l);`]).filter(compiles),
    ...ASSIGN.flatMap(op => [`l.x ${op} y;`, `(l.x) ${op} y;`, `(l).x ${op} y;`, `l[0] ${op} y;`, `y.a ${op} l;`, `y.a ${op} (l);`, `y[l] ${op} y;`, `y.l ${op} y;`]),
    ...["++", "--"].flatMap(op => [`${op}l.x;`, `${op}(l).x;`, `${op}(l.x);`, `${op}l[0];`, `${op}y.l;`, `l.x${op};`, `(l.x)${op};`, `y[l]${op};`, `y${op}\nl.x;`,
                                   `if (l) ${op}y;`, `while (l) ${op}y;`, `for (; l;) ${op}y;`]),
    "f((l));", "(l).value();", "((l)).value();", "x = l ? y : z;", "x = y ? (l) : z;", "x = [l, (l)];", "x = { l, a: l, b: (l) };", "x = `${l}${(l)}`;",
    "return l;", "return (l);", "for (y.a of l) ;", "for (y.a in (l)) ;", "if (y) (l); else l;",
  ];
  eq(uses.filter(code => !compiles(code) || outcome(code, "l") !== 1), [], "what only mentions the name");

  // Where a report would be right and there is none, because the scan is in doubt.
  eq(["if (1) ; a: { if (l) { l.push(1); } }", "f()[0]\n{ if (l) { l.push(1); } }", "switch (x) { case -1: { if (l) { l.push(1); } } }",
      "[y[l]] = x; l.push(1);", "l\n++x; l.push(1);"].filter(code => !compiles(code) || reports(inFunction(code)) !== 0), [], "in doubt it says nothing");
}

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
flags(`const o = lv.obj(s, {});\no.push(1);  /* // check-js-api: wrong kind on purpose */`, ["o.push"], "a marker in a block comment");
// The scan reads JavaScript as the JSX transform does (tools/test-jsx.mjs).
flags(`const l = lv.label(s, {});\nx.return / 2; l.push(1); y = "/";`, ["l.push"], "after a division by a property called return");
quiet(`const l = lv.label(s, {});\nexport default /l.push(1)/;`, "in a regex after default");

// A name is the widget only if that is the whole of what it was given.
quiet(`const page = lv.tabview(s, {}).addTab("a");\npage.clean();`, "a tab page is not the tabview");
quiet(`const n = lv.label(s, {}) && rows;\nn.push(1);`, "nor is what follows an operator");
quiet(`const x = lv.label(s, {})[k];\nx.push(1);`, "or an index");
quiet(`const x = lv.label(s, {}) instanceof Y;\nx.push(1);`, "or a word on the same line");
quiet(`const x = lv.label(s, {}).on("click", f).add;\nx.push(1);`, "or a property at the end of a chain");
flags(`const l = lv.label(s, {})\n  .set({ w: 1 })\n  .on("click", f);\nl.push(1);`, ["l.push"], "a chain that ends in the widget");
quiet(`const x = lv.label(s, {}).set[0];\nx.push(1);`, "or of a method in it");
flags(`const f = () => l.push(1);\nconst l = lv.label(s, {})`, ["l.push"], "a declaration at the very end");
flags(`const l = lv.label(s, {})\nl.push(1)`, ["l.push"], "a declaration with no semicolon");
// Whatever ends the line, which ends a comment and an opt-out with it.
for (const eol of ["\n", "\r\n", "\r", "\u2028", "\u2029"]) {
  eq(scan(`const l = lv.label(s, {})${eol}l.push(1); // check-js-api: wrong kind on purpose${eol}l.push(2) // x${eol}l.push(3);`).map(p => p.line),
     [3, 4], `calls on lines that ${JSON.stringify(eol)} ends`);
}
flags(`const l = lv.label(s, {}), n = 1;\nl.push(1);`, ["l.push"], "or with another after it");

// ---------------------------------------------------------------- the parents

const parents = (src, expected, what) =>
  eq(findWrongParents(src, model).map(p => `${p.line} ${p.tag} in ${p.parent}`), expected, what);

for (const tag of ["roller", "tabview", "textarea"])
  parents(`const w = lv.${tag}(s, {});\nlv.label(w, { text: "x" });`, [`2 label in ${tag}`], `a widget in a ${tag}`);
parents(`lv.obj(lv.roller(s, {}))`, ["1 obj in roller"], "a parent made on the spot");
parents(`lv.obj(lv.roller(s, {}).set({ w: 1 }), {})`, ["1 obj in roller"], "and through a chain");
parents(`const r = lv.roller(s);\nconst l = lv.label(r, {});`, ["2 label in roller"], "in a declaration");
parents([...model.classOfTag.keys()].filter(t => !["roller", "tabview", "textarea"].includes(t))
  .map(t => `const ${t}_ = lv.${t}(s, {});\nlv.label(${t}_, {});`).join("\n"), [], "the kinds that take widgets");
parents(`const t = lv.tabview(s, {});\nconst page = t.addTab("a");\nlv.label(page, {});`, [], "a tab page");
parents(`const page = lv.tabview(s, {}).addTab("a");\nlv.label(page, {});\nlv.label(lv.tabview(s).addTab("b"));`, [],
        "a tab page made in one go");
parents(`const r = lv.roller(s, {});\nlv.label(f(r), {});\nlv.label(r.x, {});\nlv.label(a ? r : s, {});`, [],
        "an expression that only mentions one");
parents(`function f(r) { lv.label(r, {}); }\nconst r = lv.roller(s, {});`, [], "a parameter of the same name");
parents(`const s = lv.screen();\nlv.label(s, { x: lv.roller(s) });\nlv.label();`, [], "a roller that is not the parent");
parents(`const r = lv.roller(s, {});\nlv.label(r, {});  // check-js-api: wrong kind on purpose`, [], "on purpose");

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
eq(kinds("infinite"), "roller", "a field used in a statement about another");
eq(kinds("range"), "arc bar chart slider", "a chain of tests with no final else");
eq(kinds("text"), "button checkbox label", "the kinds a helper handles");
eq(kinds("value"), "arc bar checkbox dropdown led roller slider switch tabview textarea",
   "the kinds a helper handles, over two uses");
eq(kinds("seriesColor"), "chart", "a key only the maker reads");
ok(!props.set.has("seriesColor"), "and .set() does not");
eq(kinds("bg"), "any", "bg is applied to every widget by one helper");
eq(kinds("longMode"), "label", "a key only read for labels");
eq(kinds("disabled"), "arc button checkbox dropdown list_button roller slider switch textarea", "the kinds that can be disabled");
eq(kinds("trackColor"), "arc spinner", "a key read for two kinds");
eq(kinds("textColor"), "absent", "a key nothing reads");
// The compiler sees to a key that is missing there. This is for one that is left over.
eq(cSource.match(/\bkPropNames\[\] = \{([^}]*)\}/)?.[1].match(/\w+/g), [...props.all.keys()],
   "kPropNames has every key that is read, in that order, and no other");

// A new prop, read by `read` and applied by `apply`, with nothing else touched.
const RADIUS = '  in.held_number("radius", &p->radius);\n';
const APPLY_RADIUS = "  if (p.radius.given) lv_obj_set_style_radius(obj, LV_MAX(0, p.radius.v), 0);\n";
const READ = 'in.number("opa", &p->opa);';
const withSource = (read, apply) =>
  cSource.replace(RADIUS, () => `  ${read}\n${RADIUS}`).replace(APPLY_RADIUS, () => `  ${apply}\n${APPLY_RADIUS}`);
const withProp = (apply, read = READ) => derivePropModel(withSource(read, apply), model);
eq(kinds("opa", withProp("if (p.opa.given) lv_obj_set_style_opa(obj, 1, 0);")), "any", "a new prop is picked up");
eq(kinds("opa", withProp("if (lv_obj_check_type(obj, &lv_bar_class)) { if (p.opa.given) f(obj); }")),
   "bar", "a new prop inside a type test");
eq(kinds("opa", withProp("if (p.opa.given && lv_obj_has_class(obj, &lv_bar_class)) f(obj);")),
   "bar slider", "an is-a test lets in the makers derived from the class");
eq(kinds("opa", withProp("if (lv_obj_has_class(obj, &lv_arc_class)) f(obj, p.opa.v);")),
   "arc spinner", "a spinner being the other one");
eq(kinds("opa", withProp("if (lv_obj_has_class(obj, &lv_led_class)) f(obj, p.opa.v);")),
   "led", "an is-a test on a class no maker derives from");
eq(kinds("opa", withProp("if (lv_obj_has_class(other, &lv_led_class)) f(obj, p.opa.v);")),
   "any", "a type test of something else");
eq(kinds("opa", withProp("if (p.opa.given && lv_obj_check_type(obj, &lv_led_class)) f(obj);")),
   "led", "a type test inside a larger condition");
eq(kinds("opa", withProp("if (p.opa.given || lv_obj_check_type(obj, &lv_led_class)) f(obj);")),
   "any", "a type test that does not have to hold");
eq(kinds("opa", withProp("if (!lv_obj_check_type(obj, &lv_led_class)) f(obj, p.opa.v);")),
   "any", "a negated type test");
eq(kinds("opa", withProp("if (p.opa.given) { if (lv_obj_check_type(obj, &lv_led_class)) f(obj); else g(obj); }")),
   "any", "an else that handles the rest");
eq(kinds("opa", withProp("if (p.opa.given) { if (lv_obj_check_type(obj, &lv_led_class)) f(obj); g(obj); }")),
   "any", "a second use in the same block, outside the test");
eq(kinds("opa", withProp("if (lv_obj_check_type(obj, &lv_led_class)) f(obj, p.opa.v); if (p.opa.given) g(obj);")),
   "any", "a second use in another statement");
eq(kinds("opa", withProp("if (lv_obj_check_type(obj, &lv_led_class)) f(obj, p.opa.v); g(obj);")),
   "led", "a statement that does not use the prop");
eq(kinds("opa", withProp("if (p.opa.given) elsewhere(obj);")), "any", "a helper this source does not define");
eq(kinds("opa", withProp("if (p.opa.given) f(obj);", `if (cls == &lv_led_class) ${READ}`)),
   "led", "a prop only read for one class");
eq(kinds("opa", withProp("if (lv_obj_has_class(obj, &lv_bar_class)) f(obj, p.opa.v);",
                         `if (cls == &lv_slider_class || cls == &lv_led_class) ${READ}`)),
   "slider", "a prop limited in both halves");
eq(kinds("opa", withProp("if (lv_obj_check_type(obj, &lv_bar_class)) f(obj, p.opa.v);",
                         `if (cls == &lv_led_class) ${READ}`)),
   "any", "two halves that contradict each other are taken as misread");

function propsThrow(cSrc, what) {
  try {
    derivePropModel(cSrc, model);
    failures.push([what, "an error", "no error"]);
  } catch {
    passed++;
  }
}
eq(kinds("w", derivePropModel(`static void re_apply_props(int x) {}\n${cSource}`, model)), "any", "a function whose name ends in another's is not it");
propsThrow(cSource.replaceAll("apply_props", "set_props"), "apply_props() renamed");
propsThrow(cSource.replaceAll("read_props", "get_props"), "read_props() renamed");
propsThrow(cSource.replaceAll("js_lv_make", "js_make"), "the maker renamed");
propsThrow(cSource.replace(/lv_obj_(check_type|has_class)/g, "lv_obj_is_kind"), "the type tests renamed");
propsThrow(cSource.replace(/^  +(if \(.*\) )?in\..*$/gm, ""), "nothing read");
const APPLY = "if (p.opa.given) f(obj);";
for (const [read, apply, what] of [
  ["in.number(name, &p->opa);", APPLY, "a key that is not a literal"],
  ["more_props(ctx, props, p);", APPLY, "props handed to a function that could read more keys"],
  ["more_props(in, p);", APPLY, "a reader handed to one"],
  ['JSValue v = JS_GetPropertyStr(ctx, props, "opa");', APPLY, "a key read around the reader"],
  ["PropReader more(ctx, props);", APPLY, "a second reader"],
  [READ, "", "a prop that is read and not applied"],
  ['in.number("opa", &opa);', APPLY, "a prop that is read into something else"],
  [READ, "more_props(obj, p);", "values handed to a function whole"],
]) propsThrow(withSource(read, apply), what);

// ---------------------------------------------------------------- the prop scan

const badProps = src => findBadProps(src, props, model);
const badKeys = (src, expected, what) => eq(badProps(src).map(p => p.key), expected, what);
const propsQuiet = (src, what) => badKeys(src, [], what);

// ---- what it must catch

badKeys(`lv.label(p, { textColor: "center" })`, ["textColor"], "an unknown key to a maker");
badKeys(`const l = lv.label(p, {});\nl.set({ opaque: 1 });`, ["opaque"], "an unknown key to .set()");
badKeys(`lv.label(p, {}).on("click", f).set({ lead: 1 })`, ["lead"], "through a chain");
badKeys(`lv.label(p, { points: 8 })`, ["points"], "a chart prop on a label");
badKeys(`lv.label(p, { "lead": 1, wrap, onClick() { go(1, 2); } })`, ["lead", "wrap", "onClick"],
        "quoted, shorthand and method keys");
badKeys(`lv.label(f(a, b), { lead: 1 })`, ["lead"], "after a parent with commas in it");
badKeys(`lv.label(p, { ...base, lead: 1, [k]: 2 })`, ["lead"], "beside a spread and a computed key");
badKeys(`const c = lv.chart(p, { seriesColor: 1 });\nc.set({ seriesColor: 2 });`, ["seriesColor"],
        "a creation-only key in .set()");
eq(badProps(`lv.label(p, {\n  w: 1,\n  lead: 2,\n})`).map(p => p.line), [3], "at the key's own line");

const said = src => badProps(src).map(describeBadProp).join("; ");
eq(said(`lv.obj(p, { flexAling: "center" })`),
   `"flexAling" on lv.obj() is not a prop, did you mean "flexAlign"?`, "a typo gets a suggestion");
eq(said(`lv.obj(p, { lead: 4 })`), `"lead" on lv.obj() is not a prop`, "a name near nothing does not");
eq(said(`lv.label(p, { pionts: 4 })`), `"pionts" on lv.label() is not a prop`,
   "nor is a prop of another widget suggested");
eq(said(`lv.box(p, { disabled: true })`), `"disabled" does nothing on lv.box(): only lv.button, a list's row, lv.slider, ` +
   `lv.switch, lv.arc, lv.checkbox, lv.roller, lv.dropdown, lv.textarea can use it`, "a row among the kinds is named");
eq(said(`lv.box(p, { range: [0, 1] }); lv.list(p, { longMode: "clip" })`),
   `"range" does nothing on lv.box(): only lv.slider, lv.bar, lv.arc, lv.chart can use it; ` +
   `"longMode" does nothing on lv.list(): only lv.label can use it`, "a box is checked as any other kind");
eq(said(`const l = lv.label(p);\nl.set({ points: 8 });`),
   `"points" does nothing on l (an lv.label): only lv.chart can use it`, "a wrong kind names the right one");
ok(/only read when the widget is created/.test(said(`lv.chart(p).set({ seriesColor: 2 })`)),
   "a creation-only key is explained");

// ---- what it must not catch

propsQuiet(`lv.chart(p, { points: 8, seriesColor: "#fff", w: "50%" })`, "valid keys");
propsQuiet(`lv.label(p, { text: f({ lead: 1 }), x: a ? 1 : 2, y: (1, 2) })`, "names inside a value");
propsQuiet("lv.label(p, { text: `${a, lead, b}`, w: 1 })", "a comma inside a template substitution");
propsQuiet(`lv.label(p, opts)`, "props in a variable");
propsQuiet(`lv.label(...args, { lead: 1 })`, "a spread argument");
propsQuiet(`lv.label(p, { lead: 1 }.x)`, "a literal that is not the argument");
propsQuiet(`lv.label(p, { get text() { return 1; } })`, "an accessor");
propsQuiet(`function f(l) { l.set({ lead: 1 }); }`, "a widget of unknown kind");
propsQuiet(`cache.set({ lead: 1 })`, "a .set() on something else");
propsQuiet(`lv.timer(5, { lead: 1 })`, "a call that makes no widget");
propsQuiet(`lv.label(p, { lead: 1 });  // check-js-api: ignored prop on purpose`, "a line marked on purpose");
badKeys(`lv.label(p, { lead: 1 });  // check-js-api: wrong kind on purpose`, ["lead"],
        "the methods' marker does not cover props");

// ---- JSX

const uiSource = readFileSync("app/lib/ui.js", "utf8");
const jsx = deriveJsxModel(uiSource, props, model);
const inJsx = src => findBadJsxProps(src, jsx, "test.jsx");
const badAttrs = (src, expected, what) => eq(inJsx(src).map(p => p.key), expected, what);
const saidJsx = src => inJsx(src).map(describeBadProp).join("; ");

eq(saidJsx(`<label flexAling="center" />`),
   `"flexAling" on <label> is not a prop, did you mean "flexAlign"?`, "a mistyped attribute");
badAttrs(`<label __proto__="a" text="b" />`, ["__proto__"], "what the runtime's tables inherit is no name of its own");
eq(saidJsx(`<label points={8} />`), `"points" does nothing on <label>: only <chart> can use it`,
   "a chart attribute on a label");
eq(saidJsx(`<label name="x" />`), `"name" does nothing on <label>: only <tab> can use it`,
   "the runtime's own prop on another tag");
eq(saidJsx(`<button onClik={f} />`), `"onClik" on <button> is not a prop, did you mean "onClick"?`,
   "a mistyped event");
badAttrs(`<obj {...rest} lead={1}><label wrap>{x ? <led opaque={1} /> : null}</label></obj>`,
         ["lead", "wrap", "opaque"], "nested elements, bare attributes, and beside a spread");
badAttrs(`<tabview><tab label="a" /></tabview>`, ["label"], "an unknown attribute on a parent-made tag");
eq(inJsx(`<obj {...rest}\n  w={1}\n  lead={2}\n/>`).map(p => p.line), [3], "at the attribute's own line");

eq(saidJsx(`<bar defaultValue={1} />`), `"defaultValue" does nothing on <bar>: only <slider>, <switch>, <arc>, ` +
   `<checkbox>, <roller>, <dropdown>, <textarea>, <tabview> can use it`, "the runtime's defaultValue on something nobody can change");
eq(saidJsx(`<slider defualtValue={1} />`), `"defualtValue" on <slider> is not a prop, did you mean "defaultValue"?`,
   "a mistyped defaultValue");
badAttrs(["slider", "switch", "arc", "checkbox", "roller", "dropdown", "textarea", "tabview"].map(t => `<${t} defaultValue={1} />`).join(";"),
         [], "defaultValue on every input");
badKeys(`lv.slider(p, { defaultValue: 1 })`, ["defaultValue"], "defaultValue without the runtime");

badAttrs(`<button key={1} ref={r} children="x" onClick={f} onLongPress={g} w={4} text="a" />`, [],
         "event props, key, ref and valid props");
badAttrs(`<chart seriesColor="#fff" />`, [], "a creation-only prop");
badAttrs(`<list><row text="a" onClick={f} /></list>`, [], "a row's text");
badAttrs(`<tabview><tab name="a" pad={2} /></tabview>`, [], "a tab's name");
badAttrs(`<list><row text="a" disabled gap={4} opacity={0.5} points={3} knob /></list>`, ["points", "knob"], "a row is checked by its class");
badAttrs(`<tabview><tab name="a" bg="none" disabled text="b" /></tabview>`, ["disabled", "text"], "and a page by that of an obj");
eq(saidJsx(`<box longMode="dots" disabled />`), `"longMode" does nothing on <box>: only <label> can use it; "disabled" does nothing ` +
   `on <box>: only <button>, <row>, <slider>, <switch>, <arc>, <checkbox>, <roller>, <dropdown>, <textarea> can use it`, "a box");
badAttrs(`<obj {...{ lead: 1 }} />`, [], "a spread");
badAttrs(`<Card lead={1} /> `, [], "a component's props");
badAttrs(`const s = "<label lead={1} />"; // <label lead={1} />`, [], "a string and a comment");
badAttrs(`<label\n  lead={1}  // check-js-api: ignored prop on purpose\n  wrap\n/>`, ["wrap"],
         "a marked attribute, and only that line");
badAttrs(`<label lead={1} /* check-js-api: ignored prop on purpose */ />`, [], "marked in a block comment");

const nested = (src, expected, what) =>
  eq(findWrongJsxParents(src, jsx, "test.jsx").map(p => `${p.line} ${describeWrongJsxParent(p)}`), expected, what);

nested(`<roller>\n  <label />\n</roller>`, ["2 <label> cannot go inside <roller>, which takes no children"], "an element in a roller");
nested(`<textarea>\n\n  hello\n</textarea>`, ["3 text cannot go inside <textarea>, which takes no children"], "text in a textarea");
nested(`<tabview>\n<label /><tab name="a"><label /></tab></tabview>`,
       ["2 <label> cannot go inside <tabview>, which takes only <tab>"], "anything but a tab in a tabview");
nested(`<tabview>hi<row /></tabview>`, ["1 text cannot go inside <tabview>, which takes only <tab>",
       "1 <row> cannot go inside <tabview>, which takes only <tab>"], "text and a row in one");
nested(`<roller><tab name="a" /></roller>`, ["1 <tab> cannot go inside <roller>, which takes no children"], "a tab elsewhere");
nested(`<roller>{on && <led />}{rows.map(r => <><bar /></>)}</roller>`,
       ["1 <led> cannot go inside <roller>, which takes no children",
        "1 <bar> cannot go inside <roller>, which takes no children"], "inside braces and a fragment");
const INSIDE = "1 text cannot go inside <roller>, which takes no children";
for (const code of ['"hi"', "'hi'", '""', "`hi`", " 1 ", "0", "-1.5", ".5", "1e-3", "0xff", "1_000", '/* why */ "hi"'])
  nested(`<roller>{${code}}</roller>`, [INSIDE], `${code} in braces`);
nested(`<roller><>{"hi"}</></roller>`, [INSIDE], "a literal in a fragment");
nested(`<tabview>{"hi"}</tabview>`, ["1 text cannot go inside <tabview>, which takes only <tab>"], "a literal in a tabview");
nested(`<roller>\n  {\n    "hi"\n  }\n</roller>`, ["3 text cannot go inside <roller>, which takes no children"], "at the literal's own line");
nested(`<roller>\n  {"hi" // check-js-api: wrong kind on purpose\n  }\n</roller>`, [], "a literal marked on purpose");
for (const code of ["text", "f()", "f(1)", '"a" + b', 'on && "hi"', "`${a}`", "`a${1}`", "a1", "1n", "/1/", "null", "false", "[]", '"a".length'])
  nested(`<roller>{${code}}</roller>`, [], `${code} in braces, which may be anything`);
nested(`<obj>{"hi"}{1}</obj>`, [], "a literal where text is fine");
nested(`<obj>text<label />{x}<roller /><button>a<led /></button><arc><label /></arc></obj>`, [], "what other elements hold");
nested(`<roller>\n  {/* nothing */}\n</roller>`, [], "a roller with only a comment in it");
nested(`<roller>\n  {// nothing\n  }\n</roller>`, [], "or a // comment");
for (const code of ['"hi"', "`hi`", "5", "-1.5", ".5", "1e-3", "1_000"]) {
  nested(`<roller>{/* a */ ${code} /* b */}</roller>`, [INSIDE], `${code} between two comments`);
  nested(`<roller>{// a\n${code} // b\n}</roller>`, [INSIDE.replace("1", "2")], `${code} between two // comments`);
}
nested(`<roller>{- /* a */ 5}</roller>`, [INSIDE], "a comment inside a negative number");
for (const code of ["n /* a */", "1 /* a */ + n", "/1/ /* a */", "`a${1}` /* a */", "`${1}` /* a */", "1 /* a */ + '1'"])
  nested(`<roller>{${code}}</roller>`, [], `${code} in braces, which may be anything`);
nested(`<roller><Rows /></roller>`, [], "a component, which may render nothing");
nested(`<roller><Card><label /></Card></roller>`, [], "or do anything with its own children");
nested(`<roller options={f(<label />)} /> `, [], "an element in an attribute");
nested(`<roller><Card icon={<label />} /></roller>`, [], "or in a child's");
nested(`<obj><roller /><label /></obj>`, [], "an element after a roller");
nested(`<><roller></roller><label /></>`, [], "or after one that is closed");
nested(`<roller>\n  <label // check-js-api: wrong kind on purpose\n  />\n</roller>`, [], "an element marked on purpose");

for (const name of ["NOT_A_PROP", "EVENTS", "PARENT_MADE", "INPUT", "addTab"]) {
  let threw = false;
  try { deriveJsxModel(uiSource.replaceAll(name, "moved"), props, model); } catch { threw = true; }
  ok(threw, `${name} missing from the runtime stops the tool`);
}

// ---------------------------------------------------------------- what a widget is made with

// test_props in the host build holds kMade[] to LVGL and the runtime to both, and
// test-ui.mjs holds the runtime to the mock. Here the mock is held to kMade[] and the
// docs to the mock, over every maker the C has and what a parent makes.
{
  const kinds = [...model.classOfTag.keys(), ...jsx.parentOf.keys()];
  const table = rows => rows.map(r => r.join(" ")).sort();
  const made = table(kinds.map(tag =>
    [tag, !MADE_WITHOUT.clickable.includes(tag), !MADE_WITHOUT.scroll.includes(tag), `"${MADE_FLEX[tag] ?? "none"}"`]));
  eq([...MADE_WITHOUT.clickable, ...MADE_WITHOUT.scroll, ...Object.keys(MADE_FLEX)].filter(tag => !kinds.includes(tag)),
     [], "the mock's tables name only kinds there are");

  const kMade = readFileSync("firmware/host-test/tests/test_props.cpp", "utf8").match(/\bkMade\[\] = \{\n([\s\S]*?)\n\};/)[1];
  eq(table([...kMade.matchAll(/\{"(\w+)", "[^"]*", (\w+), (\w+)(?:, ("[\w-]+"))?\}/g)]
       .map(([, tag, clickable, scroll, flex]) => [tag, clickable, scroll, flex ?? '"none"'])),
     made, "kMade[] in test_props.cpp has every kind, as the mock makes it");

  // "the row `.add()` returns" is the tag that the kind with that method makes.
  const kindOf = name => {
    const method = name.match(/^the \w+ `\.(\w+)\(\)` returns$/)?.[1];
    const maker = [...jsx.parentOf].find(([, parent]) => model.classesOfMethod.get(method)?.has(model.classOfTag.get(parent)));
    return maker?.[0] ?? name;
  };
  const section = readFileSync("docs/binding-api.md", "utf8").split("### Touch and scrolling\n")[1].split("\n### ")[0];
  const [head, , ...rows] = section.split("\n").filter(line => line.startsWith("|"))
    .map(line => line.slice(1, -1).split("|").map(cell => cell.trim()));
  eq(head, ["Widget", "`clickable`", "`scroll`", "`flex`"], "the columns of the table in docs/binding-api.md");
  eq(table(rows.flatMap(([names, ...cells]) =>
       names.split(/, (?:and )?/).map(name => [kindOf(name), ...cells.map(cell => cell.replace(/^`(.*)`$/, "$1"))]))),
     made, "docs/binding-api.md says what every kind is made with, as the mock makes it");

  // How large each is without `w` and `h`. test_props measures what kSizes[] and kSized[]
  // say, and the docs are held to both, the sizes given in passing included.
  const hostTest = readFileSync("firmware/host-test/tests/test_props.cpp", "utf8");
  const rowsOf = name => hostTest.match(new RegExp(`\\b${name}\\[\\] = \\{\\n([\\s\\S]*?)\\n\\};`))[1].split("\n")
    .map(row => row.match(/^ +\{(.*)\},$/)[1].match(/"(?:[^"\\]|\\.)*"|[^\s,]+/g).map(cell => JSON.parse(cell)));
  const sizes = rowsOf("kSizes");
  eq(sizes.map(([tag]) => tag).sort(), [...kinds].sort(), "kSizes[] in test_props.cpp has every kind");

  const sizeSection = readFileSync("docs/binding-api.md", "utf8").split("### Default sizes\n")[1].split("\n### ")[0];
  const [sizeHead, , ...sizeRows] = sizeSection.split("\n").filter(line => line.startsWith("|"))
    .map(line => line.slice(1, -1).split("|").map(cell => cell.trim()));
  eq(sizeHead, ["Widget", "Width", "Height", "What it follows"], "the columns of the sizes table in docs/binding-api.md");
  const cell = (n, of) => of === "rest" ? `${n} (the rest)` : of ? `${n} (\`"${of}"\`)` : `${n}`;
  eq(table(sizeRows.map(([name, w, h]) => [kindOf(name), w, h])),
     table(sizes.map(([tag, w, h, ofW, ofH]) => [tag, cell(w, ofW), cell(h, ofH)])),
     "docs/binding-api.md says how large every kind is, as kSizes[] does");
  eq(table(sizeRows.flatMap(([name, , , follows]) =>
       [...follows.matchAll(/`([^`]+)` is (\d+) x (\d+)/g)].map(([, ...sized]) => [kindOf(name), ...sized]))),
     table(rowsOf("kSized").map(([tag, props, ...size]) => [tag, props.replaceAll("'", '"'), ...size])),
     "and with the props it gives a size for, as kSized[] does");
}

// ---------------------------------------------------------------- what can be disabled

eq(CAN_BE_DISABLED.map(tag => tag === "row" ? "list_button" : tag).sort().join(" "), kinds("disabled"),
   "the mock disables the kinds that the C does");

// ---------------------------------------------------------------- events

// kEvents[] is what .on() accepts. Everything else that lists the names is held to it,
// and which kinds raise the events that not every kind does is held to kHandled[], which
// test_ownership in the host build finds out with a finger.
{
  const rowsOf = (source, name) => source.match(new RegExp(`\\b${name}\\[\\] = \\{([\\s\\S]*?)\\};`))[1];
  const names = [...rowsOf(cSource, "kEvents").matchAll(/\{"(\w+)", LV_EVENT_\w+\}/g)].map(m => m[1]).sort();
  ok(names.length > 0, "kEvents[] has rows");
  eq(cSource.match(/unknown event \(([\w/]+)\)/)[1].split("/").sort(), names, "the error for an unknown event lists kEvents[]");

  const hostTest = readFileSync("firmware/host-test/tests/test_ownership.cpp", "utf8");
  eq([...rowsOf(hostTest, "kEventNames").matchAll(/"(\w+)"/g)].map(m => m[1]).sort(), names,
     "kEventNames[] in test_ownership.cpp lists kEvents[]");

  const section = readFileSync("docs/binding-api.md", "utf8").split("### Events\n")[1].split("\n### ")[0];
  const [head, , ...rows] = section.split("\n").filter(line => line.startsWith("|"))
    .map(line => line.slice(1, -1).split("|").map(cell => cell.trim()));
  eq(head, ["Event", "Raised by", "When"], "the columns of the events table in docs/binding-api.md");
  eq(rows.map(([name]) => name.replace(/^`"(.*)"`$/, "$1")).sort(), names, "docs/binding-api.md lists every event in kEvents[]");

  const handled = [...rowsOf(hostTest, "kHandled").matchAll(/\{"([\w ]+)", ".*", (?:kTouchOnly|"([\w ]+)")\}/g)]
    .map(([, tag, fires]) => [tag, fires?.split(" ") ?? []]);
  eq(handled.map(([tag]) => tag).filter(tag => model.classOfTag.has(tag)).sort(), [...model.classOfTag.keys()].sort(),
     "kHandled[] is read in full");
  // The tabview's own touches need a gap that `pad` makes, so its row has "change" alone.
  const touches = hostTest.match(/\bkTouchOnly = "([\w ]+)"/)[1].split(" ").sort();
  eq(handled.filter(([tag, fires]) => tag !== "tabview" && fires.length && !touches.every(e => fires.includes(e)))
       .map(([tag]) => tag), [], "the kinds in kHandled[] with a list of their own raise every touch as well");
  for (const [name, by] of rows) {
    if (by === "any clickable widget") continue;
    const event = name.replace(/^`"(.*)"`$/, "$1");
    eq(by.split(", ").sort(), handled.filter(([, fires]) => fires.includes(event)).map(([tag]) => tag).sort(),
       `docs/binding-api.md says which kinds raise ${event}`);
  }
  eq(rows.filter(([, by]) => by === "any clickable widget").map(([name]) => name.replace(/^`"(.*)"`$/, "$1")).sort(),
     touches, "and which any widget raises that can be touched");

  const inRuntime = [...uiSource.match(/\bconst EVENTS = \{([\s\S]*?)\};/)[1].matchAll(/(\w+): "(\w+)"/g)];
  eq(inRuntime.map(m => m[2]).sort(), names, "EVENTS in app/lib/ui.js has a prop for every event");
  eq(inRuntime.filter(([, prop, event]) => prop.slice(2).toLowerCase() !== event).map(m => m[1]), [], "and each is for the event it names");
  const listed = readFileSync("docs/ui-runtime.md", "utf8").split("### Event props\n")[1].split(" — ")[0];
  eq([...listed.matchAll(/`(\w+)`/g)].map(m => m[1]).sort(), inRuntime.map(m => m[1]).sort(),
     "docs/ui-runtime.md lists every event prop");

  // The mock takes and raises the same ones, null being any widget that can be touched.
  eq(Object.keys(RAISES).sort(), names, "RAISES in tools/lv-mock.mjs has every event");
  eq(Object.keys(RAISES).filter(event => !RAISES[event]).sort(), touches, "and the touches are for any kind");
  for (const event of names.filter(event => RAISES[event]))
    eq([...RAISES[event]].sort(), handled.filter(([, fires]) => fires.includes(event)).map(([tag]) => tag).sort(),
       `and the kinds that raise ${event}`);
  let said = "";
  try { makeLv().lv.screen().on("tap", () => {}); } catch (e) { said = e.message; }
  eq(said, cSource.match(/"(unknown event [^"]+)"/)[1], "the mock's error for an unknown event is the board's");
}

// ---------------------------------------------------------------- symbols

const symbols = deriveSymbols(cSource);
eq(symbols.map(([name]) => name), Object.keys(SYMBOLS), "kSymbols[] and the tools' table list the same names");
eq(symbols.filter(([name, macro]) => name !== macro.toLowerCase()), [], "each name is its macro in lower case");
{
  const section = readFileSync("docs/binding-api.md", "utf8").split("### Symbols")[1].split("\n### ")[0];
  const listed = [...section.matchAll(/^\| `(\w+)` \| `U\+(\w+)` \|$/gm)].map(m => [m[1], parseInt(m[2], 16)]);
  eq(listed, Object.entries(SYMBOLS), "docs/binding-api.md lists every symbol and its code point");
}
{
  let threw = false;
  try { deriveSymbols(cSource.replace("kSymbols[]", "kIcons[]")); } catch { threw = true; }
  ok(threw, "the symbol table renamed stops the tool");
}

const names = new Set(Object.keys(SYMBOLS));
eq(findUnknownSymbols(`f(lv.symbol.ok);\ng(lv.symbol.tick, lv.symbol?.cross);`, names),
   [{ line: 2, name: "tick" }, { line: 2, name: "cross" }], "a symbol there is no such name for");
eq(findUnknownSymbols(`a.lv.symbol.tick; lv.symbols.tick; [lv, symbol.tick]; lv.symbol; lv.symbol[k]; "lv.symbol.tick"`, names),
   [], "only a name read off the real table");

// ---------------------------------------------------------------- characters

// Each finding as its line, its characters' code points and `!` if it fails.
const chars = (src, written) => findUndrawable(src, model, written)
  .map(f => `${f.line}:${f.code.toString(16)}${f.drawn ? "!" : ""}`);
const finds = (src, expected, what) => eq(chars(src), expected, what);

// ---- certainly a widget's text

finds(`lv.label(p, { text: "é" })`, ["1:e9!"], "a maker's text");
finds(`lv.label(p, { "text": "é" })`, ["1:e9!"], "under a quoted key");
finds(`lv.textarea(p, { placeholder: "é" })`, ["1:e9!"], "a placeholder");
finds(`lv.roller(p, { options: ["a", "é"] })`, ["1:e9!"], "an option");
finds(`const l = lv.label(p);\nl.set({ w: 1, text: "é" });`, ["2:e9!"], ".set() on a widget");
finds(`lv.list(p).add("é"); lv.tabview(p).addTab("è");`, ["1:e9!", "1:e8!"], "a row and a tab");
finds(`h("label", { text: "é" })`, ["1:e9!"], "an element's text");
finds(`h("tab", { name: "é" })`, ["1:e9!"], "a tab element's name");
finds(`h("label", null, "a", x && "é")`, ["1:e9!"], "an element's children");
finds(`lv.label(p, { text: (done ? "✓ " : "· ") + t })`, ["1:2713!", "1:b7!"], "through ?: and +");
finds('lv.label(p, { text: `${a}×${b ? "é" : ""}` })', ["1:e9!", "1:d7!"], "a template and what is in it");
finds(`f("é"); lv.label(p, { text: "é" })`, ["1:e9!"], "certain wins over possible on one line");
finds(`lv.label(p, { text: "é" }); f("é")`, ["1:e9!"], "in either order");

// ---- possibly

finds(`const TICK = "✓";`, ["1:2713"], "a constant");
finds(`h(Card, { text: "é" })`, ["1:e9"], "a component's prop");
finds(`h("label", { name: "é" })`, ["1:e9"], "a prop that is not text");
finds(`x.h("label", { text: "é" })`, ["1:e9"], "some other h()");
finds(`store.set({ text: "é" }); names.add("é");`, ["1:e9"], ".set() and .add() on something else");
finds(`lv.chart(p).push("é")`, ["1:e9"], "another method");
finds(`lv.label(p, { text: t.replace("…", "") })`, ["1:2026"], "an argument");
finds(`lv.label(p, { text: names["é"] })`, ["1:e9"], "an index");
finds(`lv.label(p, { text: f(a)("é") + b[0]["è"] })`, ["1:e9", "1:e8"], "a call and an index on a result");
finds(`lv.label(p, { text: { a: "é" }.a })`, ["1:e9"], "inside an object");
finds(`lv.label(p, { text: x === "é" ? 1 : "è" === x })`, ["1:e9", "1:e8"], "either side of a comparison");
finds('lv.label(p, { text: x === `é${y}` })', ["1:e9"], "a template compared");
finds(`lv.label(p, { text: "é".length + "è"?.length + "ê"[0] })`, ["1:e9", "1:e8", "1:ea"],
      "a literal something is read off");
finds(`lv.label(p, { text(a = "é") {} })`, ["1:e9"], "a method called text");
finds(`lv.label(p).on({ text: "é" }); lv.list(p).on("é");`, ["1:e9"], "a method that sets no text");
finds(`"é"; h; h("label"); lv.label(); h`, ["1:e9"], "an h that is not called, and calls with no props");
finds(`throw new Error("a — b")`, ["1:2014"], "an error's message");
finds(`lv.label(p, { text: f(] }); "é"`, ["1:e9"], "a file that does not parse does not hang it");
finds(`"è"; lv.label(p, { text: f(] })`, ["1:e8"], "or make text of what came before");
finds(`console.log("a"; "é"`, ["1:e9"], "nor does a call that never ends");

// ---- escapes and lines

finds(String.raw`f("\u2713", "\u{1F600}", "\uD83D\uDE01", "\xe9")`,
      ["1:2713", "1:1f600", "1:1f601", "1:e9"], "characters written as escapes");
finds(String.raw`f("\\u2713")`, [], "an escaped backslash is not an escape");
finds(String.raw`f("\é")`, ["1:e9"], "a needless backslash");
finds('lv.label(p, { text: `${"é"}${[1]}${("è")}` })', ["1:e9!", "1:e8!"], "in substitutions side by side");
finds('lv.label(p, { text: `${a, "é"}` })', ["1:e9!"], "after a comma in one");
finds('[`${h}${("label", { text: "é" })}${console.log}${("è")}`]', ["1:e9", "1:e8"], "which make no call");
finds('f(`×${\n"é"}`)', ["1:d7", "2:e9"], "in line order");
finds('f(`a\n×\n${b}\né`)', ["2:d7", "4:e9"], "on the character's own line in a template");
finds(`f("a\\\né");`, ["2:e9"], "and in a continued string");
eq(chars(`f("é", "é");\nf("é");`), ["1:e9", "2:e9"], "once for each line");

finds(String.raw`f("\u000a×", "\u{2028}×")`, ["1:d7"], "an escape for a line break ends no line");
for (const eol of ["\n", "\r\n", "\r", "\u2028", "\u2029"]) {
  const name = JSON.stringify(eol);
  const lines = (...all) => all.join(eol);
  finds(lines("f(`a", "×", "${b}", "é`, 'c\\", "è')"), ["2:d7", "4:e9", "5:e8"], `on lines that ${name} ends`);
  finds(lines("", 'f("é");  // check-js-api: undrawable character on purpose', 'f("è");'), ["3:e8"], `a marked line that ${name} ends`);
  badKeys(lines("", "lv.label(p, { lead: 1 });  // check-js-api: ignored prop on purpose", "lv.label(p, { wrap: 1 });"), ["wrap"],
          `and one for the props that ${name} ends`);
}

// ---- never

finds(`lv.label(p, { text: "72° • ~ \\uF00C\\n\\t" + lv.symbol.ok })`, [], "what the fonts have");
finds(String.raw`f("\u200b\ufeff")`, [], "a character with no width");
finds(String.raw`f("\x7f\u00a0")`, ["1:7f", "1:a0"], "DEL and a no-break space are boxes");
finds(`console.log("é — " + f("é"), \`é\`); console.error("é");`, [], "what goes to the console");
finds(`my.console.log("é")`, ["1:e9"], "unless it is another console");
finds(`[console, f("é")]; [console.log, ("è")]; console.log`, ["1:e9", "1:e8"], "or the console is not called");
finds(`// é\n/* é */ x = /é/;`, [], "comments and regular expressions");
finds(`f("é");  // check-js-api: undrawable character on purpose\nf("è");`, ["2:e8"], "a marked line, and only that");
finds(`f("é");  /* check-js-api: undrawable character on purpose */`, [], "marked in a block comment");
finds('f(`é\né`);  // check-js-api: undrawable character on purpose', [], "a template marked after its end");
finds('f(`é // check-js-api: undrawable character on purpose\nè`);', ["2:e8"], "or on the line itself");
finds(`f("é");  // check-js-api: ignored prop on purpose`, ["1:e9"], "another check's marker does not cover it");
{
  const written = `<label\n  text="é"  // check-js-api: undrawable character on purpose\n/>`;
  eq(chars(transformJsx(written, "x.jsx"), written), [], "a marked attribute, whose comment the transform drops");
}

eq(describeUndrawable({ code: 0xB7, drawn: true }),
   `"·" (U+00B7) is not in the compiled fonts, so the panel draws a box for it`, "the failure's wording");
ok(/^warning: "✓" \(U\+2713\)/.test(describeUndrawable({ code: 0x2713, drawn: false })), "a warning says so");

// ---------------------------------------------------------------- control characters in a path

const controls = (src, ...rest) => findControlChars(src, ...rest).map(f => f.line + ":" + f.call + ":" + f.code.toString(16));
const controlled = (src, want, what) => eq(controls(src), want, "a path: " + what);

for (const [written, code] of [["\\t", "9"], ["\\n", "a"], ["\\r", "d"], ["\\b", "8"], ["\\v", "b"], ["\\f", "c"], ["\\0", "0"], ["\\x1f", "1f"], ["\\x00", "0"],
                               ["\\u0001", "1"], ["\\u{1f}", "1f"], ["\\u{000a}", "a"], ["\t", "9"], ["\x1f", "1f"]])
  for (const quote of ['"', "'", "`"]) controlled("fs.read(" + quote + "/a" + written + "b" + quote + ")", ["1:fs.read():" + code], JSON.stringify(written) + " in " + quote);
for (const written of ["\\x20", "\\u0020", "\\u{1f600}", "\\x7f", "\\\\t", "\\\\n", "\\e", "\\/", " ", "é", "\\u2028", "\\\n", "\\\r\n", "\\\u2028"])
  controlled('fs.read("/a' + written + 'b")', [], JSON.stringify(written) + " is none");
// A backslash with one to three digits is what JavaScript makes of it. A Function() is sloppy
// code, as an app is, and one that does not parse has no path.
const digits = Array.from({ length: 10 }, (_, d) => String(d)), escaped = digits.flatMap(a => [a, ...digits.flatMap(b => [a + b, ...digits.map(c => a + b + c)])]);
eq(escaped.length, 1110, "a path: as many escapes");
const evaluates = src => { try { return new Function("return " + src)(); } catch { return ""; } };
for (const quote of ['"', "'", "`"]) {
  const wrong = escaped.filter(d => {
    const literal = quote + "/a\\" + d + "x" + quote, control = evaluates(literal).match(/[\0-\x1f]/)?.[0];
    return controls("fs.read(" + literal + ")").join() !== (control === undefined ? "" : "1:fs.read():" + control.charCodeAt(0).toString(16));
  });
  eq(wrong, [], "a path: octal escapes are read as JavaScript reads them, in " + quote);
}
for (const [written, code] of [["/logs\\12.txt", "a"], ["\\1b", "1"], ["\\37", "1f"], ["\\011", "9"], ["\\08", "0"], ["\\0x", "0"], ["\\400", ""], ["\\40", ""], ["\\377", ""], ["\\8", ""], ["\\\\12", ""]])
  controlled('fs.read("' + written + '")', code ? ["1:fs.read():" + code] : [], JSON.stringify(written) + " in a string");
for (const [written, code] of [["\\0", "0"], ["\\0${1}", "0"], ["\\0x", "0"], ["\\12", ""], ["\\01", ""], ["\\08", ""]])
  controlled("fs.read(`" + written + "`)", code ? ["1:fs.read():" + code] : [], JSON.stringify(written) + " in a template");
controlled("fs.rename(`/a\\n${b}\\t`, `${c}\\0`)", ["1:fs.rename():a", "1:fs.rename():0"], "once for each literal");
controlled("fs.read(`${b}/a\n`)", ["2:fs.read():a"], "a line break in a template, which goes by its last line");
const fsCalls = [...readFileSync(join(SRC, "bindings_fs.cpp"), "utf8").matchAll(/JS_SetPropertyStr\(ctx, o, "(\w+)"/g)].map(m => m[1]).filter(name => name !== "available");
ok(fsCalls.length >= 10, "a path: the functions of fs are found");
for (const name of fsCalls) controlled("fs." + name + '("/a\\tb")', ["1:fs." + name + "():9"], "every function of fs, " + name);
controlled('sys.launch("/a\\tb"); sys.pin("/a\\0");', ["1:sys.launch():9", "1:sys.pin():0"], "what starts an app");
controlled('fs.rename("/a\\t", "/b\\n", "\\0")', ["1:fs.rename():9", "1:fs.rename():a"], "both of rename()");
controlled('fs.write("/a", "1\\n"); fs.append(p, "\\t"); sys.timezone("\\t"); lv.label(p, { text: "\\n" }); read("/a\\t"); my.fs.read("/a\\t"); app.launch("/a\\t"); ["fs", "/a\\t"]; fs.read; fs.x.read("/a\\t")', [], "what is no path");
controlled('fs.read(d + "/a\\t"); fs.read(x ? "/a\\n" : "/b"); fs.read(x || ("/c\\0"));', ["1:fs.read():9", "1:fs.read():a", "1:fs.read():0"], "a part of one");
controlled('fs.read("/a\\n".trim()); fs.read(f("\\n")); fs.read(a["\\n"]); fs.read(x === "\\n" ? "/a" : "/b"); fs.read(lines.join("\\n"))', [], "what can come to something else");
controlled("fs.read(String.raw`/a\\nb`); fs.read(tag`\\n`);", [], "a tagged template");
controlled('fs.read("/a\\t"', [], "a call that does not end");
controlled('// fs.read("/a\\t")\nconst s = "fs.read(\'/a\\t\')";', [], "a comment and a string");
controlled('fs.read("/a\\t");  // check-js-api: control character on purpose\nfs.read("/b\\t");', ["2:fs.read():9"], "a marked line, and only that");
controlled('fs.read("/a\\t");  /* check-js-api: control character on purpose */', [], "marked in a block comment");
controlled('fs.read("/a\\t");  // check-js-api: undrawable character on purpose', ["1:fs.read():9"], "another check's marker does not cover it");
eq(controls('fs.read("/a\\t");', 'fs.read("/a\\t");  // check-js-api: control character on purpose'), [], "a path: the mark is looked for in the file as it was written");
eq(describeControlChar({ call: "fs.read()", code: 9 }), "fs.read() is given a path with a control character in it, U+0009, which the board refuses", "a path: the wording");

// ---------------------------------------------------------------- boxes that do nothing, and handlers

const boxes = (src, expected, what) =>
  eq(findBoxProps(src, model).map(p => `${p.line} ${p.form} ${p.key ?? ""}`.trim()), expected, `box: ${what ?? src}`);
const boxesJsx = (src, expected, what) =>
  eq(findJsxBoxProps(src, model, "test.jsx").map(p => `${p.line} ${p.form} ${p.key ?? ""}`.trim()), expected, `box: ${what ?? src}`);

// Whose variables a maker is told of: only those that are certain to hold a widget.
const held = [];
walkWidgetCalls(tokenize(`const a = lv.box(p), x = 1; lv.label(a); lv.label(lv.obj(a)); o.a = lv.obj(p);
  let b = lv.box(p); b = null; lv.label(b); lv.label(q);`).tokens, model.classOfTag, {
  onMaker: (tag, open, parent, { name, within }) => held.push([tag, parent, name, within].join()),
  onMethod() {},
});
eq(held, ["box,,a,", "label,box,,a", "label,obj,,", "obj,box,,a", "obj,,,", "box,,,", "label,,,", "label,,,"], "the variables of a maker and its parent");

// Scrolling without taking touches, in both spellings: the props, and whether it is said.
for (const [props, said] of [
  [{ scroll: "true" }, true], [{ scroll: "true", clickable: "false" }, true], [{ scroll: "true", clickable: "null" }, true],
  [{ scroll: "true", clickable: "undefined" }, true], [{ scroll: "true", w: "w", h: "100" }, true],
  [{ scroll: "true", clickable: "true" }, false], [{ clickable: "true", scroll: "true" }, false],
  [{ scroll: "true", clickable: "editing" }, false], [{ scroll: "true", clickable: "!busy" }, false],
  [{ scroll: "false" }, false], [{ scroll: "more" }, false], [{ scroll: "a && true" }, false], [{ scroll: "true && a" }, false], [{ scroll: '"yes"' }, false], [{ w: "9" }, false],
]) {
  const pairs = Object.entries(props);
  const js = pairs.map(([k, v]) => `${k}: ${v}`).join(", "), attrs = pairs.map(([k, v]) => `${k}={${v}}`).join(" ");
  boxes(`f(lv.box(p, { ${js} }))`, said ? ["1 scroll"] : []);
  boxesJsx(`x = <box ${attrs} />;`, said ? ["1 scroll"] : []);
}
boxesJsx("x = <box scroll />;", ["1 scroll"]);
boxesJsx("x = <box scroll clickable />;", []);
boxesJsx("x = <box\n  w={9}\n  scroll ref={r} onClick={f}>{rows}</box>;", ["3 scroll"], "on the line of the attribute");
boxesJsx("x = <box {...rest} scroll />;", [], "a spread can have clickable in it");
boxesJsx("x = <box scroll {...rest} />;", [], "after it too");
boxesJsx("x = <><obj scroll /><list scroll /><Panel scroll /></>;", [], "scroll on what takes touches, or is a component");
boxes("lv.box(p, {\n  scroll: true });", ["2 scroll"], "on the line of the prop");
boxes('lv.box(p, { "scroll": true });', ["1 scroll"], "a quoted key");
boxes("lv.box(p, { scroll: true, });", ["1 scroll"], "a comma at the end");
boxes('lv.box(p, { scroll: true, "click\\u0061ble": true });', [], "a key written with an escape");
boxes("lv.box(p, { scroll: true, clickable });", [], "a variable called clickable");
boxes("lv.box(p, { scroll: true, get clickable() { return true; } });", [], "a getter");
boxes("lv.box(p, { scroll: true } && props);", [], "a literal that is not all of it");
boxes("lv.box(p, { scroll: true, w: 3 } && props);", [], "a longer one that is not all of it");
boxesJsx("x = <box scroll=<label /> />;", [], "an element for a value");
boxes("lv.box(p, { ...rest, scroll: true }); lv.box(p, { scroll: true, [k]: 1 }); lv.box(...a, { scroll: true });", [], "what could have clickable in it");
boxes("lv.obj(p, { scroll: true }); ui.box(p, { scroll: true }); lv.box(p); lv.box(p, props);", [], "what is no such box");
boxes("lv.box(p, { scroll: true }).set({ clickable: true });", [], "made clickable in a chain");
boxes("lv.box(p, { scroll: true }).on('press', f).set({ clickable: true });", [], "further along it");
boxes("lv.box(p, { scroll: true }).set({ w: 3 }).set().on('press', f);", ["1 scroll", "1 handler press"], "a chain that says nothing of it");
boxes("lv.box(p, { scroll: true }).set(props);", [], "a chain that could");
boxes("const b = lv.box(p, { scroll: true });\nf(() => b.set({ clickable: true }));", [], "made clickable later");
boxes("const b = lv.box(p, { scroll: true });\nb.set({ gap: 1 });", ["1 scroll"], "given something else later");
boxes("const b = lv.box(p, { scroll: true });\nconst c = lv.box(p);\nc.set({ clickable: true });", ["1 scroll"], "another is made clickable");

// Sizes in percent and nothing for them to be a part of.
for (const [key, other] of [["w", "h"], ["h", "w"]]) {
  const box = (parent, ...kids) => [
    `const b = lv.${parent.replace(" ", "(p, { ").replaceAll("=", ": ")}${parent.includes(" ") ? " })" : "(p)"};\n` +
      kids.map(k => `lv.label(b, { ${k.replaceAll("=", ": ")} });`).join("\n"),
    `x = <${parent.replace(/=(\S+)/g, "={$1}")}>\n${kids.map(k => `<label ${k.replace(/=(\S+)/g, "={$1}")} />`).join("\n")}</${parent.split(" ")[0]}>;`,
  ];
  for (const [said, parent, ...kids] of [
    [true, "box", `${key}="50%"`], [true, "box", `${key}="50%"`, `${key}="25%"`], [true, `box ${key}="content"`, `${key}="100%"`],
    [true, `box ${key}=null`, `${key}="100%"`], [true, `box ${other}=90`, `${key}="100%"`], [true, `obj ${key}="content"`, `${key}="50%"`],
    // A size of the parent's own, which an obj has without being told.
    [false, `box ${key}=90`, `${key}="50%"`], [false, `box ${key}="100%"`, `${key}="50%"`], [false, `box ${key}=size`, `${key}="50%"`],
    [false, "obj", `${key}="50%"`], [false, `obj ${key}=null`, `${key}="50%"`], [false, `obj ${other}="content"`, `${key}="50%"`],
    [false, `box ${key}="wide"`, `${key}="50%"`], [false, "button", `${key}="50%"`], [false, `button ${key}="content"`, `${key}="50%"`],
    // Something in it that is not in percent.
    [false, "box", `${key}="100%"`, `${other}=4`], [false, "box", `${key}=40`, `${key}="50%"`], [false, "box", `${key}=size`, `${key}="50%"`],
    [false, "box", `${key}="50%"`, `${key}="content"`], [false, "box", `${other}=4`], [false, "box", `${key}=null`], [false, "box"],
  ]) {
    const [js, jsx] = box(parent, ...kids);
    boxes(js, said ? [`2 size ${key}`] : []);
    boxesJsx(jsx, said ? [`2 size ${key}`] : []);
  }
}
boxesJsx('x = <box><label w="50%" h="50%" /></box>;', ["1 size w", "1 size h"], "both ways at once");
boxesJsx('x = <box><><label w="50%" /></></box>;', ["1 size w"], "through a fragment");
boxesJsx('x = <box>{/* a part */}<label w="50%" /></box>;', ["1 size w"], "beside a comment");
boxesJsx('x = <box><box w="50%" /><box w={9}><label w="50%" /></box></box>;', [], "each box has its own");
boxesJsx('x = <box w={9}><box><label w="50%" /></box></box>;', ["1 size w"], "one box in another");
for (const inside of ["<Row />", "<ui.row />", "{rows}", "{wide && <label w={9} />}", "text", "{\"text\"}"])
  boxesJsx(`x = <box><label w="50%" />${inside}</box>;`, [], `beside ${inside}, which can have a size`);
for (const attr of ["{...rest}", "ref={r}", "children={rows}", "onClick={f}"]) {
  const said = attr.startsWith("on") ? ["1 handler onClick"] : [];
  boxesJsx(`x = <box ${attr}><label w="50%" /></box>;`, said, `in a box with ${attr}`);
  boxesJsx(`x = <box><label w="50%" ${attr} /></box>;`, said, `a child with ${attr}`);
}
for (const [prop, said] of [["oneLine", false], ["oneLine={false}", true], ["oneLine={one}", false], ["visibleRows={3}", false], ["password", true]])
  boxesJsx(`x = <box><textarea h="50%" ${prop} /></box>;`, said ? ["1 size h"] : [], `a height with ${prop}`);
boxesJsx('x = <box><textarea w="50%" oneLine /></box>;', ["1 size w"], "which is no width");

// What else a script does with the two, after `const b = lv.box(p);`.
for (const [then, said, what] of [
  ['lv.label(b, { w: "50%" }); b.bounds(); f(b.bounds().x);', true, "looked at"],
  ['for (const t of all) lv.label(b, { w: "50%", text: t });', true, "in a loop"],
  ['if (c) { lv.label(b, { w: "50%" }); }', true, "in a block"],
  ['const l = lv.label(b, { w: "50%" }); l.set({ text: "x" });', true, "a child with a name"],
  ['lv.label(b).set({ w: "50%" });', true, "a child given its size in a chain"],
  ['const l = lv.label(b); l.set({ w: "50%" });', true, "and later"],
  ['lv.label(b, { w: null }).set({ w: "50%" });', true, "after none"],
  ['if (c) { f(); } lv.label(b, { w: "50%" });', true, "after a block"],
  ['lv.label(b, { w: "50%" }); x.b = 1;', true, "a property of the same name"],
  ['lv.label(b, { w: "50%" }); f({ b });', false, "a box in an object"],
  ['lv.label(b, { w: "50%" }); ui.label(b);', false, "a box given to what is no maker"],
  ['lv.label(b, { w: "50%" }); lv.textWidth(b);', false, "or to another function of lv"],
  ['lv.label(b, { w: "50%" }); lv.label(b || c, { w: 9 });', false, "a parent that may be the box"],
  ['lv.label(b, { w: "50%" }); b.set({ gap: 3 });', true, "a box given something else"],
  ['lv.label(b, { w: "50%" }); b.set({ w: 90 });', false, "a box given its size later"],
  ['lv.label(b, { w: "50%" }); b.set(props);', false, "or what nobody knows"],
  ['lv.label(b, { w: "50%" }); f(b);', false, "a box that is handed on"],
  ['lv.label(b, { w: "50%" }); const c = b.set({ gap: 3 });', false, "or has another name"],
  ['lv.label(b, { w: "50%" }); b.on("click", w => w.set({ w: 90 }));', false, "or a handler"],
  ['lv.label(b, { w: "50%" }); lv.label(f(b));', false, "or is in a call in a maker"],
  ['lv.label(b, { w: "50%" }); lv.label(b);', false, "a child with a size of its own"],
  ['lv.label(b, { w: "50%" }); lv.label(b, props);', false, "a child with props nobody knows"],
  ['lv.label(b, { w: "50%" }).set({ w: 40 });', false, "a child given another size in a chain"],
  ['const l = lv.label(b, { w: "50%" }); l.set({ w: 40 });', false, "and later"],
  ['const l = lv.label(b, { w: "50%" }); f(l);', false, "a child that is handed on"],
  ['kids.push(lv.label(b, { w: "50%" }));', false, "without a name too"],
  ['lv.label(b, { w: "50%" }).on("click", f);', false, "a child with a handler"],
  ['const l = lv.label(b, { w: "50%" }); l.on("click", f);', false, "given later"],
  ['lv.label(c, { w: "50%" });', false, "in another box"],
  ['lv.label(b, { w: "50%" }); b.clean().set({ w: 90 });', false, "a box given its size after a call that is not followed"],
  ['lv.label(b, { w: "50%" }).index(0).set({ w: 40 });', false, "a child given its size after one"],
  ['lv.label(b, { w: "50%" }); b.clean();', true, "such a call and no more"],
  ['lv.label(b, { w: "50%", __proto__: base });', false, "a child whose props have a prototype"],
]) boxes(`const b = lv.box(p); ${then}`, said ? ["1 size w"] : then.includes(".on(") ? ["1 handler click"] : [], `a part: ${what}`);
boxes('function f() { const b = lv.box(p); lv.label(b, { w: "50%" }); }\nfunction g() { const b = lv.box(p, { w: 9 }); lv.label(b, { w: "50%" }); }',
      [], "two boxes of one name");
boxes('let b = lv.box(p); b = lv.box(p, { w: 9 }); lv.label(b, { w: "50%" });', [], "a name that gets another box");
boxes('const b = lv.box(p); function f() { const l = lv.label(b, { w: "50%" }); }\nfunction g() { const l = lv.label(s); l.set({ w: 9 }); }', [], "two children of one name");

boxes('lv.box(p); lv.label(q, { w: "50%" });', [], "a box without a name has nothing that is known to be in it");
boxes('const b = lv.box(p, { w: "50%" });\nlv.box(b);', [], "nor is what has no known parent in one that has");
boxes('const b = lv.box(p);\nlv.box(p, { scroll: true });\nlv.label(b, { w: "50%" });\nlv.box(p, { scroll: true });', ["2 scroll", "3 size w", "4 scroll"], "in the order of the lines");

// A handler that is never called, on every kind and for every event, in both spellings. What
// is raised on a kind once it can be touched is RAISES, and that nothing is before is held by
// a_kind_made_without_clickable_hears_nothing() in test_ownership.cpp.
for (const tag of model.classOfTag.keys()) for (const event in RAISES) {
  const [prop] = uiSource.match(/\bconst EVENTS = \{([\s\S]*?)\};/)[1].match(new RegExp(`on\\w+(?=: "${event}")`));
  const said = ["label", "spinner", "box"].includes(tag) &&
    (["click", "press", "pressing", "longpress", "release"].includes(event) || (tag === "spinner" && event === "change"));
  boxes(`lv.${tag}(p).on("${event}", f);`, said ? [`1 handler ${event}`] : []);
  boxesJsx(`x = <${tag} ${prop}={f} />;`, said ? [`1 handler ${prop}`] : []);
}
for (const [props, said] of [
  [{ text: '"a"' }, true], [{ clickable: "false" }, true],
  [{ clickable: "true" }, false], [{ clickable: "editing" }, false], [{ clickable: "!busy" }, false],
  [{ clickable: "null" }, false], [{ clickable: "undefined" }, false], [{ clickable: '"yes"' }, false],
]) {
  const pairs = Object.entries(props);
  boxes(`lv.label(p, { ${pairs.map(([k, v]) => `${k}: ${v}`).join(", ")} }).on("click", f);`, said ? ["1 handler click"] : []);
  boxesJsx(`x = <label ${pairs.map(([k, v]) => `${k}={${v}}`).join(" ")} onClick={f} />;`, said ? ["1 handler onClick"] : []);
}
for (const [src, expected, what] of [
  ["<label\n  w={9}\n  onClick={() => f()}>text</label>", ["3 handler onClick"], "on the line of the attribute"],
  ["<label onPress={f} onRelease={f} />", ["1 handler onPress", "1 handler onRelease"], "one for each handler"],
  ["<label onClick={busy ? null : f} />", ["1 handler onClick"], "a handler that is not always there"],
  ["<label onClick={f}>{text}</label>", ["1 handler onClick"], "whatever is in it"],
  ["<label clickable onClick={f} />", [], "clickable without a value"],
  ["<label {...rest} onClick={f} />", [], "a spread can have clickable in it"],
  ["<label onClick={f} {...rest} />", [], "after it too"],
  ["<label ref={r} onClick={f} />", [], "a ref can be used to set it"],
  ["<label onClick={null} />", [], "no handler"],
  ["<label onClick={undefined} onPress={false} />", [], "none either"],
  ["<label onTeleport={f} onclick={f} ontoString={f} onToString={f} />", [], "what is no event"],
  ["<Label onClick={f} />", [], "a component"],
  ["<list><row onClick={f} /></list>", [], "a row"],
  ["<tabview><tab name=\"a\" onClick={f} /></tabview>", [], "a page"],
  ["<button onClick={f}><label /></button>", [], "a label in what hears it"],
  ["<button clickable={false} onClick={f} />", [], "a kind that is made clickable"],
]) boxesJsx(`x = ${src};`, expected, `a handler: ${what}`);

// The same in a script, after `const l = lv.label(p);`.
for (const [then, said, what] of [
  ['l.on("click", f);', true, "on a name"],
  ["l.on('click', () => l.bounds().x);", true, "in single quotes"],
  ['if (c) l.on("click", f);', true, "in a branch"],
  ['l.set({ text: "x" }).on("click", f);', true, "further along a chain"],
  ['l.set({ clickable: false }); l.on("click", f);', true, "after it was made certain"],
  ['l.on("click", f); l.clean();', true, "beside another call"],
  ['l.on("click", f); l.clean(); l.index(0);', true, "beside two"],
  ['l.on("click", w => w.set({ clickable: true }));', true, "a handler that would set it, and never runs"],
  ['l.on("click", f); lv.button(l);', true, "on the parent of another"],
  ['l.on("click", f); const m = lv.button(p); m.set({ clickable: true });', true, "another is made clickable"],
  ['l.set({ clickable: true }); l.on("click", f);', false, "made clickable before"],
  ['l.on("click", f).set({ clickable: true });', false, "in the chain"],
  ['l.on("click", f); g(() => { l.set({ clickable: true }); });', false, "made clickable later"],
  ['l.on("click", f); l.set({ clickable: on });', false, "by a variable"],
  ['l.on("click", f); l.set(props);', false, "by props nobody knows"],
  ['l.on("click", f); l.set({ ...rest });', false, "by a spread"],
  ['l.on("click", f); l.set({ __proto__: base });', false, "by a prototype"],
  ['l.on("click", f); l.set({ "__proto__": base });', false, "by a quoted one"],
  ['l.on("click", f); l.clean().set({ clickable: true });', false, "after a call that is not followed"],
  ['l.on("click", f); l.clean().index(0).set({ clickable: true });', false, "after two"],
  ['l.on("click", f).set.call(other, props);', false, "a method that is taken off it"],
  ['l.on("click", f)["set"](props);', false, "by an index in the chain"],
  ['l.set()?.on("click", f);', true, "through ?."],
  ['l.on("click", f); g(l);', false, "handed on"],
  ['l.on("click", f); all = [l];', false, "in an array"],
  ['l.on("click", f); all = { l };', false, "in an object"],
  ['const m = l.on("click", f);', false, "with another name"],
  ['g(l.on("click", f));', false, "handed on with the handler"],
  ['l.on("click", f); l["set"](props);', false, "by an index"],
  ['l.on(event, f);', false, "an event in a variable"],
  ['l.on("cli" + "ck", f);', false, "or put together"],
  ['l.on("toString", f);', false, "a name that is no event"],
  ['l.on();', false, "no name at all"],
  ['l.on("change", f);', false, "an event that a label never raises"],
  ['{ const l = lv.label(p); l.on("click", f); }', false, "two of one name"],
  ['{ const l = lv.button(p); l.on("click", f); }', false, "two kinds of one name"],
  ['l.on("click", f); l = other;', false, "a name that gets another widget"],
  ['(l => l.on("click", f))(other);', false, "a parameter"],
  ['x.l.on("click", f);', false, "a property of the same name"],
]) boxes(`const l = lv.label(p);\n${then}`, said ? ["2 handler click"] : [], `a handler: ${what}`);
for (const [src, said, what] of [
  ['lv.label(p, { text: "x" }).on("click", f);', true, "on a maker that starts the file"],
  ['g();\nlv.label(p)\n  .on("click", f);', true, "on the line of the call"],
  ['const l = lv.label(p).on("click", f);', true, "before it has a name"],
  ['const l = lv.label(p).on("click", f); l.set({ clickable: true });', false, "made clickable by that name"],
  ['lv.label(p).on("click", f).index(0).set({ clickable: true });', false, "after a call that is not followed"],
  ['g(lv.label(p).on("click", f));', false, "handed on"],
  ['o.l = lv.label(p).on("click", f);', false, "kept in a property"],
  ['const make = () => lv.label(p).on("click", f);', false, "returned"],
  ['lv.label(p, props).on("click", f);', false, "props in a variable"],
  ['lv.label(...args).on("click", f);', false, "arguments in one"],
  ['lv.list(p).add("x").on("click", f);', false, "a row"],
  ['ui.label(p).on("click", f);', false, "what is no maker"],
]) boxes(src, said ? [`${src.split("\n").length} handler click`] : [], `a handler: ${what}`);

// The three comments, each on the line that is reported and for its own form only.
const FORMS = { scroll: "scroll without clickable on purpose", size: "percentage of nothing on purpose",
                handler: "handler without clickable on purpose" };
const SAID = {
  scroll: ["1 scroll", "1 scroll", "lv.box(p, { scroll: true });", "x = <box scroll />;"],
  size: ["1 size w", "1 size w", 'const b = lv.box(p); lv.label(b, { w: "50%" });', 'x = <box><label w="50%" /></box>;'],
  handler: ["1 handler click", "1 handler onClick", 'lv.label(p).on("click", f);', "x = <label onClick={f} />;"],
};
for (const form in FORMS) for (const marker in FORMS) {
  const [line, jsxLine, js, jsx] = SAID[form];
  for (const comment of [`// check-js-api: ${FORMS[marker]}`, `/* check-js-api: ${FORMS[marker]} */`]) {
    boxes(`${js}  ${comment}`, form === marker ? [] : [line]);
    boxesJsx(`${jsx}  ${comment}`, form === marker ? [] : [jsxLine]);
  }
  boxes(`${js}\n// check-js-api: ${FORMS[marker]}`, [line], "a comment on another line");
}
eq(findBoxProps('const b = lv.box(p, { scroll: true }); lv.label(b, { w: "50%" });', model).map(describeBoxProp), [
  'warning: lv.box() has "scroll" without "clickable", so a drag on a label in it or on itself goes to what is behind it',
  'warning: "w" in percent on lv.label() comes to nothing: the lv.box() it is in is as wide as what is in it, which is all in percent',
], "what is said of an lv call");
eq(findJsxBoxProps('x = <obj h="content"><label h="50%" /></obj>;', model, "test.jsx").map(describeBoxProp), [
  'warning: "h" in percent on <label> comes to nothing: the <obj> it is in is as high as what is in it, which is all in percent',
], "and of an element");
eq([...findBoxProps('lv.label(p).on("press", f);', model), ...findJsxBoxProps("x = <box onLongPress={f} />;", model, "test.jsx")].map(describeBoxProp), [
  'warning: .on("press") on lv.label() without "clickable" is never called, because no finger reaches the widget',
  'warning: onLongPress on <box> without "clickable" is never called, because no finger reaches the widget',
], "and of a handler");

// The examples in the docs are right, so nothing is said of them.
for (const file of ["docs/binding-api.md", "docs/ui-runtime.md"])
  for (const [, lang, code] of readFileSync(file, "utf8").matchAll(/```(jsx?)\n([\s\S]*?)\n```/g))
    (lang === "js" ? boxes : boxesJsx)(code, [], `an example in ${file}: ${code.slice(0, 40)}`);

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
    ["bad.js", `const l = lv.label(lv.screen(), {});\nl.set({ lead: 1 });\n`, /bad\.js:2  "lead" on l /],
    ["bad.jsx", `const a = 1;\nrender(<label lead={1} />);\n`, /bad\.jsx:2  "lead" on <label>/],
    ["bad.js", `const r = lv.roller(lv.screen());\nlv.label(r);\n`, /bad\.js:2  lv\.label\(\) is given an lv\.roller/],
    ["bad.jsx", `const a = 1;\nrender(<roller><label /></roller>);\n`, /bad\.jsx:2  <label> cannot go inside <roller>/],
    ["bad.js", `const s = 1;\nlv.symbol.tick;\n`, /bad\.js:2  lv\.symbol\.tick is not a symbol/],
    ["bad.js", `lv.label(lv.screen(), {\n  text: "é" });\n`, /bad\.js:2  "é" \(U\+00E9\) is not/],
    ["bad.jsx", `const a = 1;\nrender(<label>é</label>);\n`, /bad\.jsx:2  "é" \(U\+00E9\) is not/],
    ["bad.js", 'let a;\nfs.read("/a\\tb");\n', /bad\.js:2  fs\.read\(\) is given a path with a control character in it, U\+0009/],
    ["bad.jsx", 'render(<label text={\n  fs.read("/a\\tb")} />);\n', /bad\.jsx:2  fs\.read\(\) is given a path/],
    ["bad.js", "lv.obj(lv.screen()); // a\rlv.nothing();\n", /bad\.js:2  lv\.nothing\(\) is not a binding/],
    // The line breaks that the board reads another way, in either kind of file.
    ...["bad.js", "bad.jsx"].flatMap(name => [["\r", "000D"], ["\u2028", "2028"], ["\u2029", "2029"]].flatMap(([eol, code]) => [
      [name, `let a;\r\nlet b;\na = 1; // x${eol}b = 2;\n`, new RegExp(`${name.replace(".", "\\.")}:3:12  line break U\\+${code} in the source`)],
      [name, `let a = \`${eol}\`;\n`, new RegExp(`:1:10  line break U\\+${code} in the source`)],
    ])),
    ["broken.jsx", `render(<label>);\n`, /broken\.jsx:\d+: unterminated/],
  ]) {
    const only = mkdtempSync(join(dir, "props-"));
    writeFileSync(join(only, name), text);
    const r = spawnSync(process.execPath, ["tools/check-js-api.mjs", only], { encoding: "utf8" });
    eq(r.status, 1, `the tool exits 1 on ${name}`);
    ok(expected.test(r.stderr), `and says where in ${name}`);
  }

  // A warning is said and counted, and does not fail.
  const runOn = (name, text) => {
    const only = mkdtempSync(join(dir, "chars-"));
    writeFileSync(join(only, name), text);
    return spawnSync(process.execPath, ["tools/check-js-api.mjs", only], { encoding: "utf8" });
  };
  const warned = runOn("warn.js", `const s = "é";\n`);
  eq(warned.status, 0, "a string that may never be drawn does not fail");
  ok(/warn\.js:1  warning: "é"/.test(warned.stderr) && /with 1 warning/.test(warned.stdout), "but is reported");

  for (const [name, text, where] of [
    ["box.js", "let a;\nlv.box(lv.screen(), { scroll: true });\n", /box\.js:2  warning: lv\.box\(\) has "scroll"/],
    ["box.jsx", "let a;\nrender(<box scroll />);\n", /box\.jsx:2  warning: <box> has "scroll"/],
    ["call.jsx", "render(<label />);\nlv.box(lv.screen(), { scroll: true });\n", /call\.jsx:2  warning: lv\.box\(\) has "scroll"/],
    ["tap.js", 'let a;\nlv.label(lv.screen()).on("click", a);\n', /tap\.js:2  warning: \.on\("click"\) on lv\.label\(\)/],
    ["tap.jsx", "let a;\nrender(<label onClick={a} />);\n", /tap\.jsx:2  warning: onClick on <label>/],
  ]) {
    const r = runOn(name, text);
    eq(r.status, 0, `a box in ${name} does not fail`);
    ok(where.test(r.stderr) && /with 1 warning/.test(r.stdout), `but is reported in ${name}`);
  }
  eq(runOn("marked.jsx", "const f = () => lv.box(\n  lv.screen(), { scroll: true });  // check-js-api: scroll without clickable on purpose\n").stderr,
     "", "a marked call in a .jsx is not");
  eq(runOn("marked.jsx", "render(<label\n  text={f(lv.box(p, { scroll: true }))}  // check-js-api: scroll without clickable on purpose\n/>);\n").stderr,
     "", "nor one among the attributes, where the built file has no comment");

  eq(runOn("marked.jsx", `render(<label\n  text="é"  // check-js-api: undrawable character on purpose\n/>);\n`).status,
     0, "a marked attribute passes");

  eq(runOn("marked.jsx", 'render(<label\n  text={fs.read("/a\\tb")}  // check-js-api: control character on purpose\n/>);\n').status, 0, "a marked path passes");

  eq(["crlf.js", "crlf.jsx"].map(name => runOn(name, "let a = 1; // x\r\na = '\\u2028\\r';\r\n").status), [0, 0], "a CRLF is a line break like any other");

  // A built file is left to its source, if that is there to be read.
  const built = from => `// GENERATED by tools/build-app.mjs from ${from} — do not edit.\nlv.label(p, { text: "é" });\n`;
  eq(runOn("built.js", built("app/src/tasks.jsx")).status, 0, "a built file whose source is checked");
  eq(runOn("built.js", built("app/src/gone.jsx")).status, 1, "a built file on its own");
  const builtBox = from => `// GENERATED by tools/build-app.mjs from ${from} — do not edit.\nlv.box(p, { scroll: true });\n`;
  eq(["tasks", "gone"].map(name => /with 1 warning/.test(runOn("built.js", builtBox(`app/src/${name}.jsx`)).stdout)), [false, true],
     "a box in a built file is left to its source as well");
} finally {
  rmSync(dir, { recursive: true, force: true });
}

// ---------------------------------------------------------------- the line counts in the docs

// As `wc -l` counts, over what git would see: flash.ps1 writes build_stamp.h for as long as
// it compiles.
const linesIn = path => readFileSync(path, "utf8").split("\n").length - 1;
const PORTABILITY = readFileSync("docs/portability.md", "utf8");
const BOARD = "firmware/boards/waveshare-s3-touch-147";
const SKETCH = linesIn(join(BOARD, "waveshare-s3-touch-147.ino"));
const LIBRARY = readdirSync(SRC).filter(f => f !== "build_stamp.h").reduce((n, f) => n + linesIn(join(SRC, f)), 0);
// What the second column of a row says, whichever table it is in.
const rowSays = first => PORTABILITY.split("\n").filter(l => l.startsWith(`| ${first} | `)).map(l => l.split(" | ")[1]).join();
for (const [first, n] of [
  ["`lvgl-js-bindings/src/`", LIBRARY],
  ["`boards/<name>/<name>.ino`", SKETCH],
  ["`board_pins.h`", linesIn(join(BOARD, "board_pins.h"))],
  ["`jd9853_panel.h`", linesIn(join(BOARD, "jd9853_panel.h"))],
  ["`axs5106l_touch.{h,cpp}`", linesIn(join(BOARD, "axs5106l_touch.h")) + linesIn(join(BOARD, "axs5106l_touch.cpp"))],
  ["`lv_conf.h`", linesIn(join(BOARD, "lv_conf.h"))],
]) eq(rowSays(first), String(n), `docs/portability.md has the lines of ${first}`);

// The same numbers in a sentence, each where it stands.
const linesSaid = (file, pattern) => [...readFileSync(file, "utf8").matchAll(pattern)].map(m => Number(m[1]));
eq(linesSaid("docs/portability.md", /`jsvm_app\.cpp`, (\d+) lines/g), [linesIn(join(SRC, "jsvm_app.cpp"))], "docs/portability.md has the lines of the supervisor");
for (const [file, pattern] of [
  ["docs/portability.md", /This board's is (\d+) lines/g],
  ["docs/runtime-architecture.md", /That is (\d+) lines/g],
  [`${BOARD}/README.md`, /this sketch is (\d+) lines/g],
]) eq(linesSaid(file, pattern), [SKETCH], `${file} has the lines of the sketch`);

// And the one list of files that a port has to touch.
const inPsram = readdirSync(SRC).filter(f => readFileSync(join(SRC, f), "utf8").includes("MALLOC_CAP_SPIRAM")).sort();
const listed = /`MALLOC_CAP_SPIRAM` is hardcoded in (\d+) files \(([^)]*)\)/.exec(PORTABILITY);
eq([listed?.[1], [...(listed?.[2] ?? "").matchAll(/\w+\.\w+/g)].map(m => m[0]).sort()], [String(inPsram.length), inPsram], "docs/portability.md names the files with MALLOC_CAP_SPIRAM");

// ---------------------------------------------------------------- report

if (failures.length) {
  for (const [what, expected, actual] of failures) {
    console.log(`FAIL ${what}\n  expected: ${expected}\n  actual:   ${actual}`);
  }
  console.log(`\n${passed} passed, ${failures.length} failed`);
  process.exit(1);
}
console.log(`ok — ${passed} checks passed`);
