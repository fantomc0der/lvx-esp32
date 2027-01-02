// widget-methods.mjs — which widget methods a script may call on which widget.
//
// All the widget methods sit on one shared prototype, so `.push()` exists on
// every handle and only refuses at runtime: `lv.label(p, {}).push(3)` parses,
// pushes, and then throws on the panel. The pairing that would have caught it
// is already written down in C, twice over, so it is derived here rather than
// restated:
//
//   kMakers[] + js_lv_make's switch   tag -> the LVGL class the maker builds
//   a throwing lv_obj_check_type      method -> the classes it accepts
//   kMadeOfParts[]                    the classes no widget can be made inside
//
// The JS side is deliberately shallow. A bare identifier is followed only when
// the file leaves no doubt about it: every declaration of that name is a direct
// `lv.<tag>(...)` call, they all agree on the tag, and nothing that this scan can
// see rebinds it (shadowedNames() says what it cannot). A widget from `.add()`, a function parameter, a property, a
// reassigned variable — all stay unchecked. The value of this check is that a
// red result always means something, and a guess would cost exactly that.

import { scanJs, splitLines } from "./jsx.mjs";

// ---------------------------------------------------------------- tokenizer

// Tells code from the things that merely look like it. A regex holding a
// `.push(`, a `//` line about `.addTab()`, a template literal — a plain regex
// pass reports all three, and a report that has to be double-checked by hand is
// not worth having. What is a regex and what is a division is decided in
// tools/jsx.mjs, and the C sources are read with the same rules.

// A line marked this way is skipped. app/selftest.js is the reason it exists:
// its whole point in places is to call a method on a widget that does not have
// it and prove the C guard throws.
const SKIP = /\/\/.*\bcheck-js-api:\s*wrong kind on purpose\b/;

// Returns { tokens, skipLines }. A token is { v, kind, line, dotted, sub }, where
// `kind` is "name", "punc", "edge" or "value" (a string, number, template or regex —
// anything that ends an expression), `dotted` marks an identifier reached
// through `.`, `?.` or `#`, i.e. a property rather than a variable, and `sub` counts
// the template substitutions the token is inside. The two ends of a substitution are
// tokens of the kind "edge", inside it themselves, so that no token is next to one that
// it does not follow in the source. A string token also has `str`,
// what is between its quotes, escapes left as written. A string or a template has
// `pieces`, its own text without the substitutions, each { text, line }.
// With `firstGroup`, stops once the first bracket opened is closed.
export function tokenize(src, firstGroup = false) {
  const tokens = [];
  const skipLines = new Set();

  // The line that offset `to` is on, counted from the offset asked about before it.
  let at = 0;
  let line = 1;
  const lineAt = to => {
    const between = splitLines(src.slice(Math.min(at, to), Math.max(at, to))).length - 1;
    line += to < at ? -between : between;
    at = to;
    return line;
  };
  const piece = ([from, to]) => ({ text: src.slice(from, to), line: lineAt(from) });

  scanJs(src, ({ kind, from, to, sub, pieces, property }) => {
    const text = src.slice(from, to);
    if (kind === "comment") {
      if (text.startsWith("//") && SKIP.test(text)) skipLines.add(lineAt(from));
      return;
    }
    const t = { v: "", kind: "value", line: 0, dotted: false, sub };
    if (kind === "word") Object.assign(t, { v: text, kind: "name", dotted: property });
    else if (kind === "substitution") t.kind = "edge";
    else if (kind === "operator") Object.assign(t, { v: text, kind: "punc" });
    else if (kind === "number") t.v = text;
    else if (kind === "string") { t.pieces = [piece([from + 1, to - 1])]; t.str = t.pieces[0].text; }
    else if (kind === "template") t.pieces = pieces.map(piece);
    t.line = lineAt(to);
    tokens.push(t);
  }, firstGroup);
  return { tokens, skipLines };
}

// ---------------------------------------------------------------- from the C

// The makers whose class LVGL derives from another maker's. lv_obj_has_class()
// holds for these too where lv_obj_check_type() does not, and our C never says
// so. test_props.cpp in the host build checks this list against LVGL.
export const DERIVED = { bar: ["slider"], arc: ["spinner"] };

