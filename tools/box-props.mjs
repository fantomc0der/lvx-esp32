// box-props.mjs — two ways to write a box that does not do what it looks like.
//
// Neither is a mistake to the board, so both are warnings. A box with `scroll: true` and no
// `clickable: true` is scrolled by a drag on a button in it, and not by one on a label or on
// the box itself: LVGL looks for what to scroll from the widget under the finger upwards, and
// a box that takes no touches is never that widget. And a size in percent adds nothing to a
// parent that is as large as its content, so where all that is in one has such a size, it
// comes to nothing and is not seen.
//
// The second is said only where the file shows the whole of it: the box, everything in it,
// and that neither is given another size somewhere else. Whatever could change that (a
// spread, a variable, a ref, a component, an event's handler, which is given the widget, or a
// widget that is handed on) leaves it unsaid.

import { tokenize, isPunc, isName, matchGroup, splitOn, walkWidgetCalls } from "./widget-methods.mjs";
import { splitLines, transformJsx } from "./jsx.mjs";

const SKIP = {
  scroll: /(?:\/\/|\/\*).*\bcheck-js-api:\s*scroll without clickable on purpose\b/,
  size: /(?:\/\/|\/\*).*\bcheck-js-api:\s*percentage of nothing on purpose\b/,
};

// ---------------------------------------------------------------- what a file says of a prop

// Of an expression: a string or a boolean that it is for certain, null where the prop counts
// as not given, and OTHER for the rest.
const OTHER = Symbol("other");
const WORDS = { __proto__: null, true: true, false: false, null: null, undefined: null };
function valueOf(tokens, from, to) {
  const t = tokens[from];
  if (to !== from + 1) return OTHER;
  if (isName(t) && t.v in WORDS) return WORDS[t.v];
  return t.str ?? OTHER;
}

// The props of a widget that one place gives it: `props` is a Map of key -> { value, line },
// and `whole` whether there can be no others.
const NONE = { props: new Map(), whole: true };
const UNSEEN = { props: new Map(), whole: false };

function literalProps(tokens, from, to) {
  if (from >= to) return NONE;
  if (!isPunc(tokens[from], "{") || matchGroup(tokens, from) !== to - 1) return UNSEEN;
  const props = new Map();
  for (const [at, end] of splitOn(tokens, from + 1, to - 1, ",")) {
    if (at === end) continue;   // after the last comma
    const key = tokens[at], name = key.str ?? key.v;
    if (!isName(key) && (key.str === undefined || name.includes("\\"))) return UNSEEN;
    // A name alone is a variable. Anything else, an accessor say, has its name elsewhere.
    if (at + 1 !== end && !isPunc(tokens[at + 1], ":")) return UNSEEN;
    props.set(name, { value: valueOf(tokens, at + 2, end), line: key.line });
  }
  return { props, whole: true };
}

const given = (places, key) => places.map(p => p.props.get(key)).filter(Boolean);
const isOff = value => value === false || value === null;

// ---------------------------------------------------------------- the two forms

// The `scroll` of a box that a finger on it does not scroll, or undefined. `made` is what the
// box is made with, and `places` everywhere that it is given props.
function scrollAlone(made, places) {
  const scroll = made.props.get("scroll");
  const taken = places.some(p => !p.whole) || given(places, "clickable").some(({ value }) => !isOff(value));
  return scroll?.value === true && !taken ? scroll : undefined;
}

const AXES = [["w", "wide"], ["h", "high"]];

// An obj has a size of its own until it is told to fit its content. A box has none.
function fitsContent(tag, places, key) {
  const sizes = given(places, key).map(({ value }) => value);
  return sizes.every(v => v === null || v === "content") && (tag === "box" || sizes.includes("content"));
}

// The size in percent of a child, or undefined if it can have another. Two props write over
// an `h`: one line is as high as its text, and a roller's rows are as high as they are many.
function shareOf(places, key) {
  const sizes = given(places, key).filter(({ value }) => value !== null);
  if (!sizes.every(({ value }) => typeof value === "string" && value.endsWith("%"))) return undefined;
  const written = ["oneLine", "visibleRows"].flatMap(prop => given(places, prop));
  return key === "h" && written.some(({ value }) => !isOff(value)) ? undefined : sizes[0];
}

// What is wrong with the sizes in one box, whose children are { tag, places }.
function* nothingIn(tag, places, kids) {
  if (!kids.length || [places, ...kids.map(kid => kid.places)].flat().some(p => !p.whole)) return;
  for (const [key, as] of AXES) {
    const shares = kids.map(kid => shareOf(kid.places, key));
    if (fitsContent(tag, places, key) && shares.every(Boolean))
      yield { line: shares[0].line, form: "size", key, as, child: kids[0].tag, parent: tag };
  }
}

const isParent = tag => tag === "box" || tag === "obj";

function unmarked(problems, written) {
  const lines = splitLines(written);
  return problems.filter(p => !SKIP[p.form].test(lines[p.line - 1])).sort((a, b) => a.line - b.line);
}

// ---------------------------------------------------------------- lv calls

