// focus.jsx: a work/break interval timer for the desk.
//
//   node tools/build-app.mjs focus
//   .\push.ps1 examples\focus\focus.js
//
// Three peer screens (timer, log, settings) share one block in progress, so the
// countdown keeps running whichever of them is showing. That is why the state
// lives outside the components: a module-level store with one reducer (the
// pattern in docs/ui-runtime.md), which the buttons and the serial REPL both
// go through.
//
//   __focus.dump()            a snapshot of the state, for JSON.stringify
//   __focus.do(action, arg)   start, pause, resume, toggle, abandon,
//                             screen <name>, set <settings>, clearLog
//   __focus.log()             the log entries held in memory, oldest first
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
// The ring's line. Inside it the time has a circle of RING less twice this, and
// 10 less again while the dial's knob is there.
const LINE = 10;
const COL_W = BODY_W - RING - 18;

const GOAL = 4;
const TICK_MS = 100;
// How long the button has to be held to abandon a block. LVGL's own long press
// is 400 ms, which a slow, firm tap can reach.
const HOLD_MS = 1000;

const BG = "#0B1622";
const INK = "#F0F4F8";
const DIM = "#64798C";
const RAISED = "#22303E";
const CARD = "#101E2C";
const ACTIVE = "#1D3A57";

const PHASE_COLOR = { idle: DIM, focus: "#FF7043", break: "#4CAF50" };
const PHASE_NAME = { idle: "Ready", focus: "Focus", break: "Break" };

const SCREENS = ["timer", "log", "settings"];
// Icons the firmware's fonts carry, by name.
const ICON = { timer: lv.symbol.play, log: lv.symbol.list, settings: lv.symbol.settings };

// ---------------------------------------------------------------- settings

const DIR = "/focus";
const SETTINGS = DIR + "/settings.json";

// What the two pickers offer, in minutes, and the range the ring on the timer
// screen can dial a focus block to. The store keeps lengths in milliseconds,
// so __focus.do("set", { focusMs: 10000 }) can ask for a block short enough to
// test with; a length the screen could not have produced is never written to
// storage.
const FOCUS_MIN = [15, 20, 25, 30, 45, 50];
const BREAK_MIN = [3, 5, 10];
const DIAL_MIN = 1;
const DIAL_MAX = 60;
const dialable = m => Number.isInteger(m) && m >= DIAL_MIN && m <= DIAL_MAX;
const FOCUS_OPTIONS = FOCUS_MIN.map(m => m + " min");
const BREAK_OPTIONS = BREAK_MIN.map(m => m + " min");

const MIN_BRIGHTNESS = 5;
const clampBrightness = n => Math.min(100, Math.max(MIN_BRIGHTNESS, Math.round(n)));

// Until a brightness is chosen, the app keeps the level the board started it at.
const DEFAULTS = {
  focusMs: 25 * 60000,
  breakMs: 5 * 60000,
  autoBreak: true,
  dim: false,
  brightness: clampBrightness(sys.backlight()),
};

// The time label is mm:ss, so a block stops short of a third minute digit.
const MAX_BLOCK_MS = 99 * 60000 + 59000;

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
  if (dialable(file.focusMin)) cfg.focusMs = file.focusMin * 60000;
  if (BREAK_MIN.includes(file.breakMin)) cfg.breakMs = file.breakMin * 60000;
  if (typeof file.autoBreak === "boolean") cfg.autoBreak = file.autoBreak;
  if (typeof file.dim === "boolean") cfg.dim = file.dim;
  if (Number.isFinite(file.brightness)) cfg.brightness = clampBrightness(file.brightness);
  return cfg;
}

// The file's shape: lengths in minutes, and only ones the screen offers. A
// test length leaves the last real choice in place.
function toFile(cfg, prev) {
  const f = cfg.focusMs / 60000, b = cfg.breakMs / 60000;
  return {
    focusMin: dialable(f) ? f : prev.focusMin,
    breakMin: BREAK_MIN.includes(b) ? b : prev.breakMin,
    autoBreak: cfg.autoBreak,
    dim: cfg.dim,
    brightness: cfg.brightness,
  };
}

const boot = readSettings();
let stored = toFile(boot, {});

