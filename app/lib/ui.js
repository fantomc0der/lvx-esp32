// ui.js — a component runtime for the LVGL binding layer.
//
// The idea lv_binding_js is built around (describe the UI as a function of
// state and let a reconciler work out which widgets to touch) without the parts
// of it that don't fit this board: no react-reconciler in flash, no npm at
// runtime, no second C layer. This is plain JavaScript over the same `lv`
// bindings a hand-written script uses, so it costs nothing until an app asks
// for it, and an app can drop back to `lv.*` at any point.
//
// It is bundled into an app by tools/build-app.mjs; nothing on the device loads
// it. The model and its limits: docs/ui-runtime.md.
//
// The two rules the rest of the file exists to keep:
//
//   * Renders never run during LVGL event dispatch. A state write marks a
//     component dirty and returns; the re-render happens in a promise
//     microtask, which the host drains from loop() after lv_timer_handler() has
//     returned. That is what makes it safe for a click handler to replace the
//     screen it was dispatched from — the hazard every imperative script here
//     has to hand-defer around.
//   * A widget is created once and mutated afterwards. Anything that would
//     otherwise rebuild it every render (event props with a fresh identity,
//     props that did not actually change) is diffed away first.

// ---------------------------------------------------------------- elements

// Tag names are the `lv` maker names, so there is no second vocabulary to learn
// and no mapping table to keep in sync: <slider> is lv.slider().
const HOST_TAGS = ["obj", "button", "label", "slider", "switch", "arc", "list",
                   "chart", "tabview", "textarea", "keyboard", "bar", "checkbox",
                   "roller", "dropdown", "spinner", "led", "box"];

// Two tags that are not makers, because their widget is created by the parent
// rather than by lv.<tag>(parent):
//   <row> in a <list>     -> list.add(text), or list.add() for one with child widgets
//   <tab> in a <tabview>  -> tabview.addTab(name), and children go into the
//                            content container that returns
const PARENT_MADE = { __proto__: null, row: "list", tab: "tabview" };

// Widgets whose own children LVGL places. A tabview's tabs can be deleted, and a new
// one goes after the rest: moving a page with .index() leaves its button where it was.
// So the runtime never reorders those, and a change that would need it to makes the
// whole tabview again. See onlyAppends().
const FIXED_ORDER = { tabview: true };

// The tags for which compatible() has more to ask than whether it is the same one.
const ASKED = { tabview: true, tab: true };

// Tags where text children set the `text` prop instead of becoming a widget.
const TEXT_PROP = { label: true, button: true, row: true, checkbox: true };

// Tags LVGL creates with a placeholder of its own ("Text", "Check box"), which
// has to be blanked when the tree gives no text.
const PLACEHOLDER = { label: true, checkbox: true };

// on<Event> prop -> the .on() event name.
const EVENTS = {
  __proto__: null, onClick: "click", onChange: "change", onPress: "press", onPressing: "pressing",
  onLongPress: "longpress", onRelease: "release", onReady: "ready", onCancel: "cancel",
};

// Props only read when the widget is created. Changing one later does nothing,
// so the diff must not spend a .set() discovering that.
const CREATE_ONLY = { __proto__: null, seriesColor: true, name: true };

// What a prop reverts to when it goes between renders, be it left out, null or
// undefined. Without this, hidden={busy ? true : null} would hide a widget and never
// show it again, because .set() ignores all three. Only props with a knowable neutral
// value are listed, which is why the docs say to pass a value for any other. "theme" is
// the board's word for a style that a script has not set.
// madeWith() has what depends on the tag. This table and the next are asked about any name
// that an app gives a prop, so they inherit none, toString being one.
const RESET = { __proto__: null, hidden: false, scroll: true, clickable: true, knob: true, flex: "none",
                flexAlign: "start", password: false, oneLine: false, infinite: false,
                maxLength: 0, brightness: 255, range: [0, 100], rotation: 0,
                angles: [135, 45], points: 10, divs: [3, 5], duration: 1000, sweep: 200,
                x: 0, y: 0, align: "top-left",
                indicatorColor: "theme", knobColor: "theme", arcWidth: "theme", trackColor: "theme",
                bg: "theme", opacity: "theme", gap: "theme", textAlign: "theme",
                longMode: "wrap", disabled: false, fixedDigits: false };

// The props that take a word or a pair, which false is not, so there it is no value either
// and flex={wrap && "row"} is safe to write for a wrap that is a boolean. Nor is it for one
// that goes back to the theme's: opacity={dim && 0.5} is not to hide the widget. Any other
// number takes false for 0.
const NEVER_FALSE = { __proto__: null, flex: true, flexAlign: true, align: true, range: true, angles: true,
                      divs: true, indicatorColor: true, knobColor: true, arcWidth: true, trackColor: true,
                      bg: true, opacity: true, gap: true, textAlign: true, longMode: true };

// The tags whose widget LVGL makes with one of those off, so that is what it goes back to.
const MADE_WITHOUT = {
  scroll: { button: true, row: true, slider: true, bar: true, switch: true, arc: true,
            spinner: true, checkbox: true, roller: true, box: true },
  clickable: { label: true, spinner: true, box: true },
};

// The tags whose widget LVGL makes with a flex layout.
const MADE_FLEX = { list: "column", tabview: "column", row: "row" };

// The tags whose widget LVGL makes with another align.
const MADE_ALIGN = { keyboard: "bottom-mid" };

// The tags a person changes the value of. With a `value` prop one is controlled: it
// goes back to the prop after every change. `defaultValue` is what it starts at
// without one, and is never looked at again.
const INPUT = { slider: true, switch: true, arc: true, checkbox: true, roller: true,
                dropdown: true, textarea: true, tabview: true };

const NOT_A_PROP = { __proto__: null, key: true, ref: true, children: true, defaultValue: true };

// Props that are one piece of text. They are sent as String() writes them, and
// cleared by a value that is noText().
const AS_TEXT = { __proto__: null, text: true, placeholder: true };

// What createProps() leaves out, in one table because it asks for every prop of a widget. An
// event has its name here, and everything else has true.
const NOT_IN_CREATE = { __proto__: null, ...NOT_A_PROP, ...EVENTS, ...AS_TEXT };

// The names in EVENTS, in its order. Going over a list costs a fraction of a for...in.
const EVENT_PROPS = [];
for (const prop in EVENTS) EVENT_PROPS.push(prop);

// What an object literal inherits from.
const PLAIN = {}.__proto__;

// Taken here, before the app runs, because that can put one of its own in its place.
const ownNames = Object.keys;

// An object literal, which is what JSX makes, is copied in one go, for a third of what the loop
// takes. Any other can inherit props, or have one called __proto__, and only the loop has those.
function h(type, props, ...kids) {
  let p;
  if (props && props.__proto__ === PLAIN) p = { ...props };
  else {
    p = {};
    for (const k in props) p[k] = props[k];
  }
  if (kids.length) p.children = kids.length === 1 ? kids[0] : kids;
  return {
    type,
    key: p.key === undefined || p.key === null ? null : String(p.key),
    props: p,
    kids: p.children === undefined ? [] : flatten(p.children),
  };
}

// A fragment groups children without a widget of its own.
function Fragment(props) { return props.children; }

