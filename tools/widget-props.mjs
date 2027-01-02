// widget-props.mjs — which props a script may give which widget.
//
// The board ignores a prop it does not know, so a typo, a prop that does not
// exist and a prop on the wrong widget all look the same there: nothing
// happens. bindings_lv.cpp already says what a key is good for, in two halves:
// read_props() reads each key into a field of a Props, some of them only for some
// classes, and apply_props() uses the fields, some of them only under an
// lv_obj_check_type() or lv_obj_has_class() test. So which widgets a key has an
// effect on is derived from those rather than restated.
//
// A field's kinds come from what it is used for. In each statement that mentions
// the field, every use of the widget sits under some set of type tests, possibly
// inside a helper such as widget_set_value(). If all of them do, those kinds are
// the only ones the key does anything on. One use outside any test, or a test this
// cannot read, makes the key valid everywhere: a missed report costs less than a
// false one.

import { DERIVED, tokenize, isPunc, isName, matchGroup, splitOn, walkWidgetCalls } from "./widget-methods.mjs";
import { splitLines, transformJsx } from "./jsx.mjs";

// ---------------------------------------------------------------- from the C

// A set of classes, or null for "any widget".
const both = (a, b) => (!a ? b : !b ? a : new Set([...a].filter(c => b.has(c))));
const either = (a, b) => (!a || !b ? null : new Set([...a, ...b]));

// The tokens of a C function's body, `{` first, and its parameters as
// { type, name }. Null when the source has no definition of it.
function cFunction(cSource, name) {
  // The name goes first and its type is looked back at, which is much the faster search.
  const m = new RegExp(`${name}(?<=\\b(\\w+)\\s+\\*?${name})\\s*\\(([^;{}()]*)\\)\\s*\\{`).exec(cSource);
  if (!m) return null;
  const { tokens } = tokenize(cSource.slice(m.index + m[0].length - 1), true);
  const close = matchGroup(tokens, 0);
  if (close === -1) return null;
  const params = m[2].split(",").map(p => {
    const [, type, param] = p.match(/^\s*(.*?)(\w*)\s*$/s);
    return { type: type.replace(/\s/g, ""), name: param };
  });
  return { returns: m[1], params, tokens: tokens.slice(0, close + 1) };
}

const TYPE_TESTS = ["lv_obj_check_type", "lv_obj_has_class"];

// The classes a condition proves the widget to be when it holds, or null.
function provenBy(tokens, from, to, ctx) {
  const ors = splitOn(tokens, from, to, "||");
  if (ors.length > 1) return ors.map(([a, b]) => provenBy(tokens, a, b, ctx)).reduce(either);
  const ands = splitOn(tokens, from, to, "&&");
  if (ands.length > 1) return ands.map(([a, b]) => provenBy(tokens, a, b, ctx)).reduce(both);

  if (isPunc(tokens[from], "(") && matchGroup(tokens, from) === to - 1)
    return provenBy(tokens, from + 1, to - 1, ctx);
  const text = tokens.slice(from, to).map(t => t.v).join(" ");
  const check = text.match(/^(\w+) \( (\w+) , & lv_(\w+)_class \)$/);
  if (check && TYPE_TESTS.includes(check[1])) {
    if (check[2] !== ctx.obj) return null;
    const derived = check[1] === "lv_obj_has_class" ? DERIVED[check[3]] ?? [] : [];
    return new Set([check[3], ...derived]);
  }
  const cls = text.match(/^cls == & lv_(\w+)_class$/);
  if (cls) return new Set([cls[1]]);
  const kind = text.match(/^magic == (\w+)$/);
  if (kind && ctx.classOfKind.has(kind[1])) return new Set([ctx.classOfKind.get(kind[1])]);
  return ctx.aliases.get(text) ?? null;
}

