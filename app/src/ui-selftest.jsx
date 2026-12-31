// ui-selftest.jsx — the component runtime, checked on the panel.
//
// @out app/ui-selftest.js
//
// Built outside app/apps/ on purpose: the launcher lists everything in there,
// and a test is not one of the board's apps. Same reason app/selftest.js sits
// where it does.
//
//   node tools/build-app.mjs ui-selftest
//   .\push.ps1 app\ui-selftest.js -Dest /app.js -Until 'UISELFTEST \d+ passed'
//
// tools/test-ui.mjs covers the same ground against a fake `lv` and covers more
// of it, because a mock can count things hardware cannot. What it cannot do is
// prove that the bookkeeping matches LVGL: that lv_obj_move_to_index really
// reorders, that a deleted widget really invalidates its handle, that a render
// deferred into a promise microtask really lands within a frame. That is what
// this is for, and it is why it earns its place next to selftest.js rather
// than duplicating it.
//
// Prints PASS/FAIL per check and ends with a UISELFTEST line, same as
// selftest.js, after about a minute. Steps are separated by a real LVGL timer
// tick, so each one runs after lv_timer_handler() and jsvm_pump() have both been round.

let pass = 0, fail = 0;

function check(name, fn) {
  let ok;
  try {
    ok = fn();
  } catch (e) {
    fail++;
    console.log(`FAIL ${name} — threw ${e.message}`);
    return;
  }
  if (ok === true) {
    pass++;
    console.log(`PASS ${name}`);
  } else {
    fail++;
    console.log(`FAIL ${name} — got ${ok}`);
  }
}

const threw = fn => { try { fn(); return false; } catch (e) { return true; } };

// One real frame: the timer fires from inside lv_timer_handler(), so by the
// time this resolves the host has also pumped the job queue that the runtime
// schedules its renders on.
const frame = () => new Promise(done => {
  const t = lv.timer(20, () => { t.stop(); done(); });
});

// ---------------------------------------------------------------- the tree

// A plain object, not useRef(): hooks only work inside a component, and this
// has to be reachable from the checks below.
const box = { current: null };

let setRows, setLabel, setTicking, setChoices;

const rowRefs = {};
const kept = {};

function Row({ id, text }) {
  return <label key={id} ref={w => { if (w) rowRefs[id] = w; }} text={text} font={14} color="#F0F4F8" />;
}

// A clock and a log whose rows have columns, or a text.
const log = {};
function Log() {
  const [{ time, rows }, set] = useState({ time: "11:11", rows: { a: ["1", "Focus", "5:00"], b: "a text" } });
  log.set = set;
  const put = name => w => { if (w) log[name] = w; };
  return (
    <obj w="100%" h="100%" pad={0} border={0}>
      <label ref={put("clock")} text={time} font={40} fixedDigits align="top-mid" />
      <list y={50} w={300} h={110}>
        {Object.entries(rows).map(([id, texts]) => (
          <row key={id} ref={put(id)} gap={0}>
            {Array.isArray(texts) ? texts.map((text, i) => (
              <label ref={put(id + i)} w={["25%", "45%", "30%"][i]} textAlign={i === 2 ? "right" : "left"} text={text} />
            )) : texts}
          </row>
        ))}
      </list>
    </obj>
  );
}

let effectLog = [];
let intervalTicks = 0;

function Ticker() {
  useEffect(() => {
    effectLog.push("up");
    return () => effectLog.push("down");
  }, []);
  useInterval(() => { intervalTicks++; }, 30);
  return <label text="ticking" hidden />;
}

// Takes itself down from its first effect.
const leaving = { log: [], tree: null };
function Leaver() {
  useEffect(() => {
    leaving.tree.unmount();
    return () => leaving.log.push("cleanup");
  }, []);
  useEffect(() => { leaving.log.push("second effect"); }, []);
  return <label text="leaving" />;
}

// Logs the place of its widget as it goes, or that the widget went first. Something else
// can be at its address by then, and that has a place too.
const replaced = { log: [], ticks: 0, set: null };
function Replaced() {
  const w = useRef(null);
  replaced.set = useState("up")[1];
  useInterval(() => { replaced.ticks++; }, 20);
  useEffect(() => () => { replaced.log.push(threw(() => w.current.index()) ? "gone" : w.current.index()); }, []);
  return <label ref={w} text="replaced" />;
}

const headless = { log: [], ticks: 0, setOn: null };
function Headless({ name }) {
  useInterval(() => { headless.ticks++; }, 20);
  useEffect(() => { headless.log.push("up " + name); return () => headless.log.push("down " + name); }, []);
  return null;
}
const quitting = { tree: null };
function Quits({ go }) {
  if (go) quitting.tree.unmount();
  return <Headless name="a" />;
}
// The same keyed children in another order, and others, in each render. The "outer" render
// is the one that `again` is called from, to update the tree to the "inner".
const over = { again: null, kids: { first: "abc", outer: "cad", inner: "edbc" }, at: {} };
function Letters({ name }) {
  return [...over.kids[name]].map(k => <label key={k} ref={over.at[k] = over.at[k] || { current: null }} text={k} />);
}
function Again({ name }) {
  if (name === "outer") over.again();
  return <obj><Letters name={name} /></obj>;
}
const isInner = () => [...over.kids.inner].every((k, i) => over.at[k].current && over.at[k].current.index() === i) && !over.at.a.current;
const Late = () => { useEffect(() => () => quitting.tree.update(<Headless name="late" />), []); return null; };
const toasting = on => [<Headless name="a" />, on ? <label text="toast" /> : <Headless name="b" />];
function Toasting() {
  const [on, set] = useState(true);
  headless.setOn = set;
  return toasting(on);
}

// One of every tag that is not exercised above, so the JSX path to each maker
// is covered rather than just the reconciler's bookkeeping. Hidden: this is
// about the props arriving, not about what it looks like.
const tags = {};
const keep = name => w => { if (w) tags[name] = w; };