// null/undefined/false drop out (so `cond && <x/>` works), arrays splice in,
// strings and numbers survive as text.
function flatten(kids, out) {
  out = out || [];
  if (kids === undefined || kids === null || kids === false || kids === true) return out;
  if (!Array.isArray(kids)) {
    out.push(kids);
    return out;
  }
  for (let i = 0; i < kids.length; i++) {
    const k = kids[i];
    if (k === undefined || k === null || k === false || k === true) continue;
    if (Array.isArray(k)) flatten(k, out);
    else out.push(k);
  }
  return out;
}

const isText = v => typeof v === "string" || typeof v === "number";

// The values that are no text in a prop, which are the ones flatten() drops. So
// text={error && error.message} is safe to write. It calls nothing, and its callers
// call String() themselves, because they run at the bottom of the mount recursion, and
// what they need of the stack comes off the depth a tree can have.
function noText(v) { return v === undefined || v === null || typeof v === "boolean"; }

// Whether a tag was given the prop k. One that is null or undefined is one that is not there.
function has(props, k) { return props[k] != null && !(props[k] === false && NEVER_FALSE[k]); }

const tabName = props => noText(props.name) ? "" : String(props.name);

// A placeholder, or null for none.
const hintOf = props => noText(props.placeholder) ? null : String(props.placeholder);

// The `options` to send. One that is no text becomes an empty row, because a picker's
// value is a row number and dropping one would renumber the rest.
function rowsOf(options) {
  if (typeof options === "string" || options.length === undefined) return options;
  const rows = [];
  for (let i = 0; i < options.length; i++) rows.push(noText(options[i]) ? "" : options[i]);
  return rows;
}

// ---------------------------------------------------------------- hooks

let current = null;   // the component instance being rendered
let hookAt = 0;

function slot(init) {
  if (!current) throw new Error("hooks can only be called while a component renders");
  const hooks = current.hooks;
  if (hooks.length <= hookAt) hooks.push(init());
  return hooks[hookAt++];
}

function useState(initial) {
  const inst = current;
  const cell = slot(() => {
    const c = { v: typeof initial === "function" ? initial() : initial };
    c.set = next => {
      const v = typeof next === "function" ? next(c.v) : next;
      // Bailing out on an unchanged value is what lets a poll loop write the
      // same reading every second and render nothing.
      if (Object.is(v, c.v)) return;
      invalidate(inst);   // first, so that a write that throws can be made again
      c.v = v;
    };
    return c;
  });
  return [cell.v, cell.set];
}

function useRef(initial) {
  return slot(() => ({ current: initial }));
}

// Holds what the last render gave. That is taken even from a render that goes on to throw:
// state has moved on by then, and a callback still holding the old value could go on writing
// it back, which renders nothing and so never gets the component out of the throw. A body
// that has called .update() is not the newest any more.
function useNewest(fn) {
  const held = useRef(fn);
  if (!working.over) held.current = fn;
  return held;
}

// The state and a dispatch(action) that is the same function in every render. The reducer
// runs in dispatch() itself, and is the one that the last render gave.
function useReducer(reducer, initial, init) {
  const held = useNewest(reducer);
  const [state, set] = useState(() => init ? init(initial) : initial);
  return [state, useCallback(action => set(was => held.current(was, action)), [])];
}

function useMemo(fn, deps) {
  const s = slot(() => ({ deps: null, v: undefined, first: true }));
  if (s.first || !sameDeps(s.deps, deps)) {
    s.v = fn();
    s.deps = deps;
    s.first = false;
  }
  return s.v;
}

function useCallback(fn, deps) {
  return useMemo(() => fn, deps);
}

// Runs after the widgets are in place, not during the render that asked for it.
// A returned function is the cleanup, run before the next call and once more
// when the component goes away.
function useEffect(fn, deps) {
  const inst = current;
  const s = slot(() => ({ deps: null, cleanup: null, first: true }));
  if (s.first || !sameDeps(s.deps, deps)) {
    inst.pending.push(s, fn, s.deps);   // the old deps, for forgetEffects()
    s.deps = deps;
    s.first = false;
  }
}

// An lv.timer owned by the component: stopped on unmount, restarted when the
// interval changes, and always calling the newest callback rather than the one
// that happened to be current when it started. Passing null for ms stops it.
function useInterval(fn, ms) {
  const held = useNewest(fn);
  useEffect(() => {
    if (ms === null || ms === undefined || ms === false) return undefined;
    const t = lv.timer(ms, () => held.current());
    return () => t.stop();
  }, [ms]);
}