// write() and append() do not create a missing directory; they return false.
function ensureDir() {
  if (!fs.isDir(DIR)) fs.mkdir(DIR);
}

function writeSettings() {
  stored = toFile(store.get().cfg, stored);
  let ok = false;
  try {
    if (fs.available()) {
      ensureDir();
      ok = fs.write(SETTINGS, JSON.stringify(stored));
    }
  } catch (e) {
    console.log("focus: writing " + SETTINGS + " threw (" + e + ")");
  }
  console.log("focus: settings " + (ok ? "saved " : "not saved ") + JSON.stringify(stored));
}

// A slider reports every step of a drag, so the write waits for the changes to
// stop instead of following them: one timer, put off by each change.
const SAVE_MS = 600;
let savePending = false;
const saveTimer = lv.timer(SAVE_MS, () => {
  savePending = false;
  writeSettings();
}, { once: true });
saveTimer.stop();

function saveSoon() {
  savePending = true;
  saveTimer.restart();
}

// Leaving the app inside that wait would lose the change. Firmware older than
// sys.onExit() has no way to tell an app, and there the change is lost.
if (sys.onExit) sys.onExit(() => {
  if (!savePending) return;
  savePending = false;
  saveTimer.stop();
  writeSettings();
});

// What the last render put on the time label, which cannot be read back from
// the board.
const drawn = { time: "" };

// The last press on the main button, as the handlers saw it: how long the
// finger was down, and whether the hold ended the block. A finger is the only
// thing that can produce these.
let lastPress = null;

function backlight(level) {
  if (level !== sys.backlight()) sys.backlight(level);
}

// Dimmed only while a focus block is actually counting, so a pause, a break or
// the end of the block brings the panel back without anyone asking.
function light(s) {
  // The pulse owns the backlight until it finishes, and finishes by calling this.
  if (pulseTimer) return;
  const dimmed = s.cfg.dim && s.phase === "focus" && s.running;
  backlight(dimmed ? Math.max(MIN_BRIGHTNESS, Math.round(s.cfg.brightness * 0.3)) : s.cfg.brightness);
}

// The board has no speaker, so the end of a block is three flashes of the
// backlight. The way out is not "restore what was there" but light(), which
// works the level out again from the settings, since they may have changed.
const PULSE_MS = 180;
const PULSE_STEPS = 6;
let pulseTimer = null;

function pulse() {
  if (pulseTimer) pulseTimer.stop();
  let step = 0;
  const beat = () => {
    if (step < PULSE_STEPS) {
      backlight(step % 2 ? MIN_BRIGHTNESS : 100);
      step++;
      return;
    }
    pulseTimer.stop();
    pulseTimer = null;
    light(store.get());
    console.log("focus: pulse over, backlight " + sys.backlight());
  };
  pulseTimer = lv.timer(PULSE_MS, beat);
  beat();
}

// ---------------------------------------------------------------- the log

// One JSON line per block that ended: {"n":12,"kind":"focus","ms":1500000}.
// `n` numbers every entry for the life of the card and is the row's key, so it
// lives in its own file and survives the log being cleared. An entry made
// while the board knew the time has `at` as well, in epoch milliseconds; the
// number stays what orders the rows, because a board that was never online
// has no time to give.
const LOG = DIR + "/log.jsonl";
const FRESH = LOG + ".new";
const COUNT = DIR + "/count.json";
const LOG_CAP = 30;

// How many lines the file holds. append() is the only way to grow a file and
// nothing can trim one, so once it reaches twice the cap it is written out
// again from the entries in memory.
let logLines = 0;
// A log that is there and could not be read this time may be read the next time.
// So until the app starts again it is only added to, never rewritten or removed.
let logUnread = false;

// A count taken from a file has to be one that adding 1 to still changes: past
// 2^53 it does not, and every later entry would share a number and never be
// written. The ceiling is far below that and far above any real card.
const MAX_COUNT = 1e9;
const wholeNumber = v => (Number.isInteger(v) && v >= 0 && v <= MAX_COUNT ? v : 0);

// A time from a file is taken only if it is one: past 2026, as sys.time() is.
const dated = (e, at) => (Number.isFinite(at) && at >= 1767225600000 ? { ...e, at } : e);