function EveryWidget() {
  return (
    <obj w={1} h={1} hidden border={0} pad={0} scroll={false}>
      <bar ref={keep("bar")} w={40} h={8} range={[0, 200]} value={150} />
      <checkbox ref={keep("checkbox")} value>Enable</checkbox>
      <roller ref={keep("roller")} options={["red", "green", "blue"]} value={2} />
      <dropdown ref={keep("dropdown")} options={["one", "two", "three"]} value={1} />
      <spinner ref={keep("spinner")} w={16} h={16} duration={800} sweep={60} />
      <led ref={keep("led")} w={8} h={8} color="#4CAF50" value />
    </obj>
  );
}

// Only the options change, so that what decides is the value prop in the first pair
// and the option selected in the second.
const pickers = {};

function Pickers() {
  const [choices, setC] = useState(["a", "b", "c"]);
  setChoices = setC;
  const hold = name => w => { if (w) pickers[name] = w; };
  return (
    <obj w={1} h={1} hidden border={0} pad={0} scroll={false}>
      <roller ref={hold("rollerProp")} options={choices} value={1} infinite />
      <dropdown ref={hold("dropdownProp")} options={choices} value={1} />
      <roller ref={hold("roller")} options={choices} infinite />
      <dropdown ref={hold("dropdown")} options={choices} />
    </obj>
  );
}

// No script can raise a "change", so a finger is played here: the widget is given the
// value, and then the listener the runtime put on it is called, as LVGL would.
const START = { slider: 10, arc: 10, switch: false, checkbox: false, roller: 0, dropdown: 0, textarea: "a", tabview: 0 };
const MOVED = { slider: 40, arc: 40, switch: true, checkbox: true, roller: 2, dropdown: 2, textarea: "ab", tabview: 2 };
const INPUTS = Object.keys(START);
const listeners = new Map();   // widget -> its "change" listener
const inputs = {};             // "<kind> <tag>" -> widget
let writes = 0;

for (const tag of INPUTS) {
  const make = lv[tag];
  lv[tag] = (parent, props) => {
    const w = make(parent, props);
    const on = w.on;
    w.on = (event, fn) => {
      if (event === "change") listeners.set(w, fn);
      return on.call(w, event, fn);
    };
    return w;
  };
}

function move(kind, tag, v) {
  const w = inputs[kind + " " + tag];
  w.value(v);
  listeners.get(w)?.(w);
}

// How many times the runtime writes to the widget from here on.
function countWrites(w) {
  const { value, set } = w;
  w.value = (...v) => { writes += v.length; return value.apply(w, v); };
  w.set = props => { writes++; return set.call(w, props); };
}

const everyInput = (kind, at) => INPUTS.every(tag => inputs[kind + " " + tag].value() === at[tag]);

function Input({ tag, kind }) {
  const [v, set] = useState(START[tag]);
  const props = kind === "free" ? { defaultValue: MOVED[tag] }
    : { value: v, onChange: e => { if (kind === "storing") set(e.value); } };
  return h(tag, { ref: w => { if (w) inputs[kind + " " + tag] = w; }, options: ["a", "b", "c"], ...props },
           ...(tag === "tabview" ? ["a", "b", "c"].map(name => <tab name={name} />) : []));
}

const ranged = {};
let setTop;

function Ranged() {
  const [top, setT] = useState(100);
  setTop = setT;
  const hold = name => w => { if (w) ranged[name] = w; };
  return (
    <>
      <slider ref={hold("slider")} range={[0, top]} value={80} />
      <arc ref={hold("arc")} range={[0, top]} value={80} />
      <bar ref={hold("bar")} range={[0, top]} value={80} />
    </>
  );
}

// A label is as wide as its text, and so is a button around the label it is given.
const TEXTS = { none: null, no: false, yes: true, zero: 0, word: "null" };
const worded = {};
let setWords;

function Words() {
  const [words, setW] = useState("word");
  setWords = setW;
  const hold = name => w => { if (w) worded[name] = w; };
  return (
    <obj w={1} h={1} hidden border={0} pad={0} scroll={false}>
      {Object.keys(TEXTS).map(k => <label key={k} ref={hold(k)} text={TEXTS[k]} />)}
      {Object.keys(TEXTS).map(k => <button key={k} ref={hold(k + " button")} text={TEXTS[k]} />)}
      <label ref={hold("changing")} text={TEXTS[words]} />
      <button ref={hold("changing button")} text={TEXTS[words]} />
    </obj>
  );
}

const wide = name => worded[name].bounds().w > 0 && worded[name + " button"].bounds().w > 0;
const blank = name => worded[name].bounds().w === 0 && worded[name + " button"].bounds().w === 0;

function Inputs() {
  return (
    <obj w={1} h={1} hidden border={0} pad={0} scroll={false}>
      {["declining", "storing", "free"].map(kind =>
        INPUTS.map(tag => <Input key={kind + " " + tag} kind={kind} tag={tag} />))}
      <Ranged />
    </obj>
  );
}

const pages = {};
let setTabs;
function Tabs() {
  const [names, set] = useState("ABC");
  setTabs = set;
  return (
    <tabview w="100%" h="100%" bar={30}>
      {[...names].map(n => <tab key={n} name={n} ref={w => { if (w) pages[n] = w; }} />)}
    </tabview>
  );
}

const book = {};
function Book() {
  const [{ names, value }, set] = useState({ names: "ABC", value: 2 });
  book.set = set;
  return (
    <tabview ref={w => { if (w) book.w = w; }} w="100%" h="100%" bar={30} value={value}>
      {[...names].map(n => <tab key={n} name={n} />)}
    </tabview>
  );
}

// Props that come and go. What they come to is read off places, sizes and a text, so the
// ones that change none of those (scroll, clickable, knob, password, infinite, brightness, disabled,
// opacity and the colors, and how an arc, a chart and a spinner are drawn) are not here.
const GONE = { "left out": () => ({}), "null": k => ({ [k]: null }), "undefined": k => ({ [k]: undefined }),
               "false": k => ({ [k]: false }) };