function sameDeps(a, b) {
  if (!a || !b || a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (!Object.is(a[i], b[i])) return false;
  return true;
}

// ---------------------------------------------------------------- scheduling

const dirty = [];
const effectQueue = [];
let scheduled = false;

// The runaway guard. jsvm_pump() drains jobs until there are none, so state that
// never settles would otherwise spin there with the panel frozen. A round is
// the work between two quiet points (nothing dirty, no flush to come). These are
// kept per instance and start again with each round:
//
//   own    renders in a row for state the component set itself, or on a root,
//          render() and .update() calls from inside a render, ref or effect
//   fed    renders for state something else set
//   depth  how many mounts led to it, each by a component from the one before. It
//          is one more than that of the component that mounted it, or the same if
//          that was still being mounted itself. A tree that mounts a new copy of
//          itself per write never renders the same instance often, but this goes
//          up. Rendering again does not count, however many levels pass it on.
//          A root that is made from inside a render or an effect counts as mounted
//
// The limit on `depth` is lower, because the JavaScript stack bounds it too: this one
// has to be reached first, or the runaway is reported as a stack overflow each time it
// is rendered. It leaves room for three elements a copy at the depth the docs promise.
// The same number of render() and .update() calls fit inside each other.
//
// An outside write starts `own` again and gets twice the limit, because a
// component that a runaway keeps writing to renders as often as the runaway
// does, and more often if it works something out from each write. It has to
// outlast the runaway to show the last write and not be taken for the culprit.
//
// Renders passed down by a parent are not counted: the parent's own were. One that comes
// from state an ancestor set itself also starts `own` again, since it brings a new prop
// to settle on: where every level copies what it is given into state, the levels further
// down render more often. In a loop, whatever is highest up never has that happen.
const LIMIT = 50;
const NEST = 10;
let round = 0;
let acting = null;   // whose render, ref or effect is running, or the root
let working = null;  // the root that render or effect is of
let passing = false; // whether what flush() last rendered had set its state itself

function joinRound(inst) {
  if (inst.round === round) return;
  inst.round = round;
  inst.depth = inst.own = inst.fed = 0;
  inst.stopped = false;
}

// What a report calls a component, a tag, or the root, which is neither.
function nameOf(type) {
  return type ? "<" + (typeof type === "string" ? type : type.name || "anonymous") + ">" : "the root";
}

function invalidate(inst) {
  if (inst.gone) return;
  // Of several writes before one render, an outside one is what counts. The
  // writer is kept by name, so that this does not keep an unmounted one alive.
  if (!inst.dirty || acting !== inst) {
    inst.outside = acting !== inst;
    inst.by = acting && nameOf(acting.fn);
  }
  if (inst.dirty) return;
  // Each of these calls can run out of stack, so a flag is only set once what it stands
  // for is done, here and in schedule(). One that is set for a flush that is not coming,
  // or for an instance that is not in the list, would keep later writes from rendering.
  schedule();
  dirty.push(inst);
  inst.dirty = true;
}

function schedule() {
  if (scheduled) return;
  // A microtask, not lv.timer: the host drains QuickJS's job queue at the
  // bottom of loop(), so this runs after lv_timer_handler() has finished
  // dispatching and before the next frame. Nothing here is reachable from
  // inside an event callback, which is the whole safety argument.
  Promise.resolve().then(flush);
  scheduled = true;
}

function flush() {
  scheduled = false;
  while (dirty.length) {
    const inst = dirty.shift();
    if (!inst.dirty || inst.gone) continue;   // a parent may have patched it already
    inst.dirty = false;
    // Only this component is skipped, and only until the round ends. Whatever
    // else is queued still renders, and with this one out of it the loop ends.
    joinRound(inst);
    if (inst.stopped) continue;
    if (inst.outside) { inst.fed++; inst.own = 0; }
    else inst.own++;
    const nested = inst.depth >= NEST;
    if (nested || (inst.outside ? inst.fed / 2 : inst.own) > LIMIT) {
      inst.stopped = true;
      console.error("[ui] runaway render: " + nameOf(inst.fn) + " stopped after " +
                    (nested ? NEST + " components each mounted by the last" :
                     (inst.outside ? 2 * LIMIT : LIMIT) + " renders in a row") +
                    (inst.by ? ", its state set by " + inst.by : ""));
      continue;
    }
    passing = !inst.outside;
    const root = rootOf(inst);
    root.busy = true;
    root.over = false;
    root.from = 0;
    working = root;
    try {
      renderComponent(inst);
    } catch (e) {
      acting = null;
      console.error("[ui] " + nameOf(inst.fn) + " failed to render:", e);
    } finally {
      doneWith(root, false);
    }
  }
  leave(null);
  // An effect may have stored what the handler did not, and renders next.
  if (!scheduled) putBack();
}

// render() and .update() go between these two. Called from inside a render or an
// effect they are nested, and then the outermost work runs the effects: running
// them here would recurse once per call instead of looping. A call from a render does
// recurse, so `inside` counts those that are still going on.
let inside = 0;

function enter(root) {
  const outer = acting;
  joinRound(root);
  if (outer && (root.depth + ++root.own > LIMIT || inside > NEST))
    throw new Error("runaway render: " + nameOf(outer.fn) + " called render() or .update() after " +
                    (inside > NEST ? NEST + " inside each other" : LIMIT + " in a row"));
  inside++;
  acting = working = root;
  return outer;
}

function leave(outer) {
  acting = outer;
  working = outer && rootOf(outer);
  if (outer) { inside--; return; }
  inside = 0;
  try {
    runEffects();
  } finally {
    acting = null;
    if (!scheduled) round++;
  }
}

// Effects run once the widgets exist, so an effect can read .bounds() or hand a
// widget to something else. An effect or a cleanup can take its own component down.
// Then no later effect of it runs, and unmount() has been past, so what that effect
// returns is called here. A cleanup leaves its slot before it runs, or unmount() would
// find it there and run it again.
function runEffects() {
  while (effectQueue.length) {
    const inst = effectQueue.shift();
    const pending = inst.pending;
    inst.pending = [];
    inst.asked = 0;
    acting = inst;
    for (let i = 0; i < pending.length; i += 3) {
      const s = pending[i], old = s.cleanup;
      s.cleanup = null;
      if (old) safely(old, "effect cleanup");
      if (inst.gone) break;   // since it rendered, or by its last effect or this cleanup
      const r = safely(pending[i + 1], "effect");
      if (typeof r !== "function") continue;
      if (inst.gone) safely(r, "effect cleanup");
      else s.cleanup = r;
    }
  }
}

// A render that throws asks for nothing, and nor does one that an .update() from inside it
// has overtaken. Dropping its effects without putting the deps back would make the next
// render think they had already run. What a render that finished asked for stays, and that
// may be one from inside this one. The last goes first, because two renders inside each
// other can both have asked for the same effect.
function forgetEffects(inst) {
  const pending = inst.pending;
  while (pending.length > inst.asked) {
    const [s, , deps] = pending.splice(-3);
    s.deps = deps;
  }
}

// Never throws, which unmount() needs: a script can put a console.error of its own in
// place of the board's, and that one can.
function safely(fn, what) {
  try {
    return fn();
  } catch (e) {
    try { console.error("[ui] " + what + " threw:", e); } catch (e2) { /* no way to say so */ }
    return null;
  }
}

// ---------------------------------------------------------------- instances

// An instance is one node of the mounted tree. All three kinds carry `kids`, so
// the children diff has exactly one implementation:
//
//   host  a widget, plus whatever it contains
//   comp  a function component; kids is what it returned
//   frag  no widget of its own; the render root is one
//
// A `kids` entry can also be a vacancy(): a slot with nothing mounted in it.
//
// Mounting and patching recurse, on a stack that holds a few dozen levels, so what
// runs once a level is kept to two calls: mount() and mountHost() or
// renderComponent() on the way in, diffKids() and patch() or renderComponent() on an
// update. That is why the loop over the children is written out in each of them, and
// why whatever can be is a call of its own beside that path, where its variables are
// off the stack again before the next level. docs/ui-runtime.md has the depth that
// this buys, and firmware/host-test/tests/test_depth.cpp fails if it shrinks.
//
// A throw leaves no half-built instance behind. A mount that throws takes down
// what it had already made, and a diff that throws has every live child listed
// and in order, so the next render of the same component starts from a tree
// that matches the screen. The exception itself goes on up to flush() or to
// whoever called render(). Each child is listed as soon as it exists, so that
// unmounting its parent after a throw reaches it.
//
// Two fields decide where a child's widget goes:
//
//   box    the lv widget children attach to
//   owner  the instance that owns `box` — a host, or the root. comp instances
//          pass both through unchanged, which is why a component can render one
//          element or five without the parent knowing the difference.

// What runs on the way (a component's body, a function ref, a cleanup, the toString() of a
// prop) can call .update() or .unmount() on the tree that is being rendered. That one has
// the last word: it was asked for later, and it goes through the whole tree. So it leaves
// `over` set on the root, which each new piece of work clears as it starts, and the work it
// was called from checks that after each such call and writes nothing more of its own. It
// only finds its way out, where diffKids() takes down what it was in the middle of mounting,
// which no other work can find but for its refs (see letGo()), and has putInOrder() see to
// what that was in the way of.

// The instances that are being mounted, each inside the one before. No parent lists them
// yet. An entry is added and taken off without a call, which could run out of stack.
const making = [];

// The stack can run out at any call, and one that runs out in the middle of taking a
// tree down would leave part of it on the screen. So a mount, a diff and the handle's
// .unmount() first go as deep as taking down needs, which throws while there is nothing
// to undo.
const ROOM = 10;
function room(n = ROOM) { if (n) room(n - 1); }

function mount(vnode, box, owner) {
  room();
  if (isText(vnode)) {
    // A bare string where a widget belongs gets one, so <obj>hi</obj> renders.
    const inst = mountHost(h("label", { text: String(vnode) }), box, owner);
    inst.autoLabel = true;
    return inst;
  }
  if (typeof vnode.type === "function") {
    const inst = { kind: "comp", vnode, fn: vnode.type, key: vnode.key, hooks: [],
                   pending: [], asked: 0, kids: [], repeats: false, box, owner, dirty: false,
                   mounted: false, gone: false, round: -1 };
    making[making.length] = inst;
    try {
      renderComponent(inst);
    } catch (e) {
      making.length--;
      unmount(inst);
      throw e;
    }
    making.length--;
    return inst;
  }
  return mountHost(vnode, box, owner);
}

// What the maker is given. A function of its own to keep its variables out of
// mountHost()'s stack frame, of which there is one for every level of nesting.
// Converting `options` is left to mountHost(), where it runs one call less deep.
function createProps(inst, props, text) {
  const create = { __proto__: null }, tag = inst.tag;
  let given = 0;
  for (const k in props) {
    if (props[k] !== PLAIN[k]) given++;
    const out = NOT_IN_CREATE[k];
    if (out) {
      if (out !== true) inst.unbound = true;
      continue;
    }
    if (has(props, k)) create[k] = props[k];
  }
  inst.given = given;
  if (INPUT[tag]) {
    inst.unbound = true;   // it may be controlled
    if (create.value == null) create.value = props.defaultValue;
  }
  if (text !== null) create.text = text;
  else if (PLACEHOLDER[tag]) create.text = "";
  if (!noText(props.placeholder)) create.placeholder = String(props.placeholder);
  return create;
}

function mountHost(vnode, box, owner) {
  const props = vnode.props;
  const inst = { kind: "host", vnode, key: vnode.key, tag: vnode.type, box, owner,
                 kids: [], repeats: false, handlers: {}, bound: {}, unbound: false, given: -1,
                 ref: null, autoLabel: false, touched: false, gone: true };   // until it has a widget

  making[making.length] = inst;
  try {
    const text = textOf(vnode);
    const create = createProps(inst, props, text);
    if (create.options) create.options = rowsOf(create.options);
    make(inst, create);
    if (!working.over) {
      if (inst.unbound) bindEvents(inst, props);
      if (props.ref) moveRef(inst, props.ref);
    }

    // A widget with text has no child widgets: see textOf().
    if (text === null) {
      inst.repeats = checkKeys(vnode.kids, inst);
      for (const k of vnode.kids) if (!working.over) inst.kids.push(mount(k, inst.w, inst));
    }
  } catch (e) {
    making.length--;
    unmount(inst);
    throw e;
  }
  making.length--;
  return inst;
}

// Gives a host instance its widget, or none if the render has been gone over.
function make(inst, create) {
  const { tag, owner } = inst, holder = PARENT_MADE[tag];
  if (holder && owner.tag !== holder)
    throw new Error("<" + tag + "> must be a direct child of <" + holder + ">");
  if (!holder && HOST_TAGS.indexOf(tag) < 0) throw new Error("unknown element <" + tag + ">");
  untilOver(() => {
    if (!holder) {
      inst.w = lv[tag](inst.box, guard(create));
      inst.gone = false;
      return;
    }
    // The parent applies one prop as it creates the widget; the rest goes on below.
    if (tag === "row") {
      inst.w = "text" in create ? owner.w.add(create.text) : owner.w.add();
      delete create.text;
    } else {
      create.name = tabName(create);
      if (working.over) return;
      inst.w = owner.w.addTab(create.name);
      delete create.name;
    }
    inst.gone = false;
    // A copy, since an app can have replaced Object.keys() and kept what that was given.
    if (Object.keys(create).length) inst.w.set(guard({ __proto__: null, ...create }));
  });
}

// The C layer converts every prop before it writes any or makes the widget, and what is an
// object by its toString() or valueOf(), or by its entries. One of those that calls .update()
// would have the props of this render written over those of that one, all in the same call. So
// each object is sent as one that is read the same way and then throws OVER if that is what
// it did, upon which the C layer writes nothing. That goes for its entries too, and for an
// array and a function, which are objects like any other here.
//
// Only the C layer may have what is sent, or the app could convert it later and be thrown the
// OVER of another render. So a getter in the app's object is called on that object itself, and
// so is one that the app has put on Array.prototype. The C layer asks the props for every key
// it knows, so what holds them has no prototype, where it could come to such a getter as well.
// Nor may a builtin have it, which an app can replace, and to QuickJS a template literal is a
// call of String.prototype.concat().
//
// guard() takes an object that the runtime has made for this one call, without a prototype,
// and puts what is sent in the place of each object in it. So it copies nothing, and runs
// nothing of the app's, not even a getter on Object.prototype that for...in would come to.
const OVER = {};

function guard(props) {
  for (const k in props) {
    const v = props[k];
    if (typeof v === "object" || typeof v === "function") props[k] = guarded(v);
  }
  return props;
}

function guarded(v) {
  if (v === null || (typeof v !== "object" && typeof v !== "function")) return v;
  const sent = to => {
    if (working && working.over) throw OVER;   // the fake lv keeps some that the board drops
    return to;
  };
  return new Proxy({}, { get: (_, k) => k === Symbol.toPrimitive ?
    hint => sent(hint === "string" ? String(v) : +v) : sent(guarded(v[k])) });
}

function untilOver(write) {
  if (working.over) return;   // what comes before a write can convert as well
  try {
    write();
  } catch (e) {
    if (e !== OVER) throw e;
  }
}

// A component's own render: call it, then reconcile what it returned against
// what it returned last time. Everything below that is the ordinary children
// diff, so a component rendering one element and one rendering three are the
// same case.
function renderComponent(inst) {
  const outer = acting;
  joinRound(inst);
  if (!inst.mounted) inst.depth = outer.depth + (outer.mounted ? 1 : 0);
  acting = inst;
  try {
    const prevInst = current, prevHook = hookAt;
    current = inst;
    hookAt = 0;
    let out;
    try {
      out = inst.fn(inst.vnode.props);
    } finally {
      current = prevInst;
      hookAt = prevHook;
    }
    const kids = flatten(out);
    if (working.over) {
      forgetEffects(inst);
    } else if (inst.mounted) {
      diffKids(inst, kids);
    } else {
      inst.repeats = checkKeys(kids, inst);
      for (const k of kids) if (!working.over) inst.kids.push(mount(k, inst.box, inst.owner));
      inst.mounted = true;
    }
  } catch (e) {
    forgetEffects(inst);
    throw e;
  }
  inst.asked = inst.pending.length;
  acting = outer;   // after a throw, flush() or leave() does this
  if (inst.pending.length) effectQueue.push(inst);
}

// Never throws, whatever the app's cleanups and refs do and even if the app has
// already deleted the widget: a diff relies on getting to the end of what it is
// removing, and a failed mount on reporting its own exception. For that it must not
// run out of stack either, so it keeps a list instead of recursing: a tree that grew
// one level at a time can be deeper than anything that walks it in one go.
//
// `going` holds an instance, whether its children have been seen to, and whether to leave
// its widget alone. `bare` says that for all of them: the caller is about to clear them
// away in one go, or they are gone already. What is inside a widget goes with that one,
// and is left alone too, a tree of its own included: if the app has emptied the widget
// itself, a handle from in there can have come to stand for one that was made since.
//
// All that is being taken down is in the one list, for letGo() to find, and each unmount()
// sees to its own part, at the end.
const going = [];
function unmount(top, bare) {
  const from = going.length;
  going.push(top, false, bare);
  while (going.length > from) {
    const leave = going.pop(), left = going.pop(), inst = going.pop();
    if (left) {
      if (inst.kind === "frag") {
        roots.delete(inst.at);
        continue;
      }
      moveRef(inst, null);
      // Deleting the widget fires LV_EVENT_DELETE, which is what releases the
      // event trampolines the C layer holds for it and for its child widgets. That ref
      // may have taken down what the widget is in, and the widget with it.
      if (!leave && !(inst.owner.gone && inst.owner.kind === "host")) safely(() => inst.w.delete(), "widget delete");
      continue;
    }
    if (inst.gone) continue;
    inst.gone = true;
    if (inst.kind === "host") {
      going.push(inst, true, leave);
      const inner = roots.get(inst.w);
      if (inner && !inner.busy) going.push(inner, false, true);   // or else unmountLost() has it
    } else if (inst.kind === "frag") {
      inst.busy = true;
      going.push(inst, true, leave);
    }
    for (let i = inst.kids.length - 1; i >= 0; i--) going.push(inst.kids[i], false, leave || inst.kind === "host");
    if (inst.kind === "comp") {   // with its children in the list
      for (const s of inst.hooks) {
        if (s && s.cleanup) { safely(s.cleanup, "effect cleanup"); s.cleanup = null; }
      }
    }
  }
  if (!bare) unmountLost();
}

// inst.ref is the ref that was last given this widget, and so the one to clear. It lets go
// before it is called, because a function ref can take the widget down, which would clear it
// again, or render its element with another ref, which then stays. Either can also have
// updated the tree, and then this one's ref may be with another widget.
function moveRef(inst, ref) {
  const old = inst.ref;
  if (old === ref) return;
  inst.ref = null;
  clearRef(old, inst.w);
  if (!ref) return;   // unmount() has no stack to spare for the rest
  letGo(ref, rootOf(inst));
  if (inst.gone || working.over || inst.ref !== null || inst.vnode.props.ref !== ref) return;
  inst.ref = ref;
  setRef(ref, inst.w);
}

// A function ref that `root` is about to give to a widget can still be with one that is on
// its way out, if this render was called from inside another or from inside a takedown: one
// that `going` has, or one that the render before was in the middle of mounting. It would be
// called with null for that one afterwards, so that is done now.
function letGo(ref, root) {
  if (!root.from && !going.length) return;   // as for most refs, which then cost no arrays
  const todo = making.slice(0, root.from).filter(inst => rootOf(inst) === root);
  for (let i = 0; i < going.length; i += 3) todo.push(going[i]);
  while (todo.length) {
    const at = todo.pop(), inner = roots.get(at.w);
    if (at.ref === ref) {
      at.ref = null;
      clearRef(ref, at.w);
    }
    if (inner) todo.push(inner);
    todo.push(...at.kids);
  }
}

function setRef(ref, value) {
  if (!ref) return;
  if (typeof ref === "function") safely(() => ref(value), "ref");
  else ref.current = value;
}

// An object ref is cleared only while it still points at the widget letting go
// of it, so one that has already been passed to another widget keeps it. A
// function ref cannot be asked what it holds and is always told.
function clearRef(ref, w) {
  if (!ref) return;
  if (typeof ref === "function") safely(() => ref(null), "ref");
  else if (ref.current === w) ref.current = null;
}

// ---------------------------------------------------------------- events

// One trampoline per widget per event, registered at most once and never
// removed. It reads the handler back through the instance at dispatch time, so
// a fresh arrow function every render costs nothing and there is no need for an
// .off() binding: the C layer goes on holding the same closure for the widget's
// life, and releases it with the widget. A controlled input has one for "change"
// without a handler too, because it has to be put back all the same.
//
// inst.unbound says that there is something to do here, and does so until all of it is done:
// .on() can throw, and then the next render has to try again even with the same handlers.
function bindEvents(inst, props) {
  for (let i = 0; i < EVENT_PROPS.length; i++) {
    const prop = EVENT_PROPS[i], name = EVENTS[prop];
    if (typeof props[prop] === "function") inst.handlers[prop] = props[prop];
    else if (name !== "change" || !controlled(inst)) continue;
    if (inst.bound[prop]) continue;
    inst.w.on(name, name === "change" ? (w, x, y) => changed(inst, w, x, y) : (w, x, y) => {
      const fn = inst.handlers[prop];
      if (fn) fn({ target: w, type: name, x, y });
    });
    inst.bound[prop] = true;
  }
  inst.unbound = false;
}

// A person changed the widget. If the handler asked for no render, a controlled one
// is put back before LVGL draws it. Otherwise flush() does it, after the render, so
// that text the handler stored is not written over and then written again.
function changed(inst, w, x, y) {
  inst.touched = true;
  touched.push(inst);
  try {
    const fn = inst.handlers.onChange;
    if (fn) fn({ target: w, type: "change", x, y, value: w.value() });
  } finally {
    if (!scheduled) putBack();
  }
}

// ---------------------------------------------------------------- controlled inputs

// The widgets a person has changed and putBack() has yet to look at. One whose
// `touched` is false again has been seen to by diffProps().
const touched = [];

function controlled(inst) { return INPUT[inst.tag] && inst.vnode.props.value != null; }

// Writes nothing to a widget that already shows its prop, because a write is not
// free: a textarea's cursor jumps to the end, and a roller stops turning.
function putBack() {
  while (touched.length) {
    const inst = touched.pop();
    if (inst.touched && !inst.gone) showProp(inst);
  }
}

function showProp(inst) {
  if (!controlled(inst)) return;
  const { vnode, w } = inst;
  try {
    const at = w.value(), v = like(at, vnode.props.value);
    if (inst.vnode === vnode && !inst.gone && !same(at, v)) w.value(v);   // or v has rendered it anew
  } catch (e) {   // the app deleted the widget itself
    console.error("[ui] <" + inst.tag + "> could not be put back:", e);
  }
}

// Is this the widget's value? The prop is converted the way the C layer would, so
// that value={5} on a textarea is the text "5".
function shows(w, v) {
  const at = w.value();
  return same(at, like(at, v));
}
function like(at, v) { return typeof at === "number" ? +v : typeof at === "boolean" ? !!v : `${v}`; }
function same(at, v) { return at === (typeof at === "number" ? v | 0 : v); }

// For a handler that is only a new function, which is the usual case, this is all.
function updateEvents(inst, props) {
  let bound = !controlled(inst) || inst.bound.onChange;
  for (let i = 0; i < EVENT_PROPS.length; i++) {
    const prop = EVENT_PROPS[i], fn = props[prop];
    if (typeof fn === "function") {
      inst.handlers[prop] = fn;
      if (!inst.bound[prop]) bound = false;
    } else inst.handlers[prop] = null;
  }
  if (bound) inst.unbound = false;
  else bindEvents(inst, props);
}

// ---------------------------------------------------------------- diffing

// A host widget has either text or child widgets, never both. This is the text,
// or null when its children are to be mounted: the tag takes no text, or the
// `text` prop is none and the children are not all text. A prop that is text wins
// over any children, and one element among them makes the strings label widgets too. A row
// with nothing in it has an empty text, which keeps it as high as a line.
function textOf(vnode) {
  if (!TEXT_PROP[vnode.type]) return null;
  const given = vnode.props.text;
  if (typeof given === "string") return given;
  if (!noText(given)) return String(given);
  if (!vnode.kids.length) return vnode.type === "row" ? "" : null;
  if (!vnode.kids.every(isText)) return null;
  return vnode.kids.join("");
}

// What a prop in RESET comes to on a tag when `props` does not have it. Without a `flex`
// a `flexAlign` lays out in a row, because the C layer turns flex on for it.
function madeWith(k, tag, props) {
  if (k === "flex") return MADE_FLEX[tag] || (has(props, "flexAlign") ? "row" : RESET.flex);
  if (k === "align") return MADE_ALIGN[tag] || RESET.align;
  return MADE_WITHOUT[k] && MADE_WITHOUT[k][tag] ? false : RESET[k];
}

// The names of an element's props, those it inherits included, but not what an app has put on
// Object.prototype, which is the same for every element. On the board Object.keys() and a loop
// over the list take less time than a for...in, which only an element that inherits is left to.
function namesOf(props) {
  if (props.__proto__ === PLAIN) return ownNames(props);
  const names = [];
  for (const k in props) names.push(k);
  return names;
}

// Only props that actually changed reach .set(). This is the difference between
// a re-render and a rebuild: a label whose colour and size are written on every
// render still costs one lv_label_set_text and nothing else.
//
// Most props of most widgets are the same as in the last render, so the first loop asks
// that before anything else. A function is not taken for the same by that: a handler is
// compared with the one the widget has, and updateEvents() only runs for one that differs.
//
// The second loop is for what the last render gave and this one does not. inst.given is how
// many props that one gave, and the first loop finds how many of those there still are, so
// the second only runs if some are missing. A prop counts unless its value is what any object
// has under that name, because that is what reading one that was not given comes to. A prop that
// the app has put into that element since is not in the count, and so can hide one that went. To
// count them again each time would make a render that changes nothing take a fifth longer.
//
// patchProps is null for as long as there is nothing to write.
//
// `text` is that of the new vnode. Once the widget has the props, the new vnode is the one
// that the instance shows. A .set() that throws is sent again by the next render that way,
// instead of being taken for done.
function diffProps(inst, newVnode, text) {
  const oldVnode = inst.vnode, oldProps = oldVnode.props, newProps = newVnode.props;
  let patchProps = null, given = 0, added = 0, lost = false;

  if (oldProps === newProps) inst.unbound = true;   // the app may have put another handler in it
  const names = namesOf(newProps);
  for (let i = 0; i < names.length; i++) {
    const k = names[i], v = newProps[k], was = oldProps[k];
    if (v !== PLAIN[k]) given++;
    if (v === was && typeof v !== "function") continue;
    if (was === PLAIN[k] && v !== was) added++;
    if (EVENTS[k]) {
      if (inst.handlers[k] !== v) inst.unbound = true;
      continue;
    }
    if (NOT_A_PROP[k] || CREATE_ONLY[k] || AS_TEXT[k]) continue;
    if (!has(newProps, k)) { lost = true; continue; }
    if (eq(v, was)) continue;
    if (k === "value" && INPUT[inst.tag]) {
      inst.touched = false;
      if (!inst.bound.onChange) inst.unbound = true;   // it may not have been controlled
      if (shows(inst.w, v)) continue;   // the usual case: a person put it there
    }
    (patchProps ||= { __proto__: null })[k] = v;
  }
  if (lost || given - added !== inst.given) {
    for (const k in oldProps) {
      if (EVENTS[k]) inst.unbound = true;
      if (NOT_A_PROP[k] || EVENTS[k] || CREATE_ONLY[k]) continue;
      if (has(newProps, k) || !has(oldProps, k) || !(k in RESET)) continue;
      (patchProps ||= { __proto__: null })[k] = madeWith(k, inst.tag, newProps);
    }
  }
  if (working.over) return;   // the widget may be gone
  if (patchProps) {
    // It does not turn flex on for a widget that was told "none", as the loop above may have,
    // and does for any other, which one that goes back to "start" is not to leave on.
    if (patchProps.flexAlign != null && !has(newProps, "flex")) patchProps.flex = madeWith("flex", inst.tag, newProps);

    if (patchProps.options) patchProps.options = rowsOf(patchProps.options);

    // A picker given only new options looks for the option it has selected, which may
    // have moved to another row. The prop names a row, so it goes along and decides.
    // A new range goes with the value for a like reason: the last one may have cut it.
    if ((patchProps.options != null || patchProps.range != null) && newProps.value != null)
      patchProps.value = newProps.value;
    // So may the last maxLength, which with oneLine takes the line breaks out too, but writing
    // a text the field has would move its cursor.
    if ((patchProps.maxLength != null || patchProps.oneLine != null) && newProps.value != null &&
        !shows(inst.w, newProps.value))
      patchProps.value = newProps.value;
  }

  // What is added from here on are strings that the runtime has made.
  const fromApp = patchProps !== null;
  const oldText = textOf(oldVnode);
  // The label of a row that had a text would take the room its children are to have.
  const bare = inst.tag === "row" && text === null && oldText !== null;
  if (text !== oldText) (patchProps ||= { __proto__: null }).text = text || "";
  if (newProps.placeholder !== oldProps.placeholder && hintOf(newProps) !== hintOf(oldProps)) {
    (patchProps ||= { __proto__: null }).placeholder = hintOf(newProps) || "";
  }

  if (patchProps) untilOver(() => inst.w.set(fromApp ? guard(patchProps) : patchProps));
  if (bare) untilOver(() => inst.w.clean());
  if (working.over) return;   // by the conversion of a prop
  inst.vnode = newVnode;
  inst.given = given;
}

// Shallow, with one level for arrays: range={[0, 100]} and divs={[3, 5]} are a
// fresh array on every render and would otherwise rewrite the widget each time.
function eq(a, b) {
  if (Object.is(a, b)) return true;
  if (Array.isArray(a) && Array.isArray(b)) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (!Object.is(a[i], b[i])) return false;
    return true;
  }
  return false;
}