const validEntry = e =>
  e && typeof e === "object" && wholeNumber(e.n) > 0 &&
  (e.kind === "focus" || e.kind === "abandoned") &&
  Number.isFinite(e.ms) && e.ms >= 0 && e.ms <= MAX_BLOCK_MS;

function readLog() {
  const out = { log: [], seq: 0, done: 0, repair: false };
  if (!fs.available()) return out;

  let raw = null;
  try {
    raw = fs.read(LOG);
    // A card with an error gives null for a file it could not read to the end.
    if (raw === null && fs.exists(LOG)) {
      logUnread = true;
      console.log("focus: " + LOG + " could not be read this time, and is left as it is");
    }
  } catch (e) {
    // Past the read cap a file can never be read again, and appending to it
    // would only make it longer.
    console.log("focus: " + LOG + " is unreadable (" + e + "), starting a new one");
    try { fs.remove(LOG); } catch (e2) { console.log("focus: and it could not be removed (" + e2 + ")"); }
    raw = null;
  }

  if (raw) {
    const entries = [];
    for (const line of raw.split("\n")) {
      if (!line.trim()) continue;
      logLines++;
      let e = null;
      try { e = JSON.parse(line); } catch (err) { e = null; }
      if (validEntry(e)) entries.push(dated({ n: e.n, kind: e.kind, ms: e.ms }, e.at));
      else out.repair = true;
    }
    // The last line for a number wins, so keys stay unique whatever the file holds.
    const taken = {};
    for (let i = entries.length - 1; i >= 0 && out.log.length < LOG_CAP; i--) {
      if (taken[entries[i].n]) { out.repair = true; continue; }
      taken[entries[i].n] = true;
      out.log.unshift(entries[i]);
    }
    // A torn last line would swallow the next append, and an overlong file is
    // work on every start.
    if (!raw.endsWith("\n") || logLines > LOG_CAP * 2) out.repair = true;
  }

  let count = null;
  try {
    const text = fs.read(COUNT);
    count = text ? JSON.parse(text) : null;
  } catch (e) {
    console.log("focus: " + COUNT + " is unreadable (" + e + ")");
  }
  const counted = count && typeof count === "object" && !Array.isArray(count);
  out.seq = counted ? wholeNumber(count.seq) : 0;
  for (const e of out.log) if (e.n > out.seq) out.seq = e.n;
  out.done = counted && Number.isInteger(count.done) && count.done >= 0 && count.done <= MAX_COUNT
    ? count.done
    : out.log.filter(e => e.kind === "focus").length;
  return out;
}

// The new file is written beside the log and then moved over it, because a
// write that a full card refuses has emptied the file by then. fs.rename()
// replaces nothing, hence the remove. Firmware older than fs.rename() can only
// write over the log itself.
function rewriteLog() {
  const log = store.get().log;
  const text = log.map(e => JSON.stringify(e) + "\n").join("");
  let ok = false;
  if (fs.rename) {
    ok = fs.write(FRESH, text) && (!fs.exists(LOG) || fs.remove(LOG)) && fs.rename(FRESH, LOG);
    if (!ok && fs.exists(FRESH)) fs.remove(FRESH);
    // The log went and its replacement did not arrive.
    if (!ok && !fs.exists(LOG)) ok = fs.write(LOG, text);
  } else {
    ok = fs.write(LOG, text);
  }
  if (ok) logLines = log.length;
  return ok;
}

function persistEntry(e) {
  let ok = false;
  try {
    if (fs.available()) {
      ensureDir();
      if (logLines >= LOG_CAP * 2 && !logUnread) {
        ok = rewriteLog();
      } else {
        ok = fs.append(LOG, JSON.stringify(e) + "\n");
        if (ok) logLines++;
      }
      fs.write(COUNT, JSON.stringify({ seq: store.get().seq, done: store.get().done }));
    }
  } catch (err) {
    console.log("focus: writing " + LOG + " threw (" + err + ")");
  }
  console.log("focus: log " + (ok ? "appended " : "not written ") + JSON.stringify(e));
}

function removeLog() {
  let ok = false;
  try {
    // An empty file reads back as no entries, so it will do if remove() will not.
    if (fs.available()) ok = !fs.exists(LOG) || fs.remove(LOG) || fs.write(LOG, "");
  } catch (err) {
    console.log("focus: removing " + LOG + " threw (" + err + ")");
  }
  if (ok) { logLines = 0; logUnread = false; }
  console.log("focus: log " + (ok ? "file removed" : "file not removed"));
}