// The condition of every C `if (...) return JS_Throw...`, braced or not.
function* throwingConditions(cSource) {
  for (const m of cSource.matchAll(/\bif\s*\(/g)) {
    const from = m.index + m[0].length;
    let to = from;
    for (let depth = 1; to < cSource.length; to++) {
      if (cSource[to] === "(") depth++;
      else if (cSource[to] === ")" && --depth === 0) break;
    }
    if (/^\)\s*\{?\s*return\s+JS_Throw/.test(cSource.slice(to, to + 200)))
      yield { at: m.index, cond: cSource.slice(from, to).trim() };
  }
}

// Reads the two tables out of bindings_lv.cpp. Throws rather than returning an
// empty model: an empty one would let every script pass, which is the one
// failure mode a check like this must not have.
export function deriveModel(cSource) {
  // {"list", W_LIST} -> tag to enumerator, then
  // case W_LIST: create = lv_list_create; cls = &lv_list_class; -> enumerator to
  // LVGL class. A row whose two halves name different classes gives neither.
  const kindOfTag = new Map();
  const makersBlock = cSource.match(/kMakers\[\]\s*=\s*\{([\s\S]*?)\};/);
  if (makersBlock) {
    for (const m of makersBlock[1].matchAll(/\{\s*"(\w+)"\s*,\s*(\w+)\s*\}/g)) {
      kindOfTag.set(m[1], m[2]);
    }
  }
  const classOfKind = new Map();
  for (const m of cSource.matchAll(/case\s+(\w+):\s*create\s*=\s*lv_(\w+)_create;\s*cls\s*=\s*&lv_\2_class;/g)) {
    classOfKind.set(m[1], m[2]);
  }

  const classOfTag = new Map();
  for (const [tag, kind] of kindOfTag) {
    const cls = classOfKind.get(kind);
    if (!cls) throw new Error(`cannot see which class lv.${tag}() makes — js_lv_make moved`);
    classOfTag.set(tag, cls);
  }

  // {&lv_roller_class, "roller"}, the classes made_of_parts() holds for. The name is
  // what a script is told, so it has to be the maker's.
  const madeOfParts = [];
  const partsBlock = cSource.match(/kMadeOfParts\[\]\s*=\s*\{([\s\S]*?)\n\};/);
  for (const m of partsBlock?.[1].matchAll(/\{\s*&lv_(\w+)_class\s*,\s*"(\w+)"\s*\}/g) ?? []) {
    if (classOfTag.get(m[2]) !== m[1]) throw new Error(`kMadeOfParts[] calls lv_${m[1]}_class "${m[2]}"`);
    madeOfParts.push(m[1]);
  }

  // The prototype's method names, and the C function behind each one.
  const fnOfMethod = new Map();
  const re = /JS_SetPropertyStr\(\s*ctx,\s*wproto,\s*"(\w+)",\s*JS_NewCFunction\(\s*ctx,\s*(\w+)/g;
  for (const m of cSource.matchAll(re)) fnOfMethod.set(m[1], m[2]);

  // Each restriction is one early return, in one of two shapes. A guard naming the
  // class a method takes is `if (!lv_obj_check_type(obj, &lv_<class>_class)) return
  // JS_ThrowTypeError(...)`, and one naming the classes it refuses is the same
  // without the `!`, joined by `||` when there are several, or else is
  // `if (made_of_parts(obj))`, which may keep the name it returns. A throwing guard that
  // checks a class in any other shape stops the tool, since skipping it would let
  // the calls it refuses pass. The class checks that pick a behaviour rather than
  // refuse one do not throw, so they are not guards. Attributing a guard to the
  // nearest function header above it avoids having to match C braces. A guard on a
  // widget that came in as an argument (`ta = jsvm_arg_widget(ctx, argv[0])`) says
  // nothing about which widgets have the method. In js_lv_make that argument is the
  // parent, so what a guard refuses there is what no widget can be made inside.
  const starts = [];
  for (const m of cSource.matchAll(/JSValue\s+(\w+)\s*\(\s*JSContext/g)) {
    starts.push([m.index, m[1]]);
  }
  const methodFns = new Set(fnOfMethod.values());
  const classesOfFn = new Map();
  const refusedByFn = new Map();
  const refusedParents = new Set();
  const check = String.raw`lv_obj_check_type\(\s*(\w+)\s*,\s*&lv_(\w+)_class\s*\)`;
  const takes = new RegExp(`^!\\s*${check}$`);
  const refuses = new RegExp(`^${check}$`);
  for (const { at, cond } of throwingConditions(cSource)) {
    if (!/\b(lv_obj_check_type|lv_obj_has_class|made_of_parts)\b/.test(cond)) continue;
    const [from, owner] = starts.findLast(([start]) => start < at) ?? [0, null];
    const body = cSource.slice(from, at);
    const onArgument = name => new RegExp(`\\b${name}\\s*=\\s*jsvm_arg_widget\\(ctx,\\s*argv\\b`).test(body);

    const take = cond.match(takes);
    const listed = cond.match(/^(?:const char \*\w+ = )?made_of_parts\((\w+)\)$/);
    const parts = take ? [take]
      : listed ? madeOfParts.map(cls => [cond, listed[1], cls])
      : cond.split("||").map(part => part.trim().match(refuses));
    if (!parts.length || parts.includes(null) || new Set(parts.map(p => p[1])).size > 1)
      throw new Error(`unrecognised class guard in ${owner}: if (${cond.replace(/\s+/g, " ")})`);
    if (onArgument(parts[0][1])) {
      if (owner !== "js_lv_make") continue;
      if (take) throw new Error(`js_lv_make names the parents it takes, not the ones it refuses: ${cond}`);
      for (const [, , cls] of parts) refusedParents.add(cls);
      continue;
    }
    if (!methodFns.has(owner))
      throw new Error(`class guard in ${owner}, which is not a widget method`);

    const byFn = take ? classesOfFn : refusedByFn;
    if (!byFn.has(owner)) byFn.set(owner, new Set());
    for (const [, , cls] of parts) byFn.get(owner).add(cls);
  }

  const classesOfMethod = new Map();
  const refusedByMethod = new Map();
  for (const [method, fn] of fnOfMethod) {
    const classes = classesOfFn.get(fn);
    if (classes) classesOfMethod.set(method, classes);
    const refused = refusedByFn.get(fn);
    if (refused) refusedByMethod.set(method, refused);
  }

  if (classOfTag.size === 0)
    throw new Error("no widget makers found — kMakers[] or js_lv_make moved");
  if (fnOfMethod.size === 0)
    throw new Error("no widget methods found — the wproto prototype moved");
  if (classesOfMethod.size === 0)
    throw new Error("no per-kind method guards found — lv_obj_check_type moved");
  if (refusedByMethod.size === 0)
    throw new Error("no method refuses a kind — the guard in js_widget_clean moved");
  if (refusedParents.size === 0)
    throw new Error("no kind is refused as a parent — the guard in js_lv_make moved");

  // Reporting reads better in the vocabulary a script is written in, so a
  // guard's LVGL class is named back as the maker that builds it.
  const tagOfClass = new Map();
  // The first of two makers of one class, as lv.obj() and lv.box() are.
  for (const [tag, cls] of classOfTag) if (!tagOfClass.has(cls)) tagOfClass.set(cls, tag);

  return { classOfTag, classOfKind, classesOfMethod, refusedByMethod, refusedParents, tagOfClass };
}

// ---------------------------------------------------------------- the scripts

// Methods that hand back the same widget, so a chain can be followed through
// them. Everything else ends the chain: `.add()` and `.addTab()` return a
// different widget, `.bounds()` a plain object, `.value()` either the widget or
// its value depending on the arguments.
export const CHAINS = new Set(["set", "on"]);

const CONTROL = new Set(["if", "while", "for", "switch"]);

export const isPunc = (t, v) => !!t && t.kind === "punc" && t.v === v;
export const isName = t => !!t && t.kind === "name";
export const isAccess = t => isPunc(t, ".") || isPunc(t, "?.");

// Index of the token closing the group that opens at `open`.
export function matchGroup(tokens, open) {
  const pairs = { "(": ")", "[": "]", "{": "}" };
  const close = pairs[tokens[open].v];
  let depth = 0;
  for (let k = open; k < tokens.length; k++) {
    const t = tokens[k];
    if (t.kind !== "punc") continue;
    if (pairs[t.v]) depth++;
    else if (t.v === ")" || t.v === "]" || t.v === "}") {
      depth--;
      if (depth === 0) return t.v === close ? k : -1;
    }
  }
  return -1;
}

// Splits tokens[from, to), which starts after a bracket, on an operator at nesting
// depth zero and in no substitution.
export function splitOn(tokens, from, to, op) {
  const parts = [];
  let start = from;
  for (let k = from; k < to; k++) {
    if (isPunc(tokens[k], "(") || isPunc(tokens[k], "[") || isPunc(tokens[k], "{")) {
      const close = matchGroup(tokens, k);
      if (close === -1) break;
      k = close;
    } else if (isPunc(tokens[k], op) && tokens[k].sub === tokens[from - 1].sub) {
      parts.push([start, k]);
      start = k + 1;
    }
  }
  parts.push([start, to]);
  return parts;
}

// `lv.<tag>(` at `k`, on the real `lv` global rather than some object's
// property. Returns the tag, or null.
function makerAt(tokens, k, classOfTag) {
  const t = tokens[k];
  if (!isName(t) || t.v !== "lv" || t.dotted) return null;
  if (!isPunc(tokens[k + 1], ".")) return null;
  const tag = tokens[k + 2];
  if (!isName(tag) || !classOfTag.has(tag.v)) return null;
  if (!isPunc(tokens[k + 3], "(")) return null;
  return tag.v;
}

// The index after a maker call at `k` and the links chained to it that hand the
// same widget back, or 0 if a bracket never closes.
function afterWidget(tokens, k) {
  let at = matchGroup(tokens, k + 3) + 1;
  while (isAccess(tokens[at]) && CHAINS.has(tokens[at + 1]?.v) && isPunc(tokens[at + 2], "("))
    at = matchGroup(tokens, at + 2) + 1;
  return at;
}

const opens = t => t?.kind === "punc" && /^[([{]$/.test(t.v);
const closes = t => t?.kind === "punc" && /^[)\]}]$/.test(t.v);

// The indexes of the `{`s that can open an object literal or the body of a class,
// where a `) {` always ends the parameters of a method, whatever its name: `if(x) {`
// too. Without a parser this goes by the tokens before the `{`, and one after anything
// that opensBlock() does not list is among them: a block after a label or after a line
// with no semicolon too, which costs coverage and no false report. The test generates
// the positions that this is checked in.
function memberBraces(tokens) {
  const out = new Set();
  // The body of a class can come after what a block could come after as well: a call,
  // or the body of a class or function that it extends.
  tokens.forEach((t, k) => {
    if (!isName(t) || t.dotted || t.v !== "class") return;
    const extended = tokens[k + 1]?.v === "extends" || tokens[k + 2]?.v === "extends";
    for (let at = k + 1; tokens[at] && !closes(tokens[at]); at++) {
      if (!opens(tokens[at])) continue;
      const close = matchGroup(tokens, at);
      if (close === -1) return;
      if (isPunc(tokens[at], "{")) {
        out.add(at);
        // What it extends can have braces itself, and go on after them: extends {}.f(x) {
        const next = tokens[close + 1];
        if (!extended || !(opens(next) || isAccess(next) || next?.kind === "edge" || next?.pieces)) return;
      }
      at = close;
    }
  });

  const around = [];   // the brackets the token is in, outermost first
  const opensBlock = k => {
    const before = tokens[k - 1];
    if (!before) return true;
    if (isName(before)) return /^(else|do|try|finally|catch|static)$/.test(before.v);
    // In the head of a for, a `;` ends no statement.
    if (before.v === ";") return !isPunc(tokens[around.at(-1)], "(");
    if (/^([){}]|=>)$/.test(before.v)) return true;
    if (before.v !== ":") return false;
    // After a label of a switch. A property, a conditional and other labels end in the
    // same way, and are told apart no further.
    const last = tokens[k - 2];
    if (isName(last) && !last.dotted && last.v === "default") return !out.has(around.at(-1));
    let at = k - 3;
    while (tokens[at] && (tokens[at].kind !== "punc" || tokens[at].v === ".") && tokens[at].v !== "case") at--;
    return isName(tokens[at]) && !tokens[at].dotted;
  };
  tokens.forEach((t, k) => {
    if (isPunc(t, "{") && !opensBlock(k)) out.add(k);
    if (opens(t)) around.push(k);
    else if (closes(t)) around.pop();
  });
  return out;
}

// The words that a pattern can follow on the same line. After any other, and after a
// value, a `[` there starts an index.
const BEFORE_PATTERN = new Set(["return", "throw", "case", "default", "in", "of", "do", "else", "yield"]);

// Whether `t` gives what is before it another value: =, +=, ??= and the like, ++ and --.
const assigns = t => t?.kind === "punc" &&
  (t.v === "++" || t.v === "--" || (t.v.endsWith("=") && !/^([=!]==?|[<>]=)$/.test(t.v)));

// The bare identifiers the file rebinds in a way this scan cannot follow. Being
// generous here only costs coverage; missing one would cost a false report, which is
// the more expensive mistake, so a name in doubt is among them. It is no parser, and
// what it is known to see are the forms and positions in tools/test-check-js-api.mjs.
// Known to be missed: a name written with a unicode escape, one that a `with`, an
// eval() or globalThis changes, and what tools/jsx.mjs says its scanner can misread. A
// line that is reported for one of those can opt out with SKIP.
function shadowedNames(tokens) {
  const out = new Set();
  const members = memberBraces(tokens);
  const around = [];   // the brackets the token is in, outermost first
  const claim = t => { if (isName(t) && !t.dotted) out.add(t.v); };
  const claimGroup = open => {
    const close = matchGroup(tokens, open);
    for (let k = open + 1; k < close; k++) claim(tokens[k]);
  };

  // Whether the `{` or `[` at `k` can start a pattern.
  const patternAt = k => {
    const before = tokens[k - 1];
    if (!before || before.kind === "edge" || before.line < tokens[k].line) return true;
    if (isName(before)) return !before.dotted && BEFORE_PATTERN.has(before.v);
    return before.kind === "punc" && before.v !== "]";
  };

  // The names after a comma in the declaration at `k`: let a = 1, b. Without a semicolon
  // to end it, the statements after it are searched too.
  const claimLaterNames = k => {
    for (let at = k + 1; tokens[at] && !closes(tokens[at]) && !isPunc(tokens[at], ";"); at++) {
      if (isPunc(tokens[at], ",")) claim(tokens[at + 1]);
      if (opens(tokens[at])) at = matchGroup(tokens, at);
      if (at === -1) return;
    }
  };

  // What the head of a for loop gives each value to: for (x of y), for ([x] in y).
  const claimLoop = (from, to) => {
    for (let at = from; at < to; at++) {
      const end = opens(tokens[at]) ? matchGroup(tokens, at) : at;
      if (end === -1) return;
      const after = tokens[end + 1];
      if (isName(after) && /^(of|in)$/.test(after.v)) {
        if (end === at) claim(tokens[at]);
        else if (patternAt(at)) claimGroup(at);
      }
      at = end;
    }
  };

  for (let k = 0; k < tokens.length; k++) {
    const t = tokens[k];

    if (isName(t) && !t.dotted) {
      const next = tokens[k + 1];
      // function f(...) / function* f(...) / class C all introduce a name.
      if (t.v === "function" || t.v === "class") claim(isPunc(next, "*") ? tokens[k + 2] : next);
      // import a, {b as c} from "...", up to the name of the module.
      if (t.v === "import" && (isName(next) || isPunc(next, "{") || isPunc(next, "*"))) {
        for (let at = k + 1; tokens[at] && tokens[at].kind !== "value"; at++) claim(tokens[at]);
      }
      // x => ...
      if (isPunc(next, "=>")) out.add(t.v);
      // x = ..., x += ..., x++ — anything that can replace what x holds.
      const word = tokens[k - 1];
      const declared = isName(word) && !word.dotted && /^(const|let|var)$/.test(word.v);
      if (!declared && assigns(next)) out.add(t.v);
      // const {a, b} = ... / const [a] = ... — a binding this scan cannot read.
      if (/^(const|let|var)$/.test(t.v)) {
        if (isPunc(next, "{") || isPunc(next, "[")) claimGroup(k + 1);
        claimLaterNames(k);
      }
    }

    // ++x, --(x), and not ++x.y or the x.y on the line after a y++.
    if (isPunc(t, "++") || isPunc(t, "--")) {
      let at = k + 1;
      while (isPunc(tokens[at], "(")) at++;
      let end = at + 1;
      while (end - at < at - k && isPunc(tokens[end], ")")) end++;
      if (!isAccess(tokens[end]) && !isPunc(tokens[end], "[")) claim(tokens[at]);
    }

    if (closes(t)) around.pop();
    if (!opens(t)) continue;
    const inside = around.at(-1);
    around.push(k);
    const close = matchGroup(tokens, k);
    if (close === -1) continue;
    const before = tokens[k - 1];
    const after = tokens[close + 1];

    // {a} = ... / [a] = ..., in an assignment or after a comma in a declaration.
    if (t.v !== "(") {
      if (isPunc(after, "=") && patternAt(k)) claimGroup(k);
      continue;
    }
    // (x) = ..., ((x))++, but not if (x) ++y.
    if (assigns(after) && !(isName(before) && CONTROL.has(before.v))) {
      let from = k + 1, to = close - 1;
      while (isPunc(tokens[from], "(")) from++, to--;
      if (from === to) claim(tokens[from]);
    }
    if (isName(before) && /^(for|await)$/.test(before.v)) claimLoop(k + 1, close);
    const params =
      isPunc(after, "=>") ||                                   // (a, b) => ...
      (isName(before) && (before.v === "function" || before.v === "catch")) ||
      (isPunc(before, "*") && tokens[k - 2]?.v === "function") ||
      // f(a, b) { ... }, a method or a function with a name. `if (x) { ... }` has the same
      // shape, so in a block the control keywords are excluded rather than checked.
      (isPunc(after, "{") &&
       (members.has(inside) || (isName(before) && !before.dotted && !CONTROL.has(before.v))));
    if (params) claimGroup(k);
  }
  return out;
}

// name -> tag, for the identifiers whose widget kind the file settles beyond
// doubt. A name declared twice keeps its kind only if both agree.
function widgetLocals(tokens, classOfTag) {
  const shadowed = shadowedNames(tokens);
  const kinds = new Map();
  const conflicted = new Set();

  for (let k = 0; k < tokens.length; k++) {
    const t = tokens[k];
    if (!isName(t) || t.dotted || !/^(const|let|var)$/.test(t.v)) continue;
    const name = tokens[k + 1];
    if (!isName(name)) continue;
    // `for (const k of …)` and a bare `let x;` bind the name too, so they have
    // to disqualify it rather than simply not being a maker declaration.
    if (!isPunc(tokens[k + 2], "=")) { shadowed.add(name.v); continue; }

    // The widget has to be the whole value: `lv.tabview(p).addTab("a")` is another
    // one. What follows it either ends the declaration or starts a new line.
    const tag = makerAt(tokens, k + 3, classOfTag);
    const end = tag ? afterWidget(tokens, k + 3) : 0;
    const after = tokens[end];
    const whole = end && (!after || (after.kind === "punc" ? /^[;,)}]$/.test(after.v)
                                                                  : after.line > tokens[end - 1].line));
    if (!whole) { shadowed.add(name.v); continue; }
    const seen = kinds.get(name.v);
    if (seen !== undefined && seen !== tag) conflicted.add(name.v);
    kinds.set(name.v, tag);
  }

  for (const name of [...shadowed, ...conflicted]) kinds.delete(name);
  return kinds;
}

// Visits every call whose widget kind this scan is certain about: onMaker(tag,
// open, parent, { name, within }) for `lv.<tag>(...)`, where `parent` is the tag of the
// widget it is made inside or null if that is not certain, `name` the variable that is
// certain to hold this one and `within` the one that holds the parent, null if there is
// none, and onMethod(tag, receiver, method, open) for a method on such a widget. `method`
// is the name's token and `open` the index of the call's `(`.
export function walkWidgetCalls(tokens, classOfTag, { onMaker, onMethod }) {
  const locals = widgetLocals(tokens, classOfTag);

  // Walks `.method(...)` links from the token after a call's `)`, as long as
  // each one is known to hand the same widget back.
  const followChain = (from, tag, receiver) => {
    let k = from;
    for (;;) {
      if (!isAccess(tokens[k]) || !isName(tokens[k + 1]) || !isPunc(tokens[k + 2], "(")) return;
      const method = tokens[k + 1];
      onMethod(tag, receiver, method, k + 2);
      if (!CHAINS.has(method.v)) return;
      const close = matchGroup(tokens, k + 2);
      if (close === -1) return;
      k = close + 1;
    }
  };

  // The tag of the widget that tokens[from, to) is, if it is nothing but one.
  const widgetIn = (from, to) => {
    const t = tokens[from];
    if (to === from + 1) return isName(t) ? locals.get(t.v) ?? null : null;
    const tag = makerAt(tokens, from, classOfTag);
    return tag && afterWidget(tokens, from) === to ? tag : null;
  };

  for (let k = 0; k < tokens.length; k++) {
    // lv.chart(p, {}).push(3) — the kind is right there in the expression.
    const tag = makerAt(tokens, k, classOfTag);
    if (tag) {
      const close = matchGroup(tokens, k + 3);
      const [from, to] = splitOn(tokens, k + 4, close, ",")[0];
      const declared = /^(const|let|var)$/.test(tokens[k - 3]?.v) && locals.has(tokens[k - 2].v);
      const parent = widgetIn(from, to);
      onMaker?.(tag, k + 3, parent, { name: declared ? tokens[k - 2].v : null, within: parent && to === from + 1 ? tokens[from].v : null });
      if (close !== -1) followChain(close + 1, tag, `lv.${tag}()`);
      continue;
    }
    // chart.push(3), where the file said what `chart` is.
    const t = tokens[k];
    if (isName(t) && !t.dotted && locals.has(t.v) && isAccess(tokens[k + 1])) {
      followChain(k + 1, locals.get(t.v), t.v);
    }
  }
}

// Reports { line, receiver, method, tag, allowed } for every call this scan is
// certain about and the firmware would refuse. `allowed` is null for a method that
// names the kinds it refuses rather than the ones it takes.
export function findWrongKindCalls(src, model) {
  const { classOfTag, classesOfMethod, refusedByMethod, tagOfClass } = model;
  const { tokens, skipLines } = tokenize(src);
  const problems = [];

  walkWidgetCalls(tokens, classOfTag, {
    onMethod(tag, receiver, method) {
      const cls = classOfTag.get(tag);
      const allowed = classesOfMethod.get(method.v);
      const refused = refusedByMethod.get(method.v)?.has(cls) || (allowed && !allowed.has(cls));
      if (!refused || skipLines.has(method.line)) return;
      problems.push({
        line: method.line,
        receiver,
        method: method.v,
        tag,
        allowed: allowed ? [...allowed].map(cls => tagOfClass.get(cls) ?? cls) : null,
      });
    },
  });

  return problems;
}

// Reports { line, tag, parent } for every maker certainly given a parent the
// firmware refuses.
export function findWrongParents(src, model) {
  const { classOfTag, refusedParents } = model;
  const { tokens, skipLines } = tokenize(src);
  const problems = [];
  walkWidgetCalls(tokens, classOfTag, {
    onMaker(tag, open, parent) {
      const { line } = tokens[open];
      if (refusedParents.has(classOfTag.get(parent)) && !skipLines.has(line)) problems.push({ line, tag, parent });
    },
    onMethod() {},
  });
  return problems;
}