// Can this instance be updated in place, or does it have to be replaced? matchKids() has
// seen to it that the two have the same key, or none.
function compatible(inst, vnode) {
  if (isText(vnode)) return inst.kind === "host" && inst.autoLabel;
  if (typeof vnode.type === "function") return inst.kind === "comp" && inst.fn === vnode.type;
  if (inst.kind !== "host" || inst.tag !== vnode.type || inst.autoLabel) return false;
  if (FIXED_ORDER[vnode.type]) return onlyAppends(inst.kids, vnode.kids);
  if (inst.tag === "tab") return tabName(inst.vnode.props) === tabName(vnode.props);
  return true;
}

// Do the children that stay keep their order, with everything new after them? What a
// component among them renders is not looked into.
function onlyAppends(old, newKids) {
  let at = -1;
  for (const inst of matchKids(old, newKids)) {
    const was = inst.gone ? old.length : old.indexOf(inst);
    if (was < at) return false;
    at = was;
  }
  return true;
}

// A component is patched by renderComponent(), straight from diffKids().
function patch(inst, vnode) {
  if (isText(vnode)) vnode = h("label", { text: String(vnode) });

  // Child widgets go before the text is set, because the C layer writes a
  // button's text into the first label it finds inside. The other way round the
  // text is cleared first, for the same reason.
  const text = textOf(vnode);
  if (text !== null && inst.kids.length) diffKids(inst, []);
  if (working.over) return;   // by a cleanup in there

  diffProps(inst, vnode, text);
  if (working.over) return;
  if (inst.unbound) updateEvents(inst, vnode.props);
  if (inst.ref || vnode.props.ref) moveRef(inst, vnode.props.ref);
  if (text === null && (vnode.kids.length || inst.kids.length) && !working.over) diffKids(inst, vnode.kids);
}