const going = {};
function Going() {
  const [how, set] = useState("null");
  going.set = set;
  const prop = (k, v) => how === "given" ? { [k]: v } : GONE[how](k);
  const hold = name => w => { if (w) going[name] = w; };
  return (
    <obj w="100%" h="100%" border={0} pad={0} scroll={false}>
      <obj flex="row"><label text="one" {...prop("hidden", true)} /><label ref={hold("hidden")} text="two" /></obj>
      <obj {...prop("flex", "row")}><label text="one" /><label ref={hold("flex")} text="two" /></obj>
      <obj {...prop("flexAlign", "end")}><label text="one" /><label ref={hold("flexAlign")} text="two" /></obj>
      <slider ref={hold("slider")} value={150} {...prop("range", [0, 200])} />
      <arc ref={hold("arc")} value={150} {...prop("range", [0, 200])} />
      <bar ref={hold("bar")} value={150} {...prop("range", [0, 200])} />
      <list w={150} h={90} {...prop("flex", "row")}><row text="one" /><row ref={hold("list")} text="two" /></list>
      <textarea ref={hold("oneLine")} w={100} h={90} {...prop("oneLine", true)} />
      <textarea ref={hold("maxLength")} value="three" {...prop("maxLength", 2)} />
      <label ref={hold("x")} text="x" {...prop("x", 30)} />
      <label ref={hold("y")} text="y" {...prop("y", 30)} />
      <label ref={hold("align")} text="align" {...prop("align", "bottom-mid")} />
      <box flex="row" {...prop("gap", 20)}><box w={9} h={9} /><box ref={hold("gap")} w={9} h={9} /></box>
      <label ref={hold("longMode")} w={60} text="one two three four" {...prop("longMode", "clip")} />
    </obj>
  );
}
const goingAre = () => ({
  hidden: going.hidden.bounds().x, flex: going.flex.bounds().x, list: going.list.bounds().y,
  flexAlign: going.flexAlign.bounds().x, slider: going.slider.value(), arc: going.arc.value(), bar: going.bar.value(),
  oneLine: going.oneLine.bounds().h, maxLength: going.maxLength.value(),
  x: going.x.bounds().x, y: going.y.bounds().y,
  align: going.align.bounds().y, gap: going.gap.bounds().x, longMode: going.longMode.bounds().h,
});

// On its own, because LVGL's heap has no room for a keyboard beside all of those.
const keys = {};
function Keys() {
  const [props, set] = useState({});
  keys.set = set;
  return <keyboard ref={w => { if (w) keys.w = w; }} w={60} h={40} pad={0} border={0} {...props} />;
}

// Three siblings with one key.
const twins = { refs: [], set: null };
function Twins() {
  const [text, set] = useState("a");
  twins.set = set;
  return [0, 1, 2].map(i => <label key="same" ref={w => { if (w) twins.refs[i] = w; }} text={text} />);
}

const placed = {};
function Placed() {
  const [place, set] = useState({ x: 5, y: 20, align: "top-left" });
  placed.set = set;
  return (
    <obj ref={w => { if (w) placed.box = w; }} w={120} h={60} border={0} pad={0} scroll={false}>
      <obj ref={w => { if (w) placed.w = w; }} w={20} h={10} border={0} pad={0} {...place} />
    </obj>
  );
}

const lines = {};
function Lines() {
  const [props, set] = useState({ oneLine: true });
  lines.set = set;
  return <textarea ref={w => { if (w) lines.w = w; }} value={"a\nb"} maxLength={9} {...props} />;
}

// As deep as docs/ui-runtime.md promises: this and 14 cards of two elements each, and
// the label.
const DEEP = 14;
function Card({ n, text }) { return <obj>{n > 1 ? <Card n={n - 1} text={text} /> : <label text={text} />}</obj>; }
let setDeep;
function Deep() {
  const [text, set] = useState("deep");
  setDeep = set;
  return <Card n={DEEP} text={text} />;
}

// A tree of the same depth where each level copies a prop into state of its own, so a
// write at the top goes down one render at a time.
const LEVELS = 28;
function InEffect({ n, x }) {
  const [own, set] = useState(x);
  useEffect(() => { set(x); }, [x]);
  return n > 1 ? <InEffect n={n - 1} x={own} /> : <label text={own} ref={w => { settled = own; }} />;
}
function InRender({ n, x }) {
  const [seen, see] = useState(x);
  const [own, set] = useState(x);
  if (seen !== x) { see(x); set(x); }
  return n > 1 ? <InRender n={n - 1} x={own} /> : <label text={own} ref={w => { settled = own; }} />;
}
let settled, writeTop;
function Top({ of: Level }) {
  const [x, set] = useState("before");
  writeTop = set;
  return <Level n={LEVELS} x={x} />;
}

// Grows one copy of itself deeper on every state write, for ever.
function Self() {
  const [open, set] = useState(false);
  useEffect(() => { set(true); }, []);
  return <><label text="copy" />{open && <Self />}</>;
}

// Something to clear up at every level, and `refs` is what has not been.
let refs = 0;
function Grove({ n, tag }) {
  return [
    <label key={tag} ref={w => { refs += w ? 1 : -1; }} text="tree" />,
    <obj key="box" ref={w => { refs += w ? 1 : -1; }}>{n > 1 && <Grove n={n - 1} tag={tag} />}</obj>,
  ];
}

// Calls that take a little more of the stack each, 56 bytes on the board. All of them
// together make up for one more call of from()'s, so every position is tried.
const PADS = [0, 7, 14, 21, 28, 35, 42, 49].map(n =>
  new Function("fn", Array.from({ length: n }, (_, i) => `var v${i};`).join("") + "fn();"));

