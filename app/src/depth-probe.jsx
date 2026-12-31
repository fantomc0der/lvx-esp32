// depth-probe.jsx — how deep a tree can nest before the JavaScript stack runs out.
//
// @out app/depth-probe.js
//
//   node tools/build-app.mjs depth-probe
//   .\push.ps1 app\depth-probe.js -Dest /app.js -Until 'DEPTHPROBE \d+ passed'
//
// Finds the deepest tree that mounts, updates and fills an empty slot, for each way
// of nesting with each thing at the bottom, and prints one DEPTH line for each, which
// takes about a minute and a half. The table in docs/ui-runtime.md is this app's
// output. Run it after a change to the runtime's recursion, the task's stack or the
// engine.
//
// A depth counts elements, from the one given to render() to the leaf, both
// included, with a component, a fragment and a widget each as one.
//
// firmware/host-test/tests/test_depth.cpp runs the same trees through the global
// this leaves behind, with a stack of the size it chooses.

const PROMISED = 30;   // docs/ui-runtime.md, "How deep a tree can nest"
const DEEPEST = 200;

// ---------------------------------------------------------------- trees

// What is at the bottom, by what a render of it needs beside the nesting.
const BOTTOMS = {
  label: v => <label text={"n" + v} />,
  keyed: v => [v, v + 1, v + 2].map(k => <label key={k} text={"k" + k} />),
  dropdown: v => <dropdown options={["a", "b" + v, null]} value={v % 3} onChange={() => {}} />,
  roller: v => <roller options={["a", "b" + v, "c"]} value={v % 3} onChange={() => {}} />,
  textarea: v => <textarea value={"t" + v} placeholder="type" ref={() => {}} onChange={() => {}} />,
  hooks: v => <Reading v={v} />,
};

// Two elements, so it sits one deeper than the others.
function Reading({ v }) {
  const [n] = useState(() => v);
  const last = useRef(null);
  const text = useMemo(() => `${n} of ${v}`, [n, v]);
  useInterval(() => { last.current = v; }, 60000);
  return <label text={text} />;
}

function Down({ n, leaf }) { return n > 1 ? <Down n={n - 1} leaf={leaf} /> : leaf; }
function Card({ n, leaf }) { return <obj>{n > 3 ? <Card n={n - 2} leaf={leaf} /> : n > 2 ? <obj>{leaf}</obj> : leaf}</obj>; }

function wrap(n, leaf, Tag) {
  let t = leaf;
  for (let i = 0; i < n; i++) t = <Tag>{t}</Tag>;
  return t;
}
const Box = "obj";

// n elements, one inside the other, around the leaf.
const SHAPES = {
  components: (n, leaf) => n ? <Down n={n} leaf={leaf} /> : leaf,
  widgets: (n, leaf) => wrap(n, leaf, Box),
  fragments: (n, leaf) => wrap(n, leaf, Fragment),
  // A component whose widget holds the next component, which is what apps look like.
  mixed: (n, leaf) => n > 1 ? <Card n={n} leaf={leaf} /> : wrap(n, leaf, Box),
};

const OPS = ["mount", "update", "fill"];

// ---------------------------------------------------------------- one try

let failed = null;
let setStep;
let tree = null;

// Holds the tree at `depth`. Step 0 is what is there before an update or a fill.
function Probe({ shape, bottom, op, depth }) {
  const [step, set] = useState(0);
  setStep = set;
  const under = bottom === "hooks" ? 2 : 1;
  return SHAPES[shape](depth - 1 - under, op === "fill" && !step ? null : BOTTOMS[bottom](step));
}

function mountProbe(shape, bottom, op, depth) {
  failed = null;
  try {
    if (tree) tree.unmount();   // which stops the timers of the last one
    tree = null;
    tree = render(<Probe shape={shape} bottom={bottom} op={op} depth={depth} />);
  } catch (e) {
    failed = e;
  }
  return !failed;
}

// The runtime reports a render that throws here, and nowhere else.
const say = console.error;
console.error = (...args) => { failed = args[args.length - 1]; };

globalThis.depthProbe = {
  shapes: Object.keys(SHAPES), bottoms: Object.keys(BOTTOMS), ops: OPS, promised: PROMISED,
  mount: mountProbe,
  step() { failed = null; setStep(1); },
  ok: () => !failed,
  why: () => String(failed),
};

// ---------------------------------------------------------------- the search

const frame = () => new Promise(done => {
  const t = lv.timer(10, () => { t.stop(); done(); });
});

function plainDepth() {
  let n = 0;
  const f = () => { n++; return f() + 1; };
  try { f(); } catch (e) {}
  return n;
}

// A yes at `lo` and a no at `hi` close in on the deepest yes. A frame before each try,
// because a call into a script has 5 seconds, and one try takes a part of one.
async function search(fits) {
  let lo = 3, hi = DEEPEST;
  while (hi - lo > 1) {
    const mid = (lo + hi) >> 1;
    await frame();
    if (await fits(mid)) lo = mid; else hi = mid;
  }
  return lo;
}

// Calls fn `calls` deeper in the stack, of which this and fn are two.
const under = (calls, fn) => calls > 2 ? under(calls - 1, fn) : fn();

if (!globalThis.depthProbeOnly) {
  const inFile = plainDepth();
  console.log("plain calls while the file is evaluated: " + inFile);
  run(inFile);
}

async function run(inFile) {
  await frame();
  const afterPromise = plainDepth();
  console.log("plain calls after a promise: " + afterPromise);
  await new Promise(done => {
    const t = lv.timer(10, () => { t.stop(); console.log("plain calls in a timer: " + plainDepth()); done(); });
  });

  let pass = 0, fail = 0, least = DEEPEST;
  for (const shape in SHAPES) for (const bottom in BOTTOMS) {
    // Apps mount while their file is being evaluated, with a little less stack than here.
    const row = [await search(depth =>
      under(afterPromise - inFile, () => mountProbe(shape, bottom, "mount", depth)))];
    for (const op of ["update", "fill"]) {
      // One that does not mount first cannot be updated, and counts as too deep.
      row.push(await search(async depth => {
        if (!mountProbe(shape, bottom, op, depth)) return false;
        await frame();
        depthProbe.step();
        await frame();
        return !failed;
      }));
    }
    const ok = Math.min(...row) >= PROMISED;
    if (ok) pass++; else fail++;
    least = Math.min(least, ...row);
    console.log(`${ok ? "PASS" : "FAIL"} DEPTH ${shape} ${bottom} mount ${row[0]} update ${row[1]} fill ${row[2]}`);
  }
  if (tree) tree.unmount();
  console.error = say;
  console.log("heap " + JSON.stringify(sys.heap()));
  console.log(`DEPTHPROBE ${pass} passed, ${fail} failed, shallowest ${least}, promised ${PROMISED}`);
}