// The children diff. Two modes, chosen by whether anything carries a key:
//
//   positional  index i is matched against index i. Nothing ever moves, so a
//               list that grows or shrinks at the end costs nothing.
//   keyed       matched by key, and a surviving widget is moved rather than
//               rebuilt — the case where an insert at the front would otherwise
//               rewrite every row behind it.
//
// They differ only in how old children are matched to new ones. Every match is
// settled before anything is touched, then what is going away goes, then the
// rest is patched or mounted. A ref passed from a removed child to its
// replacement is therefore cleared before it is set.
//
// It ends as soon as the render is over. The owner may be gone by then, or have other
// children, and unmount() would not find what was mounted from there on.
function diffKids(ownerInst, newKids) {
  // The list itself if nothing in it changes, which is how the rest here knows that.
  let next = sameKids(ownerInst, newKids) ? ownerInst.kids : null;
  const repeats = !next && checkKeys(newKids, ownerInst);
  if (working.over) return;
  const box = ownerInst.kind === "host" ? ownerInst.w : ownerInst.box;
  const owner = ownerInst.kind === "host" ? ownerInst : ownerInst.owner;
  if (!next) next = matchKids(ownerInst.kids, newKids);
  if (working.over) return;   // by the name of a <tab>

  // Whatever is created, removed or moved lands somewhere other than where the
  // tree says it belongs, so the widgets need putting back into declaration
  // order. Filling a slot counts, be it a vacancy or that of a child that is gone.
  // Losing children off the end does not: the rest are already in order.
  const structural = next !== ownerInst.kids && next.some((k, i) => k.gone || k !== ownerInst.kids[i]);

  room();
  try {
    if (next !== ownerInst.kids) for (const o of ownerInst.kids) {
      if (next.indexOf(o) < 0) unmount(o);
      if (working.over) return;
    }

    // The owner lists exactly what is alive from here on, one slot at a time: a
    // component patched below may reorder this owner's widgets from its own diff,
    // and a throw below ends the diff wherever it has got to.
    ownerInst.kids = next;
    ownerInst.repeats = repeats;
    for (let i = 0; i < next.length && !working.over; i++) {
      const inst = next[i];
      if (inst.gone) {
        next[i] = mount(newKids[i], box, owner);
        if (working.over) unmount(next[i]);
      } else if (inst.kind === "comp") {
        inst.vnode = newKids[i];
        inst.dirty = false;
        if (passing) inst.own = 0;
        renderComponent(inst);
      } else patch(inst, newKids[i]);
    }
  } finally {
    if ((structural || working.over) && owner && !owner.gone) putInOrder(owner);
  }
}

