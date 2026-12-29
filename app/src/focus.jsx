// focus.jsx: a work/break interval timer for the desk.
//
//   node tools/build-app.mjs focus
//   .\push.ps1 app\apps\focus.js
//
// Three peer screens (timer, log, settings) share one block in progress, so the
// countdown keeps running whichever of them is showing. That is why the state
// lives outside the components: a module-level store with one reducer, which
// the buttons and the serial REPL both go through.
//
//   __focus.dump()            a snapshot of the state, for JSON.stringify
//   __focus.do(action, arg)   start, pause, resume, toggle, abandon,
//                             screen <name>, set <settings>
//   __focus.geom()            where the widgets actually ended up
//
// Every transition prints one "focus: ..." line over serial.

const S = lv.size();
// The firmware's corner button is 34px in the bottom-right; nothing of ours
// goes into that square on any screen.
const CORNER = 40;
const NAV_W = 40;
const BODY_W = S.w - NAV_W;
const RING = Math.min(S.h - 16, 156);
const COL_W = BODY_W - RING - 18;

const GOAL = 4;
const TICK_MS = 100;

const BG = "#0B1622";
const INK = "#F0F4F8";
const DIM = "#64798C";
const RAISED = "#22303E";
const ACTIVE = "#1D3A57";

const PHASE_COLOR = { idle: DIM, focus: "#FF7043", break: "#4CAF50" };
const PHASE_NAME = { idle: "Ready", focus: "Focus", break: "Break" };

const SCREENS = ["timer", "log", "settings"];
// FontAwesome glyphs that LVGL compiles into its Montserrat fonts (play, list,
// gear). Escapes rather than the characters, so the file stays ASCII on its
// way over serial.
const ICON = { timer: "\uF04B", log: "\uF00B", settings: "\uF013" };

// ---------------------------------------------------------------- the store

const DEFAULTS = {
  focusMs: 25 * 60000,
  breakMs: 5 * 60000,
  autoBreak: true,
  dim: false,
  brightness: 80,
};

// While a block runs, `endAt` (in sys.uptime() milliseconds) is the truth and
// `left` is stale; while it is paused or idle, `left` is the truth. Nothing
// counts ticks, so a late timer costs a late repaint and never a wrong time.
let state = {
  screen: "timer",
  phase: "idle",
  running: false,
  endAt: 0,
  left: DEFAULTS.focusMs,
  total: DEFAULTS.focusMs,
  done: 0,
  cfg: { ...DEFAULTS },
};

let listener = null;

const leftAt = (s, now) => (s.running ? Math.max(0, s.endAt - now) : s.left);

const toIdle = s => ({
  ...s, phase: "idle", running: false, endAt: 0, left: s.cfg.focusMs, total: s.cfg.focusMs,
});

function mergeSettings(cfg, arg) {
  if (!arg || typeof arg !== "object") return cfg;
  const next = { ...cfg };
  for (const k of ["focusMs", "breakMs"]) {
    if (Number.isFinite(arg[k]) && arg[k] >= 1000) next[k] = Math.round(arg[k]);
  }
  for (const k of ["autoBreak", "dim"]) {
    if (typeof arg[k] === "boolean") next[k] = arg[k];
  }
  if (Number.isFinite(arg.brightness)) {
    next.brightness = Math.min(100, Math.max(5, Math.round(arg.brightness)));
  }
  return Object.keys(next).some(k => next[k] !== cfg[k]) ? next : cfg;
}

