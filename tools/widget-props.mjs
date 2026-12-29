// widget-props.mjs — which props a script may give which widget.
//
// The board ignores a prop it does not know, so a typo, a prop that does not
// exist and a prop on the wrong widget all look the same there: nothing
// happens. apply_props() in bindings_lv.cpp already says which keys are read
// and, through its lv_obj_check_type() tests, which widgets each has an effect
// on, so both are derived from it here rather than restated.
//
// A key's kinds come from what its value is used for. Between reading a key and
// being done with it, every use of the widget sits under some set of type
// tests, possibly inside a helper such as widget_set_value(). If all of them
// do, those kinds are the only ones the key does anything on. One use outside
// any test, or a test this cannot read, makes the key valid everywhere: a
// missed report costs less than a false one.

import { tokenize, isPunc, isName, matchGroup, walkWidgetCalls } from "./widget-methods.mjs";
import { transformJsx } from "./jsx.mjs";

// ---------------------------------------------------------------- from the C

// A set of classes, or null for "any widget".
const both = (a, b) => (!a ? b : !b ? a : new Set([...a].filter(c => b.has(c))));
const either = (a, b) => (!a || !b ? null : new Set([...a, ...b]));

// The tokens of a C function's body, `{` first, and its parameters as
// { type, name }. Null when the source has no definition of it.
function cFunction(cSource, name) {
  const m = new RegExp(`\\b(\\w+)\\s+\\*?${name}\\s*\\(([^;{}()]*)\\)\\s*\\{`).exec(cSource);
  if (!m) return null;
  const { tokens } = tokenize(cSource.slice(m.index + m[0].length - 1));
  const close = matchGroup(tokens, 0);
  if (close === -1) return null;
  const params = m[2].split(",").map(p => {
    const [, type, param] = p.match(/^\s*(.*?)(\w*)\s*$/s);
    return { type: type.replace(/\s/g, ""), name: param };
  });
  return { returns: m[1], params, tokens: tokens.slice(0, close + 1) };
}

// Splits tokens[from, to) on an operator at nesting depth zero.
function splitOn(tokens, from, to, op) {
  const parts = [];
  let start = from;
  for (let k = from; k < to; k++) {
    if (isPunc(tokens[k], "(") || isPunc(tokens[k], "[") || isPunc(tokens[k], "{")) {
      const close = matchGroup(tokens, k);
      if (close === -1) break;
      k = close;
    } else if (isPunc(tokens[k], op)) {
      parts.push([start, k]);
      start = k + 1;
    }
  }
  parts.push([start, to]);
  return parts;
}

// The classes a condition proves the widget to be when it holds, or null.
function provenBy(tokens, from, to, ctx) {
  const ors = splitOn(tokens, from, to, "||");
  if (ors.length > 1) return ors.map(([a, b]) => provenBy(tokens, a, b, ctx)).reduce(either);
  const ands = splitOn(tokens, from, to, "&&");
  if (ands.length > 1) return ands.map(([a, b]) => provenBy(tokens, a, b, ctx)).reduce(both);

  if (isPunc(tokens[from], "(") && matchGroup(tokens, from) === to - 1)
    return provenBy(tokens, from + 1, to - 1, ctx);
  const text = tokens.slice(from, to).map(t => t.v).join(" ");
  const check = text.match(/^lv_obj_check_type \( (\w+) , & lv_(\w+)_class \)$/);
  if (check) return check[1] === ctx.obj ? new Set([check[2]]) : null;
  const kind = text.match(/^magic == (\w+)$/);
  if (kind && ctx.classOfKind.has(kind[1])) return new Set([ctx.classOfKind.get(kind[1])]);
  return ctx.aliases.get(text) ?? null;
}