// Whether each new child goes on in the instance that is in its place, which is the usual case
// and spares matchKids(). They have the types and the keys that the last ones had, so if no two
// of those shared a key, none of these do, and checkKeys() has nothing to find. What a <tab> or
// a <tabview> goes on in takes more than that, and can run code of the app's: see compatible().
function sameKids(ownerInst, newKids) {
  const old = ownerInst.kids;
  if (ownerInst.repeats || old.length !== newKids.length) return false;
  for (let i = 0; i < newKids.length; i++) {
    const o = old[i], v = newKids[i];
    if (o.gone) return false;
    if (o.autoLabel) {
      if (!isText(v)) return false;
    } else if (o.key !== v.key) {
      return false;
    } else if (o.kind === "comp" ? o.fn !== v.type : o.tag !== v.type || ASKED[o.tag]) {
      return false;
    }
  }
  return true;
}

// The instance that each new child is to go on in, or a vacancy where it needs one of
// its own. Children of one type that share a key are matched in order among themselves, so
// that as long as there are as many of them each keeps its widget and its state.
function matchKids(old, newKids) {
  const keyed = old.some(i => i.key !== null) ||
                newKids.some(v => !isText(v) && v.key !== null);

  const next = [];

  if (!keyed) {
    for (let i = 0; i < newKids.length; i++) {
      const o = old[i];
      next.push(o && compatible(o, newKids[i]) ? o : vacancy(null));
    }
  } else {
    // Keyed by type first, then by key, rather than by one composite string.
    // A component's type is the function itself: concatenating that would
    // stringify its entire source on every diff, and would collide two
    // components that happen to be written identically.
    const pool = new Map();
    for (const o of old) {
      if (o.key === null) continue;
      const type = tagOf(o);
      let byKey = pool.get(type);
      if (!byKey) pool.set(type, byKey = new Map());
      const same = byKey.get(o.key);
      if (same) same.push(o); else byKey.set(o.key, [o]);
    }
    let unkeyedAt = 0;
    for (const v of newKids) {
      const key = isText(v) ? null : v.key;
      let o = null;
      if (key !== null) {
        const byKey = pool.get(typeOf(v)), same = byKey && byKey.get(key);
        o = (same && same.shift()) || null;
      } else {
        // Unkeyed children mixed in with keyed ones still match positionally,
        // against the unkeyed olds in order.
        while (unkeyedAt < old.length && old[unkeyedAt].key !== null) unkeyedAt++;
        o = old[unkeyedAt] || null;
        unkeyedAt++;
      }
      next.push(o && compatible(o, v) ? o : vacancy(key));
    }
  }

  return next;
}