const bootLog = readLog();

// ---------------------------------------------------------------- the store

// While a block runs, `endAt` (in sys.uptime() milliseconds) is the truth and
// `left` is stale; while it is paused or idle, `left` is the truth. Nothing
// counts ticks, so a late timer costs a late repaint and never a wrong time.
const START = {
  screen: "timer",
  phase: "idle",
  running: false,
  // A break that has not begun: with auto-start off it sits at its full length
  // until tapped, which is not the same thing as a break that was paused.
  waiting: false,
  endAt: 0,
  left: boot.focusMs,
  total: boot.focusMs,
  done: bootLog.done,
  seq: bootLog.seq,
  log: bootLog.log,
  cfg: boot,
};

const leftAt = (s, now) => (s.running ? Math.max(0, s.endAt - now) : s.left);

const toIdle = s => ({
  ...s, phase: "idle", running: false, waiting: false, endAt: 0,
  left: s.cfg.focusMs, total: s.cfg.focusMs,
});

const withEntry = (s, kind, ms, at) => ({
  ...s, seq: s.seq + 1, log: [...s.log, dated({ n: s.seq + 1, kind, ms }, at)].slice(-LOG_CAP),
});

function mergeSettings(cfg, arg) {
  if (!arg || typeof arg !== "object") return cfg;
  const next = { ...cfg };
  for (const k of ["focusMs", "breakMs"]) {
    if (Number.isFinite(arg[k]) && arg[k] >= 1000 && arg[k] <= MAX_BLOCK_MS) next[k] = Math.round(arg[k]);
  }
  for (const k of ["autoBreak", "dim"]) {
    if (typeof arg[k] === "boolean") next[k] = arg[k];
  }
  if (Number.isFinite(arg.brightness)) next.brightness = clampBrightness(arg.brightness);
  return Object.keys(next).some(k => next[k] !== cfg[k]) ? next : cfg;
}

// Returns the same object when the action changes nothing, which is how
// dispatch() tells a transition from a no-op.
function reduce(s, type, arg, now, at) {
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
      return { ...s, running: true, waiting: false, endAt: now + s.left };

    case "abandon":
      if (s.phase === "idle") return s;
      // Only focus time is worth a row; walking away from a break is not news.
      return toIdle(s.phase === "focus" ? withEntry(s, "abandoned", s.total - leftAt(s, now), at) : s);

    case "expire":
      if (!s.running || now < s.endAt) return s;
      if (s.phase === "focus") {
        return {
          ...withEntry(s, "focus", s.total, at), phase: "break", done: s.done + 1,
          running: s.cfg.autoBreak, waiting: !s.cfg.autoBreak,
          total: s.cfg.breakMs, left: s.cfg.breakMs, endAt: now + s.cfg.breakMs,
        };
      }
      return toIdle(s);

    case "clearLog":
      return s.log.length ? { ...s, log: [] } : s;

    case "set": {
      const cfg = mergeSettings(s.cfg, arg);
      if (cfg === s.cfg) return s;
      // A length changed mid-block applies to the next block, not this one. A
      // break still waiting for its tap has not begun, so it takes the new length.
      if (s.phase === "idle") return toIdle({ ...s, cfg });
      if (s.waiting) return { ...s, cfg, left: cfg.breakMs, total: cfg.breakMs };
      return { ...s, cfg };
    }
  }
  return s;
}

const brief = (s, now) =>
  s.phase + (s.waiting ? "/waiting" : s.phase !== "idle" && !s.running ? "/paused" : "") +
  " left=" + leftAt(s, now) + " done=" + s.done + " screen=" + s.screen;

// createStore() and useStore() are the ones in docs/ui-runtime.md.
function createStore(reduce, state) {
  const listeners = new Set();
  return {
    get: () => state,
    dispatch(action) {
      const next = reduce(state, action);
      if (Object.is(next, state)) return;
      state = next;
      for (const hear of [...listeners]) hear(state);
    },
    subscribe(hear) {
      listeners.add(hear);
      return () => { listeners.delete(hear); };
    },
  };
}

