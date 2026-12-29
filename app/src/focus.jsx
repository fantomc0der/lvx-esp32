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

// ---------------------------------------------------------------- settings

const DIR = "/focus";
const SETTINGS = DIR + "/settings.json";

// What the two pickers offer, in minutes. The store keeps lengths in
// milliseconds, so __focus.do("set", { focusMs: 10000 }) can ask for a block
// short enough to test with; a length that is not on these lists is never
// written to storage.
const FOCUS_MIN = [15, 20, 25, 30, 45, 50];
const BREAK_MIN = [3, 5, 10];
const FOCUS_OPTIONS = FOCUS_MIN.map(m => m + " min");
const BREAK_OPTIONS = BREAK_MIN.map(m => m + " min");

const DEFAULTS = {
  focusMs: 25 * 60000,
  breakMs: 5 * 60000,
  autoBreak: true,
  dim: false,
  brightness: 80,
};

const MIN_BRIGHTNESS = 5;
const clampBrightness = n => Math.min(100, Math.max(MIN_BRIGHTNESS, Math.round(n)));

// Anything wrong with the file, from no storage to a value of the wrong type,
// costs that one setting its stored value and nothing else.
function readSettings() {
  const cfg = { ...DEFAULTS };
  if (!fs.available()) return cfg;
  let file = null;
  try {
    const raw = fs.read(SETTINGS);
    file = raw ? JSON.parse(raw) : null;
  } catch (e) {
    console.log("focus: " + SETTINGS + " is unreadable, using defaults (" + e + ")");
  }
  if (!file || typeof file !== "object" || Array.isArray(file)) return cfg;
  if (FOCUS_MIN.includes(file.focusMin)) cfg.focusMs = file.focusMin * 60000;
  if (BREAK_MIN.includes(file.breakMin)) cfg.breakMs = file.breakMin * 60000;
  if (typeof file.autoBreak === "boolean") cfg.autoBreak = file.autoBreak;
  if (typeof file.dim === "boolean") cfg.dim = file.dim;
  if (Number.isFinite(file.brightness)) cfg.brightness = clampBrightness(file.brightness);
  return cfg;
}

// The file's shape: lengths in minutes, and only ones the pickers offer. A
// test length leaves the last real choice in place.
function toFile(cfg, prev) {
  const f = cfg.focusMs / 60000, b = cfg.breakMs / 60000;
  return {
    focusMin: FOCUS_MIN.includes(f) ? f : prev.focusMin,
    breakMin: BREAK_MIN.includes(b) ? b : prev.breakMin,
    autoBreak: cfg.autoBreak,
    dim: cfg.dim,
    brightness: cfg.brightness,
  };
}

const boot = readSettings();
let stored = toFile(boot, {});

function writeSettings() {
  stored = toFile(state.cfg, stored);
  let ok = false;
  try {
    if (fs.available()) {
      if (!fs.isDir(DIR)) fs.mkdir(DIR);
      ok = fs.write(SETTINGS, JSON.stringify(stored));
    }
  } catch (e) {
    console.log("focus: writing " + SETTINGS + " threw (" + e + ")");
  }
  console.log("focus: settings " + (ok ? "saved " : "not saved ") + JSON.stringify(stored));
}

// A slider reports every step of a drag and nothing says when the finger
// lifts, so the write waits for the changes to stop instead of following them.
const SAVE_MS = 600;
let saveTimer = null;

function saveSoon() {
  if (saveTimer) saveTimer.stop();
  saveTimer = lv.timer(SAVE_MS, () => {
    saveTimer.stop();
    saveTimer = null;
    writeSettings();
  });
}

// What the last render put on the time label and the last level handed to
// sys.backlight(), neither of which can be read back from the board.
const drawn = { time: "", backlight: null };

// Dimmed only while a focus block is actually counting, so a pause, a break or
// the end of the block brings the panel back without anyone asking.
function light(s) {
  const dimmed = s.cfg.dim && s.phase === "focus" && s.running;
  const level = dimmed ? Math.max(MIN_BRIGHTNESS, Math.round(s.cfg.brightness * 0.3)) : s.cfg.brightness;
  if (level === drawn.backlight) return;
  sys.backlight(level);
  drawn.backlight = level;
}

// ---------------------------------------------------------------- the store