// Reports each key that siblings of one type share, once for each parent and render. What
// becomes of them is in matchKids(). A console.error of the app's own can call .update(),
// so it is one of the calls after which `over` counts. Returns whether there was one, which
// sameKids() goes by once these are the children.
function checkKeys(kids, inst) {
  let seen = null, repeats = false;
  for (const v of kids) {
    if (v.key == null) continue;   // text has none either
    if (!seen) seen = new Map();
    let keys = seen.get(v.type);
    if (!keys) seen.set(v.type, keys = new Map());
    const before = keys.get(v.key) || 0;
    keys.set(v.key, before + 1);
    if (before) repeats = true;
    if (before === 1)
      console.error("[ui] " + nameOf(tagOf(inst)) + " has more than one " + nameOf(v.type) + " with the key \"" + v.key + "\"");
  }
  return repeats;
}

// A slot with nothing mounted in it, either because its child is still to be
// mounted or because that mount threw. It is not compatible with anything, so
// the next render mounts there, and it keeps the slot's place and key so that
// the siblings after it still match their own.
function vacancy(key) { return { kind: "vacant", key, kids: [], gone: true }; }

function tagOf(inst) { return inst.kind === "comp" ? inst.fn : inst.tag; }
function typeOf(vnode) { return isText(vnode) ? "label" : vnode.type; }