// Calls fn from `calls` deeper in the stack, and a little more. Returns what it threw.
function from(calls, pad, fn) {
  const go = n => n ? go(n - 1) + 1 : (pad(fn), 0);
  try { go(calls); return null; } catch (e) { return e; }
}

// Resolves to true if, wherever the stack runs out in fn, `right` finds nothing amiss, and
// it did run out somewhere and did not somewhere else. With a frame after every few tries,
// because all of them take longer than the 5 seconds that a call into a script has.
async function wherever(fn, right) {
  let out = 0, fine = 0;
  for (let calls = 35; calls < 95; calls++) {
    for (const pad of PADS) {
      const e = from(calls, pad, fn);
      if (e && !(e instanceof RangeError)) return `${calls}+${PADS.indexOf(pad)}: ${e}`;
      if (e) out++; else fine++;
      const is = right(e);
      if (is !== true) return `${calls}+${PADS.indexOf(pad)}: ${is}`;
    }
    await frame();
  }
  return out > 0 && fine > 0 || `ran out ${out} times, and not ${fine}`;
}

// How many widgets there are in w.
function count(w) { const last = lv.label(w), n = last.index(); last.delete(); return n; }

function Probe() {
  const [rows, setR] = useState(["a", "b", "c"]);
  const [label, setL] = useState("first");
  const [ticking, setT] = useState(true);
  setRows = setR;
  setLabel = setL;
  setTicking = setT;

  return (
    <obj ref={box} w="100%" h="100%" bg="#101418" border={0} radius={0} pad={4} scroll={false}>
      <label ref={w => { if (w) kept.head = w; }} text={label} font={16} color="#7FC4FF" />
      {rows.map(id => <Row key={id} id={id} text={"row " + id} />)}
      {ticking && <Ticker />}
      <EveryWidget />
      <Pickers />
      <Inputs />
      <Words />
    </obj>
  );
}

render(<Probe />);

// ---------------------------------------------------------------- checks