// While a block runs, `endAt` (in sys.uptime() milliseconds) is the truth and
// `left` is stale; while it is paused or idle, `left` is the truth. Nothing
// counts ticks, so a late timer costs a late repaint and never a wrong time.
let state = {
  screen: "timer",
  phase: "idle",
  running: false,
  endAt: 0,
  left: boot.focusMs,
  total: boot.focusMs,
  done: 0,
  cfg: boot,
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
  if (Number.isFinite(arg.brightness)) next.brightness = clampBrightness(arg.brightness);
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

// `quiet` is for the brightness slider, which would otherwise print a line for
// every step of a drag; the settings write that follows reports where it ended.
function dispatch(type, arg, quiet) {
  const now = sys.uptime();
  const prev = state;
  const next = reduce(prev, type, arg, now);
  if (next === prev) {
    if (!quiet) console.log("focus: " + type + " ignored, still " + brief(prev, now));
    return false;
  }
  state = next;
  if (!quiet) console.log("focus: " + type + " " + brief(prev, now) + " -> " + brief(next, now));
  light(next);
  if (next.cfg !== prev.cfg) saveSoon();
  if (listener) listener(next);
  return true;
}

// ---------------------------------------------------------------- debug hook

// Function refs for the widgets worth measuring from the REPL. They are created
// once, because a ref whose identity changes is detached and attached again on
// every render.
const seen = {};
const mark = {};
for (const name of ["body", "ring", "time", "button", "roller", "dropdown", "checkbox", "switch",
                    "slider", ...SCREENS.map(n => "nav_" + n)]) {
  mark[name] = w => { seen[name] = w; };
}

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
      stored: { ...stored },
      savePending: saveTimer !== null,
      storage: fs.available(),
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

// Which option a picker shows for a length. A test length is on neither list,
// so the picker sits on the nearest one and the caption says what is really set.
function nearest(list, minutes) {
  let best = 0;
  for (let i = 1; i < list.length; i++) {
    if (Math.abs(list[i] - minutes) < Math.abs(list[best] - minutes)) best = i;
  }
  return best;
}

const caption = (name, list, ms) => (list.includes(ms / 60000) ? name : name + " " + mmss(ms));

// Every handler stores what the widget reports, unconditionally: the runtime
// sends `value` only when the prop changes, so a change that was declined here
// would leave the widget showing something the store does not hold.
function SettingsScreen({ s }) {
  const cfg = s.cfg;
  const RIGHT = 104;
  return (
    <Box ref={mark.body} w={BODY_W} h={S.h} align="top-left" x={NAV_W}>
      <label align="top-left" x={8} y={6} font={14} color={DIM}
             text={caption("Focus", FOCUS_MIN, cfg.focusMs)} />
      <roller ref={mark.roller} w={84} h={94} align="top-left" x={8} y={26}
              options={FOCUS_OPTIONS} value={nearest(FOCUS_MIN, cfg.focusMs / 60000)}
              onChange={e => dispatch("set", { focusMs: FOCUS_MIN[e.value] * 60000 })} />

      <label align="top-left" x={RIGHT} y={12} font={14} color={DIM}
             text={caption("Break", BREAK_MIN, cfg.breakMs)} />
      <dropdown ref={mark.dropdown} w={96} h={34} align="top-right" x={-8} y={4}
                options={BREAK_OPTIONS} value={nearest(BREAK_MIN, cfg.breakMs / 60000)}
                onChange={e => dispatch("set", { breakMs: BREAK_MIN[e.value] * 60000 })} />

      <checkbox ref={mark.checkbox} align="top-left" x={RIGHT} y={50} font={14} color={INK}
                text="Auto-start break" value={cfg.autoBreak}
                onChange={e => dispatch("set", { autoBreak: e.value })} />

      <switch ref={mark.switch} w={44} h={24} align="top-left" x={RIGHT} y={86}
              value={cfg.dim} onChange={e => dispatch("set", { dim: e.value })} />
      <label align="top-left" x={RIGHT + 52} y={90} font={14} color={INK} text="Dim in focus" />

      <label align="top-left" x={8} y={126} font={14} color={DIM}
             text={"Brightness " + cfg.brightness + "%"} />
      <slider ref={mark.slider} w={BODY_W - CORNER - 36} h={10} align="bottom-left" x={16} y={-12}
              range={[MIN_BRIGHTNESS, 100]} value={cfg.brightness}
              onChange={e => dispatch("set", { brightness: e.value }, true)} />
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
light(state);
render(<App />);

console.log("focus: up, " + brief(state, sys.uptime()));