function useStore(store) {
  const [state, setState] = useState(store.get());
  useEffect(() => {
    setState(store.get());            // it may have changed since the render
    return store.subscribe(setState);
  }, [store]);
  return state;
}

const store = createStore((s, [type, arg, now, at]) => reduce(s, type, arg, now, at), START);

// What time it is, or null on a board that has not been told, and on firmware
// older than sys.time(). Durations never use it: it jumps when the time arrives.
const wallTime = () => (sys.time ? sys.time() : null);

// `quiet` is for the brightness slider, which would otherwise print a line for
// every step of a drag; the settings write that follows reports where it ended.
function dispatch(type, arg, quiet) {
  const now = sys.uptime();
  const prev = store.get();
  store.dispatch([type, arg, now, wallTime()]);
  const next = store.get();
  if (next === prev) {
    if (!quiet) console.log("focus: " + type + " ignored, still " + brief(prev, now));
    return false;
  }
  if (!quiet) console.log("focus: " + type + " " + brief(prev, now) + " -> " + brief(next, now));
  if (type === "expire") pulse();
  light(next);
  if (next.cfg !== prev.cfg) saveSoon();
  if (next.seq !== prev.seq) persistEntry(next.log[next.log.length - 1]);
  if (type === "clearLog") removeLog();
  return true;
}

// ---------------------------------------------------------------- debug hook

// Function refs for the widgets worth measuring from the REPL. They are created
// once, because a ref whose identity changes is detached and attached again on
// every render.
const seen = {};
const mark = {};
for (const name of ["body", "ring", "clock", "bar", "button", "roller", "dropdown",
                    "checkbox", "switch", "slider", "list", "clear", ...SCREENS.map(n => "nav_" + n)]) {
  mark[name] = w => { seen[name] = w; };
}