async function run() {
  check("render() mounted a container", () => box.current !== null);
  check("children are in declaration order", () =>
    kept.head.index() === 0 && rowRefs.a.index() === 1 &&
    rowRefs.b.index() === 2 && rowRefs.c.index() === 3);
  check("a ref points at a live widget", () => typeof kept.head.bounds().w === "number");
  check("an effect ran after mount", () => effectLog.length === 1 && effectLog[0] === "up");

  // The JSX path to every maker, not just the ones the reconciler checks use.
  check("every element tag mounted a widget", () =>
    ["bar", "checkbox", "roller", "dropdown", "spinner", "led"].every(t => tags[t]));
  check("props reached the new widgets through JSX", () =>
    tags.bar.value() === 150 && tags.checkbox.value() === true &&
    tags.roller.value() === 2 && tags.dropdown.value() === 1 &&
    tags.led.value() === true);

  // Set from outside the runtime, as a person's pick would be.
  pickers.roller.value(1);
  pickers.dropdown.value(1);
  setChoices(["x", "y", "a", "b"]);
  await frame();
  check("new options leave a picker on the row its value prop says", () =>
    pickers.rollerProp.value() === 1 && pickers.dropdownProp.value() === 1);
  check("and one without a value prop on the option it had", () =>
    pickers.roller.value() === 3 && pickers.dropdown.value() === 3);

  for (const tag of INPUTS) move("declining", tag, MOVED[tag]);
  check("a change that is declined is undone at once", () => everyInput("declining", START));

  for (const tag of INPUTS) {
    move("storing", tag, MOVED[tag]);
    countWrites(inputs["storing " + tag]);
  }
  await frame();
  check("one that is stored stays, and is not written again", () =>
    everyInput("storing", MOVED) && (writes === 0 || `${writes} writes`));

  check("defaultValue is where an input starts, and not where it is held", () => {
    if (!everyInput("free", MOVED)) return "another start";
    for (const tag of INPUTS) move("free", tag, START[tag]);
    return everyInput("free", START);
  });

  setTop(50);
  await frame();
  const cut = [ranged.slider.value(), ranged.arc.value(), ranged.bar.value()].join();
  setTop(100);
  await frame();
  check("a value that a range cut is back when the range is", () =>
    cut === "50,50,50" && ranged.slider.value() === 80 && ranged.arc.value() === 80 && ranged.bar.value() === 80);

  check("a text of null or a boolean shows nothing, and 0 shows", () =>
    blank("none") && blank("no") && blank("yes") && wide("zero") && wide("word"));
  const seen = [wide("changing")];
  for (const to of ["none", "zero", "no", "word", "yes"]) {
    setWords(to);
    await frame();
    seen.push(to === "zero" || to === "word" ? wide("changing") : blank("changing"));
  }
  check("and so it does when it changes", () => seen.every(Boolean) || seen.join());

  // A state write must not render immediately: that is the whole reason a
  // click handler is allowed to replace the screen.
  setLabel("second");
  check("a state write does not render on the spot", () => kept.head.index() === 0);

  await frame();
  check("the render landed within a frame", () => effectLog.length === 1);

  // Patched in place: the widget the ref captured before the render is still
  // valid, which it would not be if the runtime had rebuilt the subtree.
  const headBefore = kept.head;
  await frame();
  check("a re-render patches rather than rebuilds", () => {
    kept.head.set({ hidden: false });
    return kept.head === headBefore;
  });

  // Reorder. Every row survives and moves; none is recreated.
  const a = rowRefs.a, b = rowRefs.b, c = rowRefs.c;
  setRows(["c", "a", "b"]);
  await frame();
  check("a keyed reorder moves the same widgets", () =>
    rowRefs.a === a && rowRefs.b === b && rowRefs.c === c);
  check("lv_obj_move_to_index put them in the new order", () =>
    c.index() === 1 && a.index() === 2 && b.index() === 3);
  check("the unkeyed sibling stayed put", () => kept.head.index() === 0);

  // Removal. The handle held for the removed row must go stale, exactly as it
  // does after a .clean() — this is the runtime calling .delete() on it.
  setRows(["c", "b"]);
  await frame();
  check("a removed child's widget is deleted", () => threw(() => a.set({ text: "gone" })));
  check("the survivors closed the gap", () => c.index() === 1 && b.index() === 2);

  // Insert at the front: the new row is created, the existing two move down
  // rather than being rebuilt behind it.
  setRows(["d", "c", "b"]);
  await frame();
  check("an insert at the front keeps the rows behind it", () =>
    rowRefs.c === c && rowRefs.b === b);
  check("and puts the new row in front", () =>
    rowRefs.d.index() === 1 && c.index() === 2 && b.index() === 3);

  // Effects and the timer they own.
  const ticksBefore = intervalTicks;
  await frame();
  check("useInterval is running", () => intervalTicks > ticksBefore);

  setTicking(false);
  await frame();
  check("unmount ran the effect cleanup", () =>
    effectLog.length === 2 && effectLog[1] === "down");
  const ticksAtStop = intervalTicks;
  await frame();
  await frame();
  check("useInterval stopped with its component", () => intervalTicks === ticksAtStop);

  const hall = lv.obj(lv.screen(), { w: 1, h: 1, border: 0, pad: 0, scroll: false });
  leaving.tree = render(null, hall);
  leaving.tree.update(<Leaver />);
  check("an effect that takes its component down has its cleanup run once, and is the last", () =>
    leaving.log.join() === "cleanup" && count(hall) === 0 || `${leaving.log.join()}; ${count(hall)} widgets`);

  const reports = [];
  const { error: report } = console;
  console.error = (...args) => { reports.push(args.join(" ")); };
  const oldTree = render(<Replaced />, hall);
  await frame();
  const ticked = replaced.ticks, setOld = replaced.set;
  render(<obj ref={w => { if (w) render(<Replaced />, w); }} />, hall);
  setOld("late");
  oldTree.update(<label text="late" />);
  oldTree.unmount();
  check("a second render() into a parent unmounts the first tree, once, and its handle does nothing", () =>
    ticked > 0 && replaced.log.join() === "0" && count(hall) === 1 || `${ticked} ticks, cleanups: ${replaced.log.join()}`);
  render(null, hall);
  const ticksThen = replaced.ticks;
  await frame();
  await frame();
  check("and a tree inside a widget of that one, and their intervals stop", () =>
    replaced.log.join() === "0,0" && replaced.ticks === ticksThen || `${replaced.log.join()}; ${replaced.ticks - ticksThen} ticks`);
  const own = lv.obj(hall);
  render(<Replaced />, own);
  own.clean();
  lv.label(hall, { text: "the app's own" });
  render(null, own);
  check("a tree whose widgets the app deleted is unmounted too, and what was made since stays", () =>
    replaced.log.length === 3 && count(hall) === 2 || `${replaced.log.join()}; ${count(hall)} widgets`);
  render(<Replaced />, own);
  own.delete();
  render(null, hall);
  check("and one whose parent the app deleted", () => replaced.log.length === 4 || replaced.log.join());
  check("none of which reports an error", () => reports.length === 0 || reports.join());

  // Nothing here needs a widget, so nothing fails if it is mounted under a parent that is
  // gone.
  headless.log.length = 0;
  for (const how of ["a state write", "an .update()"]) {
    const lostBox = lv.obj(hall);
    const lost = render(how === "a state write" ? <Toasting /> : toasting(true), lostBox);
    lostBox.delete();
    if (how === "a state write") headless.setOn(false);
    else lost.update(toasting(false));
    await frame();
    lost.unmount();
  }
  const lostLog = headless.log.join();
  const from = {
    "a body": go => <Quits go={go} />,
    "a function ref": go => <obj ref={w => { if (go && w) quitting.tree.unmount(); }}>{go && <Headless name="a" />}</obj>,
  };
  const quits = [];
  for (const how in from) {
    headless.log.length = 0;
    quitting.tree = render(from[how](false), hall);
    quitting.tree.update(from[how](true));
    render(null, hall);
    quits.push(headless.log.join());
  }
  headless.log.length = 0;
  quitting.tree = render([<Late />, <Headless name="a" />], hall);
  quitting.tree.unmount();
  const lateLog = headless.log.join();
  const refLog = [];
  const oldRef = w => { refLog.push(w ? "old set" : "old cleared"); if (!w) quitting.tree.unmount(); };
  const newRef = w => { refLog.push(w ? "new set" : "new cleared"); };
  quitting.tree = render(<obj ref={oldRef} />, hall);
  quitting.tree.update(<obj ref={newRef} />);
  const reported = reports.length;
  const givenRef = w => { if (w) over.again(); }, lostRef = w => { if (!w) over.again(); };
  const overtaking = {
    "a body": name => <Again name={name} />,
    "a ref that is given its widget": name => <obj ref={name === "outer" ? givenRef : null}><Letters name={name} /></obj>,
    "a ref that loses its widget": name => <obj ref={name === "first" ? lostRef : null}><Letters name={name} /></obj>,
  };
  const overs = [];
  for (const how in overtaking) {
    let calls = 0;
    quitting.tree = render(overtaking[how]("first"), hall);
    over.again = () => { if (!calls++) quitting.tree.update(overtaking[how]("inner")); };
    quitting.tree.update(overtaking[how]("outer"));
    if (calls === 0 || !isInner() || count(hall) !== 1) overs.push(how);
  }
  const midway = [];
  const first = { current: null }, second = { current: null };
  const Goer = ({ go }) => { if (go) quitting.tree.unmount(); return <label ref={first} text="first" />; };
  const pair = go => [<Goer go={go} />, <label ref={second} text="second" />];
  quitting.tree = render(pair(false), hall);
  quitting.tree.update(pair(true));
  midway.push(count(hall));
  quitting.tree.update(pair(false));
  midway.push(first.current.index(), second.current.index(), count(hall));
  render(null, hall);
  // One function ref, which goes from a label to the slider of an .update() that comes from
  // inside a render: by the cleanup of a child that goes, and by the body of one that comes.
  const moved = [];
  const Calls = ({ on, by }) => { if (on === "body") by(); useEffect(() => on === "cleanup" ? by : undefined, []); return null; };
  for (const on of ["cleanup", "body"]) {
    let calls = 0, now = null;
    const heard = [], ref = w => { now = w; heard.push(w ? "set" : "cleared"); };
    const by = () => { if (!calls++) quitting.tree.update(<slider ref={ref} value={7} />); };
    const leaves = <label ref={ref}><obj><Calls on={on} by={by} /></obj></label>;
    quitting.tree = render(on === "cleanup" ? leaves : null, hall);
    quitting.tree.update(on === "cleanup" ? null : leaves);
    moved.push(heard.join() === "set,cleared,set" && now !== null && now.value() === 7 && count(hall) === 1 || `${on}: ${heard}`);
    render(null, hall);
  }
  // A prop that calls .update() as the C layer converts it, for a widget that is there and
  // for one that is being made.
  const converted = [];
  for (const made of [false, true]) for (const how of ["value", "range", "entry", "function"]) {
    let calls = 0;
    const w = { current: null };
    const at = (value, more) => <slider ref={w} value={value} {...more} />;
    const v = { valueOf() { if (!calls++) quitting.tree.update(at(3)); return 60; } };
    quitting.tree = render(made ? null : at(1), hall);
    quitting.tree.update(how === "value" ? at(v) : at(60, { range: how === "range" ? [v, 90] : how === "entry" ? { 0: v, 1: 90 } : [Object.assign(() => {}, v), 90] }));
    converted.push(calls > 0 && w.current !== null && w.current.value() === 3 && count(hall) === 1 || `${how}, ${made ? "made" : "patched"}`);
    render(null, hall);
  }
  // An object that is read by its entries, and that a getter of it keeps for later.
  let source = null;
  const later = [], range = { 0: 5, get 1() { source = this; return 9; }, valueOf: () => 7 };
  const Later = () => {
    if (later.length) return null;
    quitting.tree.update(null);
    try { later.push(source === range, +source); } catch (e) { later.push(typeof e); }
    return null;
  };
  quitting.tree = render(<slider range={range} value={8} />, hall);
  quitting.tree.update(<Later />);
  render(null, hall);
  // A getter that the app has put on a prototype, where the C layer comes to it from an array
  // that is too short and from props without that one. It keeps the first end of the range.
  const taken = {}, end = { valueOf: () => 5 };
  for (const [key, proto] of [[1, Array.prototype], ["pad", Object.prototype]]) {
    const kept = taken[key] = [];
    Object.defineProperty(proto, key, {
      configurable: true,
      get() {
        const range = Array.isArray(this) ? this : this.range;
        if (range && typeof range[0] === "object") kept.push(range[0] === end);
      },
      set(value) { Object.defineProperty(this, key, { value, writable: true, enumerable: true, configurable: true }); },
    });
    try { render(<slider range={[end]} value={3} />, hall); } finally { delete proto[key]; }
    render(null, hall);
  }
  // To this engine a template literal is a call of concat(), which an app can replace. The
  // name is converted once by the runtime, and calls .update() as it is.
  const joined = [], concat = String.prototype.concat;
  let named = 0, symbolTab = null;
  const tabName = { toString() { if (!named++) quitting.tree.update(<label text="inner" />); return "a"; } };
  quitting.tree = render(null, hall);
  String.prototype.concat = function (...parts) {
    for (const part of parts) if (Object(part) === part) joined.push(part === tabName);
    return concat.apply(this, parts);
  };
  try {
    quitting.tree.update(<tabview><tab name={tabName} /></tabview>);
  } finally {
    String.prototype.concat = concat;
  }
  const namedLeft = count(hall);
  render(null, hall);
  try { render(<tabview><tab ref={w => { if (w) symbolTab = w; }} name={Symbol("s")} /></tabview>, hall); } catch (e) { symbolTab = String(e); }
  render(null, hall);
  const objects = {};
  const word = { toString: () => "two" }, n = { valueOf: () => 1 };
  const keepIn = name => w => { if (w) objects[name] = w; };
  render([<slider ref={keepIn("pair")} range={[{ valueOf: () => 5 }, 9]} value={n} />,
          <slider ref={keepIn("typed")} range={new Int32Array([6, 9])} value={n} />,
          <dropdown ref={keepIn("list")} options={["one", word]} value={n} />,
          <textarea ref={keepIn("field")} value={word} />], hall);
  const objectsAre = [objects.pair.value(), objects.typed.value(), objects.list.value(), objects.field.value()].join();
  render(null, hall);
  let send, reduced = 0, counted;
  const Counts = () => { const [n, d] = useReducer((n, by) => { reduced++; return n + by; }, 1); send = d; counted = n; return null; };
  render(<Counts />, hall);
  send(2);
  send(3);
  const beforeFrame = `${reduced} ${counted}`;
  const overReports = reports.slice(reported);
  const ticksGone = headless.ticks;
  await frame();
  await frame();
  check("a tree whose parent the app deleted goes for good when it is the one to take something down", () =>
    lostLog === "up a,down a,up a,down a" && headless.ticks === ticksGone ||
    `${lostLog}; ${headless.ticks - ticksGone} ticks`);
  check("a component that takes its tree down as it renders again mounts nothing more", () =>
    quits.join("; ") === "up a,down a; " && headless.ticks === ticksGone ||
    `${quits.join("; ")}; ${headless.ticks - ticksGone} ticks`);
  check("an .update() from a cleanup that the tree's own .unmount() runs mounts nothing", () =>
    lateLog === "up a,down a" && headless.ticks === ticksGone ||
    `${lateLog}; ${headless.ticks - ticksGone} ticks`);
  check("a function ref that takes its widget down is cleared once, and the next ref does not get it", () =>
    refLog.join() === "old set,old cleared" && count(hall) === 0 || `${refLog.join()}; ${count(hall)} widgets`);
  const held = render(<button text="hold" onRelease={() => {}} />, hall);
  check("a widget takes onRelease", () => count(hall) === 1 || `${count(hall)} widgets`);
  held.unmount();
  check("an .update() from inside another has the last word, from a body and from a ref", () =>
    overs.length === 0 || `not from ${overs.join(", ")}`);
  check("an .unmount() from a body too, and the next .update() mounts all in order", () =>
    midway.join() === "0,0,1,2" || midway.join());
  check("a function ref that goes to a widget of an .update() from inside a render hears of the last one first", () =>
    moved.every(m => m === true) || moved.join());
  check("a prop whose conversion calls .update() is not written over what that rendered", () =>
    converted.every(c => c === true) || converted.join());
  check("an object that a prop was read from is a number to a body that has called .update()", () =>
    later.join() === "true,7" || later.join());
  check("a getter on a prototype is not given what a prop is sent as", () =>
    taken[1].length > 0 && taken[1].every(own => own) && taken.pad.length === 0 || JSON.stringify(taken));
  check("the name of a tab is not given to a builtin as anything but itself, and has the last word", () =>
    named > 0 && namedLeft === 1 && joined.every(own => own) || `${named} ${namedLeft} ${joined}`);
  check("a Symbol can be the name of a tab", () => typeof symbolTab === "object" && symbolTab !== null || String(symbolTab));
  check("an object for a prop is what it is converted to", () => objectsAre === "5,6,1,two" || objectsAre);
  check("useReducer reduces at once and renders within a frame", () =>
    beforeFrame === "2 1" && counted === 6 || `${beforeFrame} ${counted}`);
  check("no call from inside a render reports an error", () => overReports.length === 0 || overReports.join());
  console.error = report;
  hall.delete();

  // The page that is shown is the one in the tabview's place, and the next is a width
  // further on.
  const stage = lv.obj(lv.screen(), { w: 200, h: 100, border: 0, pad: 0, scroll: false });
  const inPlace = (...names) => {
    const { x, w } = stage.bounds();
    return names.every((n, i) => {
      const at = pages[n].bounds().x - x;
      return pages[n].index() === i && at >= i * w && at < (i + 1) * w;
    });
  };
  render(<Tabs />, stage);
  const { A, B, C } = pages;
  check("tabs are side by side, the first one shown", () => inPlace("A", "B", "C"));
  setTabs("AC");
  await frame();
  check("a <tab> that goes takes its page and leaves the others", () =>
    threw(() => B.index()) && pages.A === A && pages.C === C && inPlace("A", "C"));
  setTabs("C");
  await frame();
  check("the next one is shown in place of the first", () => pages.C === C && inPlace("C"));
  setTabs("CD");
  await frame();
  check("a <tab> after the others joins them", () => pages.C === C && inPlace("C", "D"));
  setTabs("BCD");
  await frame();
  check("one before them makes the tabview again", () =>
    threw(() => C.index()) && count(stage) === 1 && inPlace("B", "C", "D"));

  render(<Book />, stage);
  const at = [book.w.value()];
  for (const next of [{ names: "ABCD", value: 3 }, { names: "BCD", value: 2 }, { names: "CD", value: 0 }, { names: "DC", value: 1 }]) {
    book.set(next);
    await frame();
    at.push(book.w.value());
  }
  check("a <tabview> with a value is on that tab as tabs come and go", () => String(at) === "2,3,2,0,1" || String(at));

  render(<Going />, stage);
  const made = goingAre();
  for (const how in GONE) {
    going.set("given");
    await frame();
    const given = goingAre();
    going.set(how);
    await frame();
    const now = goingAre();
    check(`a prop that is ${how} is back to what the widget was made with`, () =>
      Object.keys(made).filter(k => given[k] === made[k] || now[k] !== made[k]).join() ||
      made.maxLength === "three" && given.maxLength === "th");
  }

  render(<Placed />, stage);
  const places = [];
  for (const next of [{ x: 9, y: 20, align: "top-left" }, { x: 9, y: 7, align: "top-left" }, { x: 9, y: 7, align: "center" },
                      { y: 7, align: "center" }, { x: 9, align: "center" }]) {
    placed.set(next);
    await frame();
    const box = placed.box.bounds(), w = placed.w.bounds();
    places.push(`${w.x - box.x},${w.y - box.y}`);
  }
  check("a render that changes one of x, y and align, or leaves x or y out, keeps the rest", () =>
    places.join(" ") === "9,20 9,7 59,32 50,32 59,25" || places.join(" "));

  render(<Keys />, stage);
  const stands = [];
  for (const props of [{}, { align: "top-left" }, {}]) {
    keys.set(props);
    await frame();
    stands.push(keys.w.bounds().y - stage.bounds().y);
  }
  check("a keyboard whose align goes is at the bottom again", () => stands.join() === "60,0,60" || stands.join());

  const said = [], { error: say } = console;
  console.error = (...args) => { said.push(args.join(" ")); };
  render(<Twins />, stage);
  const each = [...twins.refs];
  twins.set("b");
  await frame();
  console.error = say;
  check("siblings that share a key keep their widgets, in order", () =>
    each.every((w, i) => w === twins.refs[i] && w.index() === i) && count(stage) === 3 || `${count(stage)} widgets`);
  check("and each render says so, once", () =>
    said.join() === Array(2).fill('[ui] <Twins> has more than one <label> with the key "same"').join() || said.join());

  render(<Lines />, stage);
  const texts = [lines.w.value()];
  lines.set({});
  await frame();
  texts.push(lines.w.value());
  check("a field that is not one line any more has the line breaks of its value again", () =>
    texts.join() === "ab,a\nb" || JSON.stringify(texts));
  stage.delete();

  // The stack is the board's own, so only a board can say what fits on it.
  const pane = lv.obj(lv.screen(), { w: 1, h: 1, border: 0, pad: 0, scroll: false });
  const errors = [];
  const { error } = console;
  console.error = (...args) => { errors.push(args.join(" ")); };
  let deep;
  check("a tree as deep as the docs promise mounts", () => { deep = render(<Deep />, pane); return count(pane) === 1; });
  setDeep("changed");
  await frame();
  check("and updates", () => errors.length === 0 || errors.join());

  deep.unmount();
  for (const [how, Level] of [["an effect", InEffect], ["its render", InRender]]) {
    const levels = render(<Top of={Level} />, pane);
    writeTop("after");
    await frame();
    check(`a prop that every level copies into state from ${how} reaches the bottom of such a tree`, () =>
      errors.length === 0 && settled === "after" || `${settled}: ${errors.join()}`);
    levels.unmount();
  }

  render(<Self />, pane);
  await frame();
  check("a component that grows copies of itself is stopped once, before the stack is", () =>
    errors.length === 1 && errors[0].includes("runaway render: <Self>") || errors.join());

  let tree = null;
  const drop = () => { if (tree) tree.unmount(); tree = null; };
  render(null, pane);
  const mounts = await wherever(() => { tree = render(<Grove n={3} tag="a" />, pane); }, e => {
    if (!e) drop();
    return refs === 0 && count(pane) === 0 || `${refs} refs, ${count(pane)} widgets`;
  });
  check("a mount that runs out of stack leaves nothing behind", () => mounts);
  const updates = await wherever(() => {
    if (!tree) return;
    tree.update(<Grove n={3} tag="b" />);
  }, () => {
    if (!tree) { tree = render(<Grove n={3} tag="a" />, pane); return true; }
    tree.update(<Grove n={3} tag="b" />);
    const is = refs === 6 && count(pane) === 2 || `${refs} refs, ${count(pane)} widgets`;
    tree.update(<Grove n={3} tag="a" />);
    return is;
  });
  check("and an update that does leaves what the next one can go on from", () => updates);
  drop();
  console.error = error;
  pane.delete();

  const logPane = lv.obj(lv.screen(), { w: 320, h: 172, pad: 0, border: 0 });
  const logTree = render(<Log />, logPane);
  await frame();
  const where = w => JSON.stringify(w.bounds()), columns = id => [0, 1, 2].map(i => log[id + i].bounds()).map(b => `${b.x}+${b.w}`).join(" ");
  const clockAt = [where(log.clock)], wasRow = log.b;
  log.set({ time: "00:00", rows: { b: ["118", "Long break", "25:00"], a: ["1", "Focus", "5:00"] } });
  await frame();
  clockAt.push(where(log.clock));
  check("a clock with fixedDigits does not move as it ticks", () => clockAt[0] === clockAt[1] || clockAt.join());
  check("a row goes from a text to columns, in line with those of the row it now comes before", () =>
    log.b === wasRow && log.b.index() === 0 && log.a.index() === 1 && log.b0.index() === 0 && columns("a") === columns("b") ||
      `${columns("a")}, ${columns("b")}`);
  log.set({ time: "00:00", rows: { b: "a text again", a: ["1", "Focus", "5:00"] } });
  await frame();
  check("and back to a text, which is all there is in it", () => log.b === wasRow && count(log.b) === 1 || count(log.b));
  logTree.unmount();
  logPane.delete();

  check("lv.screen() is another handle on every call, to the one widget with no index", () =>
    lv.screen() !== lv.screen() && lv.screen().index() === -1);
  // So these two go by different handles, and the screen has the one tree.
  const cleanups = replaced.log.length;
  render(<Replaced />);
  render(null, lv.screen());
  check("a second render() onto the screen unmounts the first tree", () =>
    replaced.log.length === cleanups + 1 && box.current === null && count(lv.screen()) === 0);

  leave();
}