// Reports { line, form, … } for the boxes and objs that `src` makes with lv calls, for
// describeBoxProp(). `written` is as for findUndrawable().
export function findBoxProps(src, model, written = src) {
  const { tokens } = tokenize(src);
  const widgets = [];
  const later = new Map();   // name -> the props that .set() gives it
  const calls = new Map();   // name -> how many makers are declared by it
  const heard = new Set();   // the widgets and names whose events have a handler

  walkWidgetCalls(tokens, model.classOfTag, {
    onMaker(tag, open, parent, { name, within }) {
      const close = matchGroup(tokens, open);
      const args = close === -1 || isPunc(tokens[open + 1], "...") ? null : splitOn(tokens, open + 1, close, ",");
      const made = !args ? UNSEEN : args[1] ? literalProps(tokens, ...args[1]) : NONE;
      widgets.push({ tag, name, within, at: open - 3, made, places: [made] });
      if (name) calls.set(name, (calls.get(name) ?? 0) + 1);
    },
    onMethod(tag, receiver, method, open) {
      // A chain on a maker's call is walked right after that call.
      const made = receiver.startsWith("lv.") ? widgets.at(-1) : null;
      if (method.v === "on") heard.add(made ?? receiver);
      if (method.v !== "set") return;
      const props = literalProps(tokens, open + 1, matchGroup(tokens, open));
      if (made) made.places.push(props);
      else later.set(receiver, [...(later.get(receiver) ?? []), props]);
    },
  });

  // Whether the token at k starts a statement, so that what it comes to goes nowhere.
  const startsStatement = k => [";", "{", "}", ")"].some(v => isPunc(tokens[k - 1], v));
  const isParentOfMaker = k =>
    isPunc(tokens[k - 1], "(") && model.classOfTag.has(tokens[k - 2]?.v) && isPunc(tokens[k - 3], ".") &&
    tokens[k - 4]?.v === "lv" && (isPunc(tokens[k + 1], ",") || isPunc(tokens[k + 1], ")"));
  // Whether everything that is done to the widget is in sight: it is declared once by that
  // name, and only has things made in it and its methods called.
  const inSight = w => {
    if (heard.has(w) || heard.has(w.name)) return false;
    if (!w.name) return startsStatement(w.at);
    return calls.get(w.name) === 1 && tokens.every((t, k) =>
      !isName(t) || t.dotted || t.v !== w.name || /^(const|let|var)$/.test(tokens[k - 1]?.v) || isParentOfMaker(k) ||
      (isPunc(tokens[k + 1], ".") && (startsStatement(k) || tokens[k + 2].v === "bounds")));
  };

  for (const w of widgets) w.places.push(...(later.get(w.name) ?? []));
  const problems = [];
  for (const w of widgets) {
    const scroll = w.tag === "box" && scrollAlone(w.made, w.places);
    if (scroll) problems.push({ line: scroll.line, form: "scroll", parent: w.tag });
    if (!isParent(w.tag) || !w.name || !inSight(w)) continue;
    const kids = widgets.filter(kid => kid.within === w.name);
    if (kids.every(inSight)) problems.push(...nothingIn(w.tag, w.places, kids));
  }
  return unmarked(problems.map(p => ({ ...p, jsx: false })), written);
}

// ---------------------------------------------------------------- JSX elements

// The same for the elements of a .jsx source.
export function findJsxBoxProps(src, model, file) {
  const elements = [];
  const mixed = new Set();   // the elements with more in them than elements of known tags
  transformJsx(src, file, element => {
    const { name: tag, attrs, spread, within } = element;
    if (!model.classOfTag.has(tag)) {
      if (tag) mixed.add(within);
      return;
    }
    const props = new Map(attrs.map(({ name, line, expr }) => {
      const { tokens } = tokenize(expr);
      return [name, { value: valueOf(tokens, 0, tokens.length), line }];
    }));
    elements.push({ tag, element, within, places: [{ props, whole: !spread }],
                    handedOn: attrs.some(({ name }) => /^(ref|children|on[A-Z].*)$/.test(name)) });
  }, ({ within }) => mixed.add(within));

  const problems = [];
  for (const { tag, element, places, handedOn } of elements) {
    const scroll = tag === "box" && scrollAlone(places[0], places);
    if (scroll) problems.push({ line: scroll.line, form: "scroll", parent: tag });
    const kids = elements.filter(kid => kid.within === element);
    if (isParent(tag) && !mixed.has(element) && !handedOn && !kids.some(kid => kid.handedOn))
      problems.push(...nothingIn(tag, places, kids));
  }
  return unmarked(problems.map(p => ({ ...p, jsx: true })), src);
}

export function describeBoxProp({ form, key, as, child, parent, jsx }) {
  const name = tag => jsx ? `<${tag}>` : `lv.${tag}()`;
  return form === "scroll"
    ? `warning: ${name(parent)} has "scroll" without "clickable", so a drag on a label in it or on itself goes to what is behind it`
    : `warning: "${key}" in percent on ${name(child)} comes to nothing: the ${name(parent)} it is in is as ${as} as what is in it, which is all in percent`;
}