// What is known about the widget's class at each token of a function body.
function provenAt(tokens, ctx) {
  const at = new Array(tokens.length).fill(null);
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
      let next = statement(close + 1, both(known, proven));
      if (t.v === "if" && isName(tokens[next]) && tokens[next].v === "else")
        next = statement(next + 1, known);
      return next;
    }
    let j = k;
    while (j < tokens.length - 1 && !isPunc(tokens[j], ";")) {
      const close = /^[([{]$/.test(tokens[j].v) ? matchGroup(tokens, j) : j;
      j = Math.max(close, j) + 1;
    }
    mark(k, j + 1, known);
    // const bool roller = lv_obj_check_type(...); names a test for later ones.
    if (tokens.slice(k, k + 2).map(x => x.v).join(" ") === "const bool" && isPunc(tokens[k + 3], "=")) {
      const name = tokens[k + 2].v;
      const proven = provenBy(tokens, k + 4, j, ctx);
      ctx.aliases.set(name, ctx.aliases.has(name) ? null : proven);
    }
    return j + 1;
  };

  statement(0, null);
  return at;
}

// The classes on which tokens[from, to) do anything to the widget: the union
// over each use of it, or null if one of them is unconditional or there is none.
function affected(tokens, at, from, to, ctx) {
  let out = new Set();
  let uses = 0;
  for (let k = from; k < to; k++) {
    const t = tokens[k];
    if (!isName(t) || t.dotted || t.v !== ctx.obj) continue;
    if (isPunc(tokens[k - 1], "(") && tokens[k - 2]?.v === "lv_obj_check_type") continue;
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
  return affected(fn.tokens, provenAt(fn.tokens, inner), 0, fn.tokens.length, inner);
}

// Every key a function reads off its props object: Map of key -> classes|null.
// `source` is the C spelling of that object, `passes` the calls that may take it
// whole. Any other use of it could read keys unseen, and so fail valid scripts,
// which is why it throws.
function keysRead(fnName, fn, source, passes, ctx) {
  const { tokens } = fn;
  const src = tokenize(source).tokens.map(t => t.v);
  const sourceAt = k => src.every((v, j) => tokens[k + j]?.v === v) && !tokens[k].dotted;
  const lost = k => new Error(
    `${fnName}() uses its props in a way tools/widget-props.mjs cannot follow, near "` +
    tokens.slice(Math.max(0, k - 4), k + 5).map(t => t.str ?? t.v).join(" ") + `"`);

  const at = provenAt(tokens, ctx);
  const reads = [];      // [index of the read, key]
  let reader = null;     // auto get = [&](const char *k) { return JS_GetPropertyStr(ctx, props, k); };

  for (let k = 0; k < tokens.length; k++) {
    if (sourceAt(k)) {
      const end = k + src.length;
      const call = tokens[k - 1]?.v === "(" ? tokens[k - 2]?.v : null;
      if (call === "JS_IsObject") continue;
      if (tokens[k - 3]?.v === "(" && tokens[k - 4]?.v === "JS_GetPropertyStr" && isPunc(tokens[end], ",")) {
        if (tokens[end + 1]?.str !== undefined && isPunc(tokens[end + 2], ")")) {
          reads.push([k - 4, tokens[end + 1].str]);
          continue;
        }
        const head = tokens.slice(0, k - 4).map(t => t.v).join(" ")
          .match(/auto (\w+) = \[ & \] \( const char \* (\w+) \) \{ return$/);
        if (head && !reader && tokens[end + 1]?.v === head[2]) { reader = head[1]; continue; }
      }
      if (passes.some(p => tokens.slice(Math.max(0, k - 6), k).some(t => t.v === p)) &&
          isPunc(tokens[end], ")")) continue;
      throw lost(k);
    }
    if (reader && isName(tokens[k]) && !tokens[k].dotted && tokens[k].v === reader) {
      if (!isPunc(tokens[k + 1], "(") || tokens[k + 2]?.str === undefined || !isPunc(tokens[k + 3], ")"))
        throw lost(k);
      reads.push([k, tokens[k + 2].str]);
    }
  }

  const keys = new Map();
  for (const [k, key] of reads) {
    const kinds = both(at[k], affected(tokens, at, k, endOfUse(tokens, k, reads), ctx));
    // Tests that contradict each other say this is misread, not that no widget
    // takes the key.
    const known = kinds?.size ? kinds : null;
    keys.set(key, keys.has(key) ? either(keys.get(key), known) : known);
  }
  return keys;
}

// Where the value read at k stops mattering: the last time its variable is freed
// before being assigned again, and on from there to the next read or the end of
// the block, since a number taken out of the value outlives it.
function endOfUse(tokens, k, reads) {
  let blockEnd = tokens.length;
  for (let j = k, depth = 0; j < tokens.length; j++) {
    if (isPunc(tokens[j], "{")) depth++;
    else if (isPunc(tokens[j], "}") && depth-- === 0) { blockEnd = j; break; }
  }
  if (!isPunc(tokens[k - 1], "=") || !isName(tokens[k - 2])) return blockEnd;
  const name = tokens[k - 2].v;
  let freed = -1;
  for (let j = k; j < blockEnd; j++) {
    if (tokens[j].v !== name) continue;
    if (isPunc(tokens[j + 1], "=")) break;
    if (tokens[j - 4]?.v === "JS_FreeValue") freed = j;
  }
  if (freed === -1) return blockEnd;
  const next = reads.map(([at]) => at).filter(at => at > freed);
  return Math.min(blockEnd, ...next);
}

// { set, create, all }: what .set() reads, what only a maker reads, and both,
// each a Map of key -> Set of LVGL classes, or null for every widget. Throws
// rather than returning a table too thin to be right, as deriveModel() does.
export function derivePropModel(cSource, model) {
  const classOfKind = new Map();
  for (const m of cSource.matchAll(/case\s+(\w+):\s*obj\s*=\s*lv_(\w+)_create\s*\(/g))
    classOfKind.set(m[1], m[2]);
  const ctx = obj => ({ cSource, obj, classOfKind, aliases: new Map(), visiting: new Set() });

  const apply = cFunction(cSource, "apply_props");
  const obj = apply?.params.find(p => p.type === "lv_obj_t*");
  const props = apply?.params.find(p => p.type === "JSValueConst");
  if (!obj || !props) throw new Error("no props found — apply_props() moved");
  const set = keysRead("apply_props", apply, props.name, [], ctx(obj.name));
  if (set.size === 0) throw new Error("no props found — apply_props() reads no keys");
  if (![...set.values()].some(Boolean))
    throw new Error("no per-kind props found — lv_obj_check_type moved");

  const make = cFunction(cSource, "js_lv_make");
  if (!make) throw new Error("no maker props found — js_lv_make moved");
  const create = keysRead("js_lv_make", make, "argv[1]", ["apply_props"], ctx("obj"));
  for (const key of set.keys()) create.delete(key);

  return { set, create, all: new Map([...set, ...create]), tagOfClass: model.tagOfClass };
}

// ---------------------------------------------------------------- from the runtime

// What app/lib/ui.js adds on top for a JSX element: the names it keeps for
// itself, and the elements a parent makes rather than an lv.<tag>().
export function deriveJsxModel(uiSource, props, model) {
  const table = name => {
    const m = uiSource.match(new RegExp(`const ${name}\\s*=\\s*\\{([\\s\\S]*?)\\};`));
    if (!m) throw new Error(`${name} is gone — the prop check can no longer see the runtime's own names`);
    return [...m[1].matchAll(/(\w+)\s*:\s*(?:"(\w+)")?/g)].map(e => [e[1], e[2]]);
  };
  const anywhere = [...table("NOT_A_PROP"), ...table("EVENTS")].map(([name]) => name);

  // owner.w.addTab(String(props.name || "")) — the prop a parent-made element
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

  return { props, classOfTag: model.classOfTag, anywhere, made };
}

// ---------------------------------------------------------------- the scripts

const SKIP = /(?:\/\/|\/\*).*\bcheck-js-api:\s*ignored prop on purpose\b/;

// Lines that opt out. Read off the raw text, because the JSX transform drops a
// comment between attributes.
function skippedLines(src) {
  const out = new Set();
  src.split("\n").forEach((line, k) => { if (SKIP.test(line)) out.add(k + 1); });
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
// three letters, two at most, so that `gap` is not taken for `pad`.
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
        allowed: kinds ? [...kinds].map(c => `lv.${props.tagOfClass.get(c) ?? c}`) : null,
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
      if (second !== undefined && tokens[second].sub === tokens[open].sub && isPunc(tokens[second], "{"))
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
// business, so only lowercase tags are looked at. A <row> or <tab> is a widget
// LVGL makes, whose class our C does not name, so its props are only checked for
// existing at all.
export function findBadJsxProps(src, jsx, file) {
  const { props, classOfTag, anywhere, made } = jsx;
  const skip = skippedLines(src);
  const problems = [];

  transformJsx(src, file, ({ name: tag, attrs }) => {
    const cls = classOfTag.get(tag);
    if (!cls && !made.has(tag)) return;
    const fits = kinds => !kinds || !cls || kinds.has(cls);
    const owners = key => [...made].filter(([, prop]) => prop === key).map(([t]) => t);
    for (const { name: key, line } of attrs) {
      if (skip.has(line) || anywhere.includes(key) || made.get(tag) === key) continue;
      const known = props.all.has(key);
      const kinds = props.all.get(key);
      if (known && fits(kinds)) continue;
      const tags = known ? [...kinds].map(c => props.tagOfClass.get(c) ?? c) : [];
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

export function describeBadProp(p) {
  if (p.createOnly) return `"${p.key}" does nothing in .set() on ${p.where}: it is only read when the widget is created`;
  if (p.allowed) return `"${p.key}" does nothing on ${p.where}: only ${p.allowed.join(", ")} can use it`;
  return `"${p.key}" on ${p.where} is not a prop` + (p.suggestion ? `, did you mean "${p.suggestion}"?` : "");
}