// Leaving the app unmounts its trees, which only the next app can see. So that is one
// written here from the source of nextApp(), which uses nothing from outside itself but
// summarize(). It removes its own file, so a reload after it finds nothing and falls back
// to the launcher.
const NEXT_APP = "/ui-selftest-next.js", EXIT_LOG = "/ui-selftest-exit.txt";

function Saver() {
  const w = useRef(null), unsaved = useRef(null);
  useEffect(() => { unsaved.current = "typed"; }, []);
  useEffect(() => () => fs.append(EXIT_LOG, `${unsaved.current} ${w.current.value()}`), []);
  return <slider ref={w} value={40} />;
}

function summarize(pass, fail) {
  console.log(`UISELFTEST ${pass} passed, ${fail} failed`);
  lv.label(lv.screen(), {
    align: "bottom-mid", y: -2, font: 16,
    color: fail === 0 ? "#4CAF50" : "#FF5252",
    text: fail === 0 ? `all ${pass} checks passed` : `${fail} of ${pass + fail} FAILED`,
  });
}

function nextApp(path, log, pass, fail) {
  const name = "leaving the app runs the cleanups, after its own exit handlers";
  const said = fs.read(log);
  if (said === "app,typed 40") { pass++; console.log("PASS " + name); }
  else { fail++; console.log(`FAIL ${name}: got ${said}`); }
  fs.remove(path);
  fs.remove(log);
  summarize(pass, fail);
}

function leave() {
  const args = [NEXT_APP, EXIT_LOG, pass, fail].map(a => JSON.stringify(a));
  const source = `${summarize}\n${nextApp}\nnextApp(${args});\n`;
  if (!fs.available() || !fs.write(NEXT_APP, source) || fs.read(NEXT_APP) !== source) {
    check("leaving the app runs the cleanups", () => "no storage to put a second app on");
    summarize(pass, fail);
    return;
  }
  sys.onExit(() => fs.write(EXIT_LOG, "app,"));
  render(<Saver />);
  sys.launch(NEXT_APP);
}

run().catch(e => console.log("FAIL ui-selftest threw — " + e.message + "\n" + e.stack));