// Returns the same object when the action changes nothing, which is how
// dispatch() tells a transition from a no-op.
function reduce(s, type, arg, now) {
  switch (type) {
    case "screen":
      return SCREENS.includes(arg) && arg !== s.screen ? { ...s, screen: arg } : s;

    case "toggle":
      return reduce(s, s.running ? "pause" : s.phase === "idle" ? "start" : "resume", arg, now);

    case "start":
      if (s.phase !== "idle") return s;
      return {
        ...s, phase: "focus", running: true,
        total: s.cfg.focusMs, left: s.cfg.focusMs, endAt: now + s.cfg.focusMs,
      };

    case "pause":
      return s.running ? { ...s, running: false, left: leftAt(s, now) } : s;

    case "resume":
      if (s.running || s.phase === "idle") return s;
      return { ...s, running: true, endAt: now + s.left };

    case "abandon":
      return s.phase === "idle" ? s : toIdle(s);

    case "expire":
      if (!s.running || now < s.endAt) return s;
      if (s.phase === "focus") {
        return {
          ...s, phase: "break", done: s.done + 1, running: s.cfg.autoBreak,
          total: s.cfg.breakMs, left: s.cfg.breakMs, endAt: now + s.cfg.breakMs,
        };
      }
      return toIdle(s);

    case "set": {
      const cfg = mergeSettings(s.cfg, arg);
      if (cfg === s.cfg) return s;
      // A length changed mid-block applies to the next block, not this one.
      return s.phase === "idle" ? toIdle({ ...s, cfg }) : { ...s, cfg };
    }
  }
  return s;
}

const brief = (s, now) =>
  s.phase + (s.phase !== "idle" && !s.running ? "/paused" : "") +
  " left=" + leftAt(s, now) + " done=" + s.done + " screen=" + s.screen;

function dispatch(type, arg) {
  const now = sys.uptime();
  const prev = state;
  const next = reduce(prev, type, arg, now);
  if (next === prev) {
    console.log("focus: " + type + " ignored, still " + brief(prev, now));
    return false;
  }
  state = next;
  console.log("focus: " + type + " " + brief(prev, now) + " -> " + brief(next, now));
  if (listener) listener(next);
  return true;
}

// ---------------------------------------------------------------- debug hook

// Function refs for the widgets worth measuring from the REPL. They are created
// once, because a ref whose identity changes is detached and attached again on
// every render.
const seen = {};
const mark = {};
for (const name of ["body", "ring", "time", "button", ...SCREENS.map(n => "nav_" + n)]) {
  mark[name] = w => { seen[name] = w; };
}

// What the last render put on the time label and the last level handed to
// sys.backlight(), neither of which can be read back from the board.
const drawn = { time: "", backlight: null };

globalThis.__focus = {
  dump() {
    const now = sys.uptime();
    return {
      screen: state.screen,
      phase: state.phase,
      running: state.running,
      remainingMs: leftAt(state, now),
      time: drawn.time,
      backlight: drawn.backlight,
      totalMs: state.total,
      blocks: state.done,
      goal: GOAL,
      logLength: 0,
      settings: { ...state.cfg },
      uptime: now,
    };
  },
  do(action, arg) {
    dispatch(action, arg);
    return this.dump();
  },
  // bounds() is each widget's content area in screen coordinates, so a button
  // reports the box inside its padding rather than its outline.
  geom() {
    const out = { size: S, corner: { x: S.w - CORNER, y: S.h - CORNER } };
    for (const name in seen) if (seen[name]) out[name] = seen[name].bounds();
    return out;
  },
};

// ---------------------------------------------------------------- pieces

const two = n => (n < 10 ? "0" : "") + n;

// Rounded up, so a 25-minute block opens on 25:00 and the display reaches
// 00:00 at the moment the block ends rather than a second before it.
function mmss(ms) {
  const t = Math.ceil(ms / 1000);
  return two((t / 60) | 0) + ":" + two(t % 60);
}

// A container that only groups: the theme gives a plain obj a card background,
// a border, padding and a scrollbar, and all four have to be turned off.
function Box(props) {
  return (
    <obj bg={BG} border={0} pad={0} radius={0} scroll={false} {...props}>
      {props.children}
    </obj>
  );
}

function Nav({ screen }) {
  const step = ((S.h - 6) / SCREENS.length) | 0;
  return (
    <Box w={NAV_W} h={S.h} align="top-left">
      {SCREENS.map((name, i) => (
        <button key={name} ref={mark["nav_" + name]} w={NAV_W - 6} h={step - 4} align="top-left" x={3} y={5 + i * step}
                bg={name === screen ? ACTIVE : RAISED} color={name === screen ? INK : DIM}
                font={16} text={ICON[name]} onClick={() => dispatch("screen", name)} />
      ))}
    </Box>
  );
}