// Where LVGL owns the order, `value` is a place in it, and names another child now.
//
// When this render has been gone over, what it took down or mounted last was still in the
// owner until just now, and in the way of the render that did. That one's `value` was a
// place among those too, and the text of a button is in the first label inside it, which
// may have been one of them. An owner that has a text only gets here in that case, so its
// text is not written through untilOver(), which writes nothing once a render has been gone
// over. It needs no guard() either, because textOf() has made a string of it.
function putInOrder(owner) {
  if (FIXED_ORDER[owner.tag]) return showProp(owner);
  reorder(owner);
  const { vnode } = owner, text = owner === working ? null : textOf(vnode);
  if (text === null || owner.gone || owner.vnode !== vnode) return;   // textOf() can render
  owner.w.set({ text });
}

// Walk the widgets this container holds, in tree order, and give each the index
// it should have. Cheap at the widget counts a 172x320 panel holds, and it is
// what makes a keyed reorder a move instead of a rebuild.
//
// It assumes every child of the owner's box came from this tree, which render()
// arranges by emptying the root before it mounts anything.
function reorder(owner) {
  const widgets = collect(owner);
  for (let i = 0; i < widgets.length; i++) {
    if (widgets[i].index() !== i) widgets[i].index(i);
  }
}

// The widgets in the owner's own box: a component's are, and what is inside another
// widget is not. Keeps a list for the reason unmount() does.
function collect(owner) {
  const out = [], todo = [];
  for (let at = owner; at; at = todo.pop()) {
    if (at.gone) continue;
    if (at !== owner && at.kind === "host") {
      out.push(at.w);
    } else {
      for (let i = at.kids.length - 1; i >= 0; i--) todo.push(at.kids[i]);
    }
  }
  return out;
}

// ---------------------------------------------------------------- roots

// The root that is up in each widget something was rendered into, by its handle. A
// maker's handle is the only one its widget ever has, but lv.screen() returns a new one
// each time, so the screen's root is under null.
//
// An entry goes when its root is unmounted, by its handle, by the next render() there or
// because the widget goes. Until then it stays, whether or not the app kept the handle.
const roots = new Map();

function rootOf(inst) {
  let at = inst.owner;
  while (at.owner !== at) at = at.owner;
  return at;
}

// Makes `root` the one in its box, in place of whatever was there. The old tree goes
// first, while its widgets are still there for its cleanups to read, and the box is
// cleared in one go, because after an app has deleted some of them itself a handle can
// come to stand for a widget that was made since.
//
// A tree that is part way through a render, or through being taken down, goes on using
// its widgets afterwards, so it cannot be replaced from inside that. Everything is on
// the screen, so there it is any tree.
function takeOver(root) {
  room();
  const box = root.box;
  const at = box.index() < 0 ? null : box;
  for (const r of roots.values()) {
    if (r.busy && (at === null || r.at === at))
      throw new Error("render() cannot replace a tree that is being rendered or taken down: " +
                      "call it from an effect or an event handler");
  }
  const old = roots.get(at);
  if (old) unmount(old, true);
  root.at = at;
  root.busy = true;
  roots.set(at, root);
  box.clean();
  unmountLost();
}

// A root can be in a widget that the app made itself, inside one that goes. Nothing here
// leads from the one to the other, so this asks each root whether its box is still there.
// It is asked as soon as the widgets are gone, because a new one can get the address of a
// box, which then seems to be there. That is before the runtime makes any, but not before
// the cleanups that unmount() has yet to run, and one that makes a widget can hide a box.
// A TypeError is the answer that it is gone, and any other says nothing about it.
function unmountLost() {
  for (const root of roots.values()) {
    try {
      root.box.index();
    } catch (e) {
      if (!(e instanceof TypeError)) continue;
      if (root.busy) root.lost = true;
      else unmount(root, true);
    }
  }
}

// Ends a piece of work on a tree, which was busy already if `was`. A tree that loses its
// box part way through is only marked as lost, because what a first render has under way is
// not listed yet, and unmount() would not find it. All of it goes here, what was mounted
// since included, before any effect of that has run.
function doneWith(root, was) {
  root.busy = was;
  if (root.lost) unmount(root, true);
}

// ---------------------------------------------------------------- entry point

// render(tree, parent?) — mount a tree and keep it up to date.
//
// The parent becomes the runtime's: the tree an earlier render() put there is
// unmounted and the parent is emptied, because ordering assumes every child under
// it came from this tree. Returns a handle with .update() for a tree that is
// redrawn from outside (a plain script driving it without components) and
// .unmount(), which apps rarely need since a reload destroys the VM anyway. Both
// do nothing once another tree has the parent, or the tree went with its parent.
function render(tree, parent) {
  const box = parent || lv.screen();
  const root = { kind: "frag", key: null, vnode: null, kids: [], repeats: false, box, owner: null,
                 gone: false, round, depth: acting ? acting.depth : 0, own: 0, fed: 0, mounted: !!acting,
                 at: undefined, busy: false, over: false, from: 0, leaving: false, lost: false };
  root.owner = root;   // the root owns its own box, so reorder() has a start point
  const outer = enter(root);
  try {
    takeOver(root);
    const kids = flatten(tree);
    // Nothing here or in the loop looks at `over`, as every other place does after a call into
    // the app: only the handle's .update() and .unmount() set it, and there is no handle yet.
    root.repeats = checkKeys(kids, root);
    for (const k of kids) root.kids.push(mount(k, box, root));
    reorder(root);
  } catch (e) {
    unmount(root, root.lost);
    throw e;
  } finally {
    doneWith(root, false);
    leave(outer);
  }
  const replaced = () => root.gone || (roots.has(root.at) && roots.get(root.at) !== root);
  return {
    // A child that did render gets its effects even if a later one throws. After an
    // .unmount() this mounts the tree again. From a cleanup or a ref that an .unmount() is
    // calling it does nothing, because that one takes down only what was there at its start.
    update(next) {
      if (replaced() || root.leaving) return;
      const outer = enter(root), was = root.busy;
      root.busy = true;
      root.over = false;
      root.from = making.length;
      roots.set(root.at, root);
      try { diffKids(root, flatten(next)); } finally { root.over = true; doneWith(root, was); leave(outer); }
    },
    // From inside a render of this tree, that render has yet to find its way out, so the
    // root keeps its parent and its list of children.
    unmount() {
      if (replaced()) return;
      room();
      const was = root.busy, leaving = root.leaving;
      root.busy = root.leaving = true;
      for (const k of root.kids) unmount(k);
      root.busy = was;
      root.over = true;
      root.leaving = leaving;
      if (was) return;
      root.kids = [];
      roots.delete(root.at);
    },
  };
}

// Leaving the app unmounts its trees, so that a cleanup can store what has yet to be
// stored. The widgets are left for the firmware, which deletes them next. This is
// registered before the app can register anything, and the first one in is the last to
// run, so the app's own handlers still find the trees up. The list is copied, because a
// cleanup can render another tree.
if (typeof sys === "object" && sys.onExit) sys.onExit(() => {
  for (const root of [...roots.values()]) unmount(root, true);
});

// The public surface, and the last statement in the file for a reason:
// tools/build-app.mjs wraps everything above in a function and returns this, so
// an app gets these ten names and none of the internals. Running the file as
// it stands (the host tests do) just leaves UI defined.
const UI = { h, Fragment, render, useState, useReducer, useEffect, useRef, useMemo, useCallback,
             useInterval };