globalThis.__focus = {
  dump() {
    const now = sys.uptime(), state = store.get();
    return {
      screen: state.screen,
      phase: state.phase,
      running: state.running,
      waiting: state.waiting,
      remainingMs: leftAt(state, now),
      time: drawn.time,
      backlight: sys.backlight(),
      pulsing: pulseTimer !== null,
      lastPress,
      totalMs: state.total,
      blocks: state.done,
      goal: GOAL,
      logLength: state.log.length,
      logFileLines: logLines,
      seq: state.seq,
      settings: { ...state.cfg },
      stored: { ...stored },
      savePending,
      storage: fs.available(),
      uptime: now,
    };
  },
  do(action, arg) {
    dispatch(action, arg);
    return this.dump();
  },
  log() {
    return store.get().log.map(e => ({ ...e }));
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

function Nav({ screen }) {
  const step = ((S.h - 6) / SCREENS.length) | 0;
  return (
    <box w={NAV_W} h={S.h} align="top-left">
      {SCREENS.map((name, i) => (
        <button key={name} ref={mark["nav_" + name]} w={NAV_W - 6} h={step - 4} align="top-left" x={3} y={5 + i * step}
                bg={name === screen ? ACTIVE : RAISED} color={name === screen ? INK : DIM}
                font={16} text={ICON[name]} onClick={() => dispatch("screen", name)} />
      ))}
    </box>
  );
}

// Montserrat's digits are not all one width (a 1 is about half a 0 at this
// size), so a centred label would shift sideways every second. fixedDigits
// gives each digit the room of the widest, and the label keeps its width.
function Clock({ text }) {
  return <label ref={mark.clock} align="center" font={40} color={INK} fixedDigits text={text} />;
}

function TimerScreen({ s, left }) {
  // Holding the button abandons the block, and that must not be reachable by a
  // slow tap. So the hold is a timer of its own, started by the press and
  // stopped by the release, and LVGL's 400 ms long press only changes the hint.
  // LVGL still sends a click when the finger lifts, so a hold that did abandon
  // has to claim it; the record is made afresh as each press starts, so a press
  // that slid away cannot swallow the next tap.
  const press = useRef({ at: 0, held: false });
  const hold = useRef(null);
  const [arming, setArming] = useState(false);

  useEffect(() => {
    const t = lv.timer(HOLD_MS, () => {
      const p = press.current;
      if (store.get().phase !== "idle") p.held = dispatch("abandon");
      setArming(false);
    }, { once: true });
    t.stop();
    hold.current = t;
    return () => t.stop();
  }, []);

  const onPress = () => {
    press.current = { at: sys.uptime(), held: false };
    setArming(false);
    if (hold.current) hold.current.restart();
  };
  const onLongPress = () => setArming(true);
  const onRelease = () => {
    if (hold.current) hold.current.stop();
    setArming(false);
  };
  const onClick = () => {
    const p = press.current;
    lastPress = { ms: sys.uptime() - p.at, abandoned: p.held };
    if (!p.held) dispatch("toggle");
  };

  const idle = s.phase === "idle";
  const paused = !idle && !s.running && !s.waiting;
  const inSet = s.done ? ((s.done - 1) % GOAL) + 1 : 0;

  return (
    <box ref={mark.body} w={BODY_W} h={S.h} align="top-left" x={NAV_W}>
      {/* While nothing is running the ring is a dial: one turn is an hour, and
          dragging the knob sets the focus length in whole minutes. Starting a
          block takes the knob away, which also stops the arc answering touch,
          and the same arc shows the time left in the colour of the phase. */}
      <arc ref={mark.ring} w={RING} h={RING} align="left-mid" x={6} knob={idle}
           arcWidth={LINE} indicatorColor={idle ? null : PHASE_COLOR[s.phase]}
           range={idle ? [DIAL_MIN, DIAL_MAX] : [0, 1000]} rotation={270} angles={[0, 360]}
           value={idle ? Math.min(DIAL_MAX, Math.max(DIAL_MIN, Math.round(s.cfg.focusMs / 60000)))
                       : Math.round((left * 1000) / s.total)}
           onChange={e => dispatch("set", { focusMs: e.value * 60000 }, true)}>
        <Clock text={drawn.time} />
      </arc>

      <box w={COL_W} h={S.h - CORNER} align="top-right" x={-6}>
        <led w={14} h={14} align="top-left" x={2} y={11}
             color={PHASE_COLOR[s.phase]} value brightness={s.running ? 255 : 80} />
        <label align="top-left" x={24} y={8} font={16} color={idle ? INK : PHASE_COLOR[s.phase]}
               text={paused ? "Paused" : PHASE_NAME[s.phase]} />
        <label align="top-left" x={2} y={36} font={14} color={DIM}
               text={inSet + " of " + GOAL + " done"} />
        <bar ref={mark.bar} w={COL_W - 4} h={8} align="top-left" x={2} y={58}
             range={[0, GOAL]} value={inSet} />
        <label align="top-left" x={2} y={72} font={14} color={DIM}
               text={idle ? "Drag the ring" : arming ? "Keep holding" : "Hold to stop"} />
        <button ref={mark.button} w={COL_W} h={36} align="bottom-left"
                bg={ACTIVE} color={INK} font={16}
                text={idle || s.waiting ? "Start" : s.running ? "Pause" : "Resume"}
                onPress={onPress} onLongPress={onLongPress} onRelease={onRelease}
                onClick={onClick} />
      </box>
    </box>
  );
}

function Confirm({ count, onYes, onNo }) {
  return (
    <obj w={200} h="content" align="center" x={-14} bg={CARD} border={1} borderColor="#2A4258"
         radius={10} pad={12} flex="column" flexAlign={["center", "center"]} scroll={false}>
      <label w="100%" font={16} color={INK}
             text={"Clear " + count + (count === 1 ? " entry?" : " entries?")} />
      <box w="100%" flex="row" flexAlign={["evenly", "center"]}>
        <button w={72} h={34} bg="#7A2E2E" color={INK} text="Clear" onClick={onYes} />
        <button w={72} h={34} bg={RAISED} color={INK} text="Keep" onClick={onNo} />
      </box>
    </obj>
  );
}

// When an entry was made: the time of day if that was today, or else the month
// and the day, and nothing for an entry that has no time or on a board that
// does not know today's.
function when(e, today) {
  if (!e.at || today === null) return "";
  const d = new Date(e.at), t = new Date(today);
  const same = d.getFullYear() === t.getFullYear() && d.getMonth() === t.getMonth() && d.getDate() === t.getDate();
  return same ? two(d.getHours()) + ":" + two(d.getMinutes()) : two(d.getMonth() + 1) + "-" + two(d.getDate());
}

// The columns of a log row: its number, what became of the block, how long it
// ran, and when. The widths add up to 100%, which is why the row has no gap.
// They are measured for the 188 pixels a row has inside: "#999" is 37 wide,
// "stopped" 61, a duration 39 and a date 41. A text that outgrows its column
// ends in dots, where without a height it would wrap and make its row higher.
function LogRow({ e, today }) {
  const column = { h: 16, longMode: "dots", color: e.kind === "focus" ? INK : DIM };
  return (
    <row gap={0}>
      <label {...column} w="21%" fixedDigits text={"#" + e.n} />
      <label {...column} w="33%" text={e.kind === "focus" ? "focus" : "stopped"} />
      <label {...column} w="21%" textAlign="right" fixedDigits text={mmss(e.ms)} />
      <label {...column} w="25%" textAlign="right" fixedDigits text={when(e, today)} />
    </row>
  );
}

function LogScreen({ s }) {
  const [asking, setAsking] = useState(false);
  const rows = useMemo(() => [...s.log].reverse(), [s.log]);
  const confirming = asking && rows.length > 0;
  const today = wallTime();

  // The button and the three things that can fill the body come and go, so
  // each carries a key: without one they are matched by position, and the list
  // would be torn down and rebuilt whenever the button beside it appeared.
  return (
    <box ref={mark.body} w={BODY_W} h={S.h} align="top-left" x={NAV_W}>
      <label align="top-left" x={8} y={6} font={20} color={INK} text="Log" />
      <label align="top-left" x={56} y={11} font={14} color={DIM}
             text={s.done + (s.done === 1 ? " block done" : " blocks done")} />

      {rows.length > 0 && !confirming && (
        <button key="clear" ref={mark.clear} w={60} h={26} align="top-right" x={-8} y={4}
                bg={RAISED} color={INK} font={14} text="Clear" onClick={() => setAsking(true)} />
      )}

      {confirming ? (
        <Confirm key="confirm" count={rows.length}
                 onYes={() => { dispatch("clearLog"); setAsking(false); }}
                 onNo={() => setAsking(false)} />
      ) : rows.length > 0 ? (
        // Stops short of the corner button rather than running a row under it.
        <list key="list" ref={mark.list} w={BODY_W - CORNER - 8} h={S.h - 40}
              align="bottom-left" x={6} y={-4} bg={CARD} border={0} radius={8}>
          {rows.map(e => (
            <LogRow key={e.n} e={e} today={today} />
          ))}
        </list>
      ) : (
        <label key="empty" align="top-left" x={8} y={44} w={BODY_W - CORNER - 16} font={14} color={DIM}
               text="No entries. Start a block on the timer screen and it is listed here when it ends." />
      )}
    </box>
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
    <box ref={mark.body} w={BODY_W} h={S.h} align="top-left" x={NAV_W}>
      <label align="top-left" x={8} y={6} font={14} color={DIM}
             text={caption("Focus", FOCUS_MIN, cfg.focusMs)} />
      <roller ref={mark.roller} w={84} h={94} align="top-left" x={8} y={26}
              options={FOCUS_OPTIONS} value={nearest(FOCUS_MIN, cfg.focusMs / 60000)}
              onChange={e => dispatch("set", { focusMs: FOCUS_MIN[e.value] * 60000 })} />

      <label align="top-left" x={RIGHT} y={12} font={14} color={DIM}
             text={caption("Break", BREAK_MIN, cfg.breakMs)} />
      <dropdown ref={mark.dropdown} w={84} align="top-right" x={-8} y={4}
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
    </box>
  );
}

function App() {
  const s = useStore(store);
  // Holds the second last drawn. Writing the same second again is a no-op, so
  // the tree is rendered once a second however often the timer below fires.
  const [, setBeat] = useState(0);

  useInterval(() => {
    const left = store.get().endAt - sys.uptime();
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
light(store.get());
if (bootLog.repair) {
  try {
    ensureDir();
    console.log("focus: log file rewritten with " + store.get().log.length + " entries: " + rewriteLog());
  } catch (e) {
    console.log("focus: rewriting " + LOG + " threw (" + e + ")");
  }
}
render(<App />);

console.log("focus: up, " + brief(store.get(), sys.uptime()));