function TimerScreen({ s, left }) {
  // LVGL sends a click when the finger lifts after a long press, so the
  // abandon gesture has to claim it. Cleared as each press starts, so a press
  // that slid off the button cannot swallow the next tap.
  const held = useRef(false);

  const idle = s.phase === "idle";
  const paused = !idle && !s.running;
  const inSet = s.done ? ((s.done - 1) % GOAL) + 1 : 0;

  return (
    <Box ref={mark.body} w={BODY_W} h={S.h} align="top-left" x={NAV_W}>
      <arc ref={mark.ring} w={RING} h={RING} align="left-mid" x={4}
           range={[0, 1000]} rotation={270} angles={[0, 360]} knob={false}
           value={Math.round((left * 1000) / s.total)}>
        <label ref={mark.time} align="center" font={40} color={INK} text={drawn.time} />
      </arc>

      <Box w={COL_W} h={S.h - CORNER} align="top-right" x={-6}>
        <led w={14} h={14} align="top-left" x={2} y={11}
             color={PHASE_COLOR[s.phase]} value={s.running} />
        <label align="top-left" x={24} y={8} font={16} color={INK}
               text={paused ? "Paused" : PHASE_NAME[s.phase]} />
        <label align="top-left" x={2} y={38} font={14} color={DIM}
               text={"Block " + inSet + " of " + GOAL} />
        <label align="top-left" x={2} y={62} font={14} color={DIM}
               text="Hold to stop" hidden={idle} />
        <button ref={mark.button} w={COL_W} h={40} align="bottom-left"
                bg={ACTIVE} color={INK} font={16}
                text={idle ? "Start" : s.running ? "Pause" : "Resume"}
                onPress={() => { held.current = false; }}
                onLongPress={() => { held.current = true; dispatch("abandon"); }}
                onClick={() => { if (!held.current) dispatch("toggle"); }} />
      </Box>
    </Box>
  );
}

function LogScreen({ s }) {
  return (
    <Box ref={mark.body} w={BODY_W} h={S.h} align="top-left" x={NAV_W}>
      <label align="top-left" x={8} y={8} font={20} color={INK} text="Log" />
      <label align="top-left" x={8} y={40} w={BODY_W - 16} font={14} color={DIM}
             text={s.done + " block(s) finished since this app started."} />
    </Box>
  );
}

function SettingsScreen({ s }) {
  return (
    <Box ref={mark.body} w={BODY_W} h={S.h} align="top-left" x={NAV_W}>
      <label align="top-left" x={8} y={8} font={20} color={INK} text="Settings" />
      <label align="top-left" x={8} y={40} w={BODY_W - 16} font={14} color={DIM}
             text={"Focus " + mmss(s.cfg.focusMs) + ", break " + mmss(s.cfg.breakMs) + "."} />
    </Box>
  );
}

function App() {
  const [s, setS] = useState(() => state);
  // Holds the second last drawn. Writing the same second again is a no-op, so
  // the tree is rendered once a second however often the timer below fires.
  const [, setBeat] = useState(0);

  useEffect(() => {
    listener = setS;
    setS(state);
    return () => { listener = null; };
  }, []);

  useInterval(() => {
    const left = state.endAt - sys.uptime();
    if (left <= 0) dispatch("expire");
    else setBeat(Math.ceil(left / 1000));
  }, s.running ? TICK_MS : null);

  const left = leftAt(s, sys.uptime());
  drawn.time = mmss(left);

  return (
    <>
      <Nav screen={s.screen} />
      {s.screen === "timer" && <TimerScreen s={s} left={left} />}
      {s.screen === "log" && <LogScreen s={s} />}
      {s.screen === "settings" && <SettingsScreen s={s} />}
    </>
  );
}

lv.screen().set({ bg: BG });
render(<App />);

console.log("focus: up, " + brief(state, sys.uptime()));