// What is known about the widget's class at each token of a function body, and the
// [from, to) of each statement in it, the ones inside another after it.
function provenAt(tokens, ctx) {
  const at = new Array(tokens.length).fill(null);
  const statements = [];
  const mark = (from, to, known) => { for (let k = from; k < to; k++) at[k] = known; };

  // Handles the statement at k and returns the index after it.
  const statement = (k, known) => {
    const t = tokens[k];
    if (isPunc(t, "{")) {
      const close = matchGroup(tokens, k);
      mark(k, close + 1, known);
      for (let j = k + 1; j < close;) j = statement(j, known);
      return close + 1;
    }
    if (isName(t) && /^(if|for|while|switch)$/.test(t.v) && isPunc(tokens[k + 1], "(")) {
      const close = matchGroup(tokens, k + 1);
      mark(k, close + 1, known);
      const proven = t.v === "if" ? provenBy(tokens, k + 2, close, ctx) : null;
      const whole = [k, k];
      statements.push(whole);
      let next = statement(close + 1, both(known, proven));
      if (t.v === "if" && isName(tokens[next]) && tokens[next].v === "else")
        next = statement(next + 1, known);
      whole[1] = next;
      return next;
    }
    let j = k;
    while (j < tokens.length - 1 && !isPunc(tokens[j], ";")) {
      const close = /^[([{]$/.test(tokens[j].v) ? matchGroup(tokens, j) : j;
      j = Math.max(close, j) + 1;
    }
    mark(k, j + 1, known);
    statements.push([k, j + 1]);
    // const bool roller = lv_obj_check_type(...); names a test for later ones.
    if (tokens.slice(k, k + 2).map(x => x.v).join(" ") === "const bool" && isPunc(tokens[k + 3], "=")) {
      const name = tokens[k + 2].v;
      const proven = provenBy(tokens, k + 4, j, ctx);
      ctx.aliases.set(name, ctx.aliases.has(name) ? null : proven);
    }
    return j + 1;
  };

  statement(0, null);
  return { at, statements };
}

// The classes on which tokens[from, to) do anything to the widget: the union
// over each use of it, or null if one of them is unconditional or there is none.
function affected(tokens, at, from, to, ctx) {
  let out = new Set();
  let uses = 0;
  for (let k = from; k < to; k++) {
    const t = tokens[k];
    if (!isName(t) || t.dotted || t.v !== ctx.obj) continue;
    if (isPunc(tokens[k - 1], "(") && TYPE_TESTS.includes(tokens[k - 2]?.v)) continue;
    uses++;
    out = either(out, both(at[k], affectedByCall(tokens, k, ctx)));
    if (!out) return null;
  }
  return uses ? out : null;
}

// When the widget at k is an argument to a void function defined in this
// source, the classes that function does anything to. Null for any other use.
function affectedByCall(tokens, k, ctx) {
  let open = k - 1, index = 0;
  if (!isPunc(tokens[k + 1], ",") && !isPunc(tokens[k + 1], ")")) return null;
  if (!isPunc(tokens[open], ",") && !isPunc(tokens[open], "(")) return null;
  for (let depth = 0; open >= 0; open--) {
    if (isPunc(tokens[open], ")")) depth++;
    else if (isPunc(tokens[open], "(") && depth-- === 0) break;
    else if (isPunc(tokens[open], ",") && depth === 0) index++;
  }
  const callee = tokens[open - 1];
  if (!isName(callee) || ctx.visiting.has(callee.v)) return null;
  const fn = cFunction(ctx.cSource, callee.v);
  if (!fn || fn.returns !== "void" || !fn.params[index]) return null;
  const inner = { ...ctx, obj: fn.params[index].name, aliases: new Map(),
                  visiting: new Set([...ctx.visiting, callee.v]) };
  return affected(fn.tokens, provenAt(fn.tokens, inner).at, 0, fn.tokens.length, inner);
}

const unfollowed = (fnName, tokens, k) => new Error(
  `${fnName}() uses its props in a way tools/widget-props.mjs cannot follow, near "` +
  tokens.slice(Math.max(0, k - 4), k + 5).map(t => t.str ?? t.v).join(" ") + `"`);

// Every key a function reads off its props object, as { key, field, kinds, as }: the
// member of a Props the value goes to, if it goes to one, the classes the read is made
// for, or null for all, and the PropReader method that reads it. `source` is the C spelling of the object, `passes`
// the calls that may take it whole. Any other use of it, or of the PropReader made
// on it, could read keys unseen, and so fail valid scripts, which is why it throws.
function keysRead(fnName, { tokens }, source, passes, ctx) {
  const src = tokenize(source).tokens.map(t => t.v);
  const sourceAt = k => src.every((v, j) => tokens[k + j]?.v === v) && !tokens[k].dotted;
  const { at } = provenAt(tokens, ctx);
  const reads = [];
  let reader = null;     // PropReader in(ctx, props);

  for (let k = 0; k < tokens.length; k++) {
    if (sourceAt(k)) {
      const before = tokens.slice(Math.max(0, k - 5), k).map(t => t.v).join(" ");
      if (/\bJS_IsObject \($/.test(before) || passes.some(p => before.endsWith(`${p} ( ctx ,`))) continue;
      const made = before.match(/^PropReader (\w+) \( ctx ,$/);
      if (!made || !isPunc(tokens[k + src.length], ")") || (reader && reader !== made[1]))
        throw unfollowed(fnName, tokens, k);
      reader = made[1];
      continue;
    }
    if (!reader || !isName(tokens[k]) || tokens[k].dotted || tokens[k].v !== reader) continue;
    if (isPunc(tokens[k + 1], ".") && tokens[k + 2]?.v === "ok") continue;
    const key = tokens[k + 4]?.str;
    if (!isPunc(tokens[k + 1], ".") || !isPunc(tokens[k + 3], "(") || key === undefined ||
        !isPunc(tokens[k + 5], ","))
      throw unfollowed(fnName, tokens, k);
    const args = tokens.slice(k + 5, matchGroup(tokens, k + 3)).map(t => t.v).join(" ");
    reads.push({ key, field: args.match(/, & \w+ - > (\w+)$/)?.[1] ?? null, kinds: at[k], as: tokens[k + 2].v });
  }
  return reads;
}

// Field -> the classes that apply_props() does anything to with it, or null for all.
function fieldsApplied(fnName, { tokens }, props, ctx) {
  const { at, statements } = provenAt(tokens, ctx);
  const fields = new Map();
  for (let k = 0; k < tokens.length; k++) {
    if (!isName(tokens[k]) || tokens[k].dotted || tokens[k].v !== props) continue;
    if (!isPunc(tokens[k + 1], ".") || !isName(tokens[k + 2])) throw unfollowed(fnName, tokens, k);
    const field = tokens[k + 2].v;
    const [from, to] = statements.findLast(([a, b]) => a <= k && k < b);
    const kinds = both(at[k], affected(tokens, at, from, to, ctx));
    fields.set(field, fields.has(field) ? either(fields.get(field), kinds) : kinds);
  }
  return fields;
}

// { set, create, all }: what .set() reads, what only a maker reads, and both,
// each a Map of key -> Set of LVGL classes, or null for every widget. `readAs` is a
// Map of every key -> the PropReader method that reads it. Throws
// rather than returning a table too thin to be right, as deriveModel() does.
export function derivePropModel(cSource, model) {
  const ctx = obj => ({ cSource, obj, classOfKind: model.classOfKind, aliases: new Map(), visiting: new Set() });
  const param = (fn, type) => fn?.params.find(p => p.type === type)?.name;

  const read = cFunction(cSource, "read_props");
  const props = param(read, "JSValueConst");
  if (!props) throw new Error("no props found — read_props() moved");
  const apply = cFunction(cSource, "apply_props");
  const obj = param(apply, "lv_obj_t*"), values = param(apply, "constProps&");
  if (!obj || !values) throw new Error("no props found — apply_props() moved");

  const applied = fieldsApplied("apply_props", apply, values, ctx(obj));
  const set = new Map(), readAs = new Map();
  for (const { key, field, kinds, as } of keysRead("read_props", read, props, [], ctx(null))) {
    readAs.set(key, as);
    if (!applied.has(field)) throw new Error(`read_props() reads "${key}" and apply_props() does not use it`);
    const known = both(kinds, applied.get(field));
    // Tests that contradict each other say this is misread, not that no widget
    // takes the key.
    set.set(key, known?.size ? known : null);
  }
  if (set.size === 0) throw new Error("no props found — read_props() reads no keys");
  if (![...applied.values()].some(Boolean))
    throw new Error("no per-kind props found — lv_obj_check_type moved");

  const make = cFunction(cSource, "js_lv_make");
  if (!make) throw new Error("no maker props found — js_lv_make moved");
  const makers = keysRead("js_lv_make", make, "argv[1]", ["read_props"], ctx("obj")).filter(({ key }) => !set.has(key));
  const create = new Map(makers.map(({ key, kinds }) => [key, kinds]));
  for (const { key, as } of makers) readAs.set(key, as);

  return { set, create, all: new Map([...set, ...create]), readAs, tagOfClass: model.tagOfClass };
}

// ---------------------------------------------------------------- from the runtime

// What app/lib/ui.js adds on top for a JSX element: the names it keeps for
// itself, and the elements a parent makes rather than an lv.<tag>().
export function deriveJsxModel(uiSource, props, model) {
  const table = name => {
    const m = uiSource.match(new RegExp(`const ${name}\\s*=\\s*\\{([\\s\\S]*?)\\};`));
    if (!m) throw new Error(`${name} is gone — the prop check can no longer see the runtime's own names`);
    return [...m[1].matchAll(/(\w+)\s*:\s*(?:"(\w+)")?/g)].map(e => [e[1], e[2]]).filter(([name]) => name !== "__proto__");
  };
  const anywhere = [...table("NOT_A_PROP"), ...table("EVENTS")].map(([name]) => name)
    .filter(name => name !== "defaultValue");

  // The one name of the runtime's own that only some tags take: the inputs.
  const inputs = new Set(table("INPUT").map(([tag]) => model.classOfTag.get(tag)));
  const all = new Map([...props.all, ["defaultValue", inputs]]);

  // owner.w.addTab(create.name) — the prop a parent-made element
  // hands its parent, on the element whose parent has that method.
  const made = new Map();
  const parentMade = table("PARENT_MADE");
  for (const m of uiSource.matchAll(/owner\.w\.(\w+)\(.*?\b(?:props|create)\.(\w+)/g)) {
    const parents = [...(model.classesOfMethod.get(m[1]) ?? [])].map(c => model.tagOfClass.get(c));
    for (const [tag, parent] of parentMade)
      if (parents.includes(parent)) made.set(tag, m[2]);
  }
  for (const [tag] of parentMade)
    if (!made.has(tag)) throw new Error(`cannot see which prop <${tag}> hands its parent`);

  return { props: { ...props, all }, classOfTag: model.classOfTag, refusedParents: model.refusedParents, anywhere, made,
           parentOf: new Map(parentMade) };
}

// ---------------------------------------------------------------- the scripts

const SKIP = /(?:\/\/|\/\*).*\bcheck-js-api:\s*ignored prop on purpose\b/;
const SKIP_KIND = /(?:\/\/|\/\*).*\bcheck-js-api:\s*wrong kind on purpose\b/;

// Lines that opt out. Read off the raw text, because the JSX transform drops a
// comment between attributes.
function skippedLines(src, marker = SKIP) {
  const out = new Set();
  splitLines(src).forEach((line, k) => { if (marker.test(line)) out.add(k + 1); });
  return out;
}

// Edit distance counting a swap of neighbours as one, since that is the usual
// typo.
function distance(a, b) {
  const d = Array.from({ length: a.length + 1 }, (_, i) => [i]);
  for (let j = 0; j <= b.length; j++) d[0][j] = j;
  for (let i = 1; i <= a.length; i++) {
    for (let j = 1; j <= b.length; j++) {
      d[i][j] = Math.min(d[i - 1][j] + 1, d[i][j - 1] + 1,
                         d[i - 1][j - 1] + (a[i - 1] === b[j - 1] ? 0 : 1));
      if (i > 1 && j > 1 && a[i - 1] === b[j - 2] && a[i - 2] === b[j - 1])
        d[i][j] = Math.min(d[i][j], d[i - 2][j - 2] + 1);
    }
  }
  return d[a.length][b.length];
}

// The nearest name, if it is near enough to be what was meant: one edit per
// three letters, two at most, so that `gab` is not taken for `pad`.
function nearest(key, names) {
  const limit = Math.min(2, Math.floor(key.length / 3));
  let best = null, at = limit + 1;
  for (const name of names) {
    const d = distance(key.toLowerCase(), name.toLowerCase());
    if (d < at) { best = name; at = d; }
  }
  return best;
}

// The names in an object literal, `{` at `open`, as { key, line }. A spread, a
// computed key, an accessor and a quoted key with an escape in it are left out.
function literalKeys(tokens, open) {
  const close = matchGroup(tokens, open);
  const out = [];
  const outside = t => t.sub !== tokens[open].sub;   // inside a template's ${ }
  for (let k = open + 1; k < close; k++) {
    const t = tokens[k], next = tokens[k + 1];
    const quoted = t.str !== undefined && !t.str.includes("\\");
    const method = isPunc(next, "(") && isPunc(tokens[matchGroup(tokens, k + 1) + 1], "{");
    if (isName(t) ? isPunc(next, ":") || isPunc(next, ",") || isPunc(next, "}") || method
                  : quoted && (isPunc(next, ":") || method)) {
      out.push({ key: t.str ?? t.v, line: t.line });
    }
    for (; k < close && (outside(tokens[k]) || !isPunc(tokens[k], ",")); k++) {
      if (tokens[k].kind !== "punc" || !/^[([{]$/.test(tokens[k].v)) continue;
      k = matchGroup(tokens, k);
      if (k === -1) return out;
    }
  }
  return out;
}

// The classes of what a parent makes, which no maker names: test_props in the host build
// checks that they are.
const PARENT_MADE_CLASS = { row: "list_button", tab: "obj" };

// Reports { line, key, where, allowed, createOnly, suggestion } for every key in
// a literal passed to a maker or to .set() that the widget it is for ignores.
// `allowed` is null when no widget reads the key.
export function findBadProps(src, props, model) {
  const { tokens } = tokenize(src);
  const skip = skippedLines(src);
  const problems = [];

  const check = (open, tag, where, known) => {
    // The literal has to be the whole argument: `{...} && x` is not one.
    const after = tokens[matchGroup(tokens, open) + 1];
    if (!isPunc(after, ")") && !isPunc(after, ",")) return;
    const cls = model.classOfTag.get(tag);
    const fits = kinds => !kinds || kinds.has(cls);
    for (const { key, line } of literalKeys(tokens, open)) {
      if (skip.has(line) || (known.has(key) && fits(known.get(key)))) continue;
      const kinds = props.all.get(key);
      problems.push({
        line, key, where,
        allowed: kinds ? [...kinds].map(c => c === "list_button" ? "a list's row" : `lv.${props.tagOfClass.get(c) ?? c}`) : null,
        createOnly: props.create.has(key) && fits(kinds),
        suggestion: props.all.has(key) ? null
          : nearest(key, [...known].filter(([, k]) => fits(k)).map(([name]) => name)),
      });
    }
  };

  walkWidgetCalls(tokens, model.classOfTag, {
    onMaker(tag, open) {
      const close = matchGroup(tokens, open);
      if (close === -1 || isPunc(tokens[open + 1], "...")) return;
      const args = splitOn(tokens, open + 1, close, ",");
      const second = args[1]?.[0];
      if (second !== undefined && isPunc(tokens[second], "{"))
        check(second, tag, `lv.${tag}()`, props.all);
    },
    onMethod(tag, receiver, method, open) {
      if (method.v === "set" && isPunc(tokens[open + 1], "{"))
        check(open + 1, tag, receiver.startsWith("lv.") ? receiver : `${receiver} (an lv.${tag})`, props.set);
    },
  });
  return problems.sort((a, b) => a.line - b.line);
}

// The same for the attributes of JSX elements. A component's props are its own
// business, so only lowercase tags are looked at.
export function findBadJsxProps(src, jsx, file) {
  const { props, classOfTag, anywhere, made } = jsx;
  const skip = skippedLines(src);
  const problems = [];

  transformJsx(src, file, ({ name: tag, attrs }) => {
    const cls = classOfTag.get(tag) ?? PARENT_MADE_CLASS[tag];
    if (!cls) return;
    const fits = kinds => !kinds || kinds.has(cls);
    const owners = key => [...made].filter(([, prop]) => prop === key).map(([t]) => t);
    for (const { name: key, line } of attrs) {
      if (skip.has(line) || anywhere.includes(key) || made.get(tag) === key) continue;
      const known = props.all.has(key);
      const kinds = props.all.get(key);
      if (known && fits(kinds)) continue;
      const tags = known ? [...kinds].map(c => c === "list_button" ? "row" : props.tagOfClass.get(c) ?? c) : [];
      const allowed = [...tags, ...owners(key)].map(t => `<${t}>`);
      problems.push({
        line, key, where: `<${tag}>`,
        allowed: allowed.length ? allowed : null,
        createOnly: false,
        suggestion: allowed.length ? null
          : nearest(key, [...[...props.all].filter(([, k]) => fits(k)).map(([n]) => n),
                          ...anywhere, ...(made.has(tag) ? [made.get(tag)] : [])]),
      });
    }
  });
  return problems.sort((a, b) => a.line - b.line);
}

// The line of `code` its value is on, if it is nothing but a string, a template with
// no substitutions or a number, and 0 for any other expression. Comments are not
// tokens, so they change nothing. A string, a template or a regex has no text in `v`,
// so an expression that holds one is no number.
function literalLine(code) {
  const { tokens } = tokenize(code);
  const number = tokens.every(t => t.v) ? tokens.map(t => t.v).join("").replace(/_/g, "") : NaN;
  const literal = (tokens.length === 1 && tokens[0].pieces) || !Number.isNaN(Number(number));
  return literal ? tokens[0].line : 0;
}

// Reports { line, child, parent, takes } for every element, and every text, written
// among the children of an element that cannot have it: one the firmware refuses as a
// parent, unless the child is the one the parent makes itself. `child` is null for
// text, and `takes` the tag that would do, or null.
export function findWrongJsxParents(src, jsx, file) {
  const { classOfTag, refusedParents, parentOf } = jsx;
  const skip = skippedLines(src, SKIP_KIND);
  const problems = [];
  const check = (child, line, parent) => {
    if (!refusedParents.has(classOfTag.get(parent)) || skip.has(line)) return;
    const takes = [...parentOf].find(([, p]) => p === parent)?.[0] ?? null;
    if (child === null || child !== takes) problems.push({ line, child, parent, takes });
  };
  transformJsx(src, file, ({ name, line, parent }) => {
    if (classOfTag.has(name) || parentOf.has(name)) check(name, line, parent);
  }, ({ line, parent, code }) => {
    if (code === null) return check(null, line, parent);
    const at = literalLine(code);
    if (at) check(null, line + at - 1, parent);
  });
  return problems;
}

export function describeWrongJsxParent({ child, parent, takes }) {
  return `${child ? `<${child}>` : "text"} cannot go inside <${parent}>, which takes ` +
         (takes ? `only <${takes}>` : "no children");
}

export function describeBadProp(p) {
  if (p.createOnly) return `"${p.key}" does nothing in .set() on ${p.where}: it is only read when the widget is created`;
  if (p.allowed) return `"${p.key}" does nothing on ${p.where}: only ${p.allowed.join(", ")} can use it`;
  return `"${p.key}" on ${p.where} is not a prop` + (p.suggestion ? `, did you mean "${p.suggestion}"?` : "");
}
