// focus.test.mjs: the Focus app's own tests, run on the PC.
//
//   node examples/focus/focus.test.mjs
//
// It evaluates focus.js beside it, the built file that gets pushed, exactly as the
// board would, against the fake `lv` in lv-mock.mjs, a clock the test steps by
// hand, and an fs that can be told to fail. So it covers the cases a board
// makes awkward or impossible to stage: no storage, a write that is refused, a
// read that throws, a counter file holding a number nothing should hold.
//
// Everything is driven through the hook the app publishes for that purpose,
// globalThis.__focus, which goes through the same reducer as the buttons. What
// this cannot show is anything that needs the panel: how the screens look, and
// what a finger on the dial or a real long press does.

import { readFileSync } from "node:fs";
import { makeLv, makeFs, makeSys } from "../../tools/lv-mock.mjs";

const SRC = readFileSync(new URL("./focus.js", import.meta.url), "utf8");

let passed = 0, failed = 0;
const failures = [];

function test(name, fn) {
  return Promise.resolve()
    .then(fn)
    .then(() => { passed++; })
    .catch(e => { failed++; failures.push([name, e]); });
}

function eq(actual, expected, what) {
  const a = typeof actual === "string" ? actual : JSON.stringify(actual);
  const b = typeof expected === "string" ? expected : JSON.stringify(expected);
  if (a !== b) throw new Error(`${what || "value"}:\n  expected: ${b}\n  actual:   ${a}`);
}

function ok(cond, what) {
  if (!cond) throw new Error(what || "expected true");
}

const settle = () => new Promise(r => setImmediate(r));

const LOG = "/focus/log.jsonl";
const COUNT = "/focus/count.json";
const SETTINGS = "/focus/settings.json";
const TICK_MS = 100;
const STEP_MS = 10;

// Starts the app. `files` seeds the memory fs and `fsOver` replaces methods of
// it, which is how a test takes storage away or makes one call fail.
async function boot({ files = {}, storage = () => {}, clock = null } = {}) {
  const env = makeLv();

  const dirs = Object.keys(files).some(p => p.startsWith("/focus/")) ? { "/focus": [] } : {};
  const fs = makeFs(files, dirs);
  storage(fs);

  const lines = [], errors = [];
  const con = {
    log: (...a) => lines.push(a.join(" ")),
    error: (...a) => errors.push(a.map(String).join(" ")),
  };

  const levels = [];
  const board = makeSys({ uptime: env.uptime, battery: () => null });
  if (clock !== null) board.clockSet(clock);
  const sys = {
    ...board,
    backlight: (...args) => {
      if (args.length) levels.push(args[0]);
      return board.backlight(...args);
    },
  };

  new Function("lv", "fs", "sys", "console", SRC)(env.lv, fs, sys, con);
  await settle();

  const find = (tag, w = env.screen, out = []) => {
    for (const k of w.kids) { if (k.tag === tag) out.push(k); find(tag, k, out); }
    return out;
  };

  const run = env.advance;

  return {
    env, fs, lines, errors, levels, find, run,
    // The switch to another app, as the board makes it.
    leave: () => board.nextApp(),
    // The time arriving from the network, or changing.
    clockSet: board.clockSet,
    hook: globalThis.__focus,
    // Moves the clock with no timer firing: a finger held down, or a UI task
    // that stalled.
    wait: env.wait,
    // One whole focus block and its break. A timer fires up to one period after
    // the moment it is due, hence the margin on each.
    block: async (focusMs, breakMs) => {
      globalThis.__focus.do("start");
      await run(focusMs + 2 * TICK_MS);
      await run(breakMs + 2 * TICK_MS);
    },
    // The main button on the timer screen: the only one in the right-hand column.
    button: () => find("button").find(b => b.handlers.release),
    tickTimers: () => [...env.timers].filter(t => !t.stopped && t.ms === TICK_MS).length,
  };
}

const entry = (n, kind = "focus", ms = 60000) => JSON.stringify({ n, kind, ms }) + "\n";

// ---------------------------------------------------------------- tests

const tests = [];
const it = (name, fn) => tests.push([name, fn]);

it("with no storage it starts on defaults, runs a block, and says what it could not save", async () => {
  const b = await boot({ storage: fs => fs.unmount() });
  const d = b.hook.dump();
  eq([d.settings.focusMs, d.settings.breakMs, d.storage], [1500000, 300000, false], "defaults");

  b.hook.do("set", { brightness: 40 });
  await b.run(1000);
  eq(b.hook.dump().settings.brightness, 40, "the change still applies in memory");
  ok(b.lines.some(l => l.includes("settings not saved")), "and is reported as not saved");

  b.hook.do("set", { focusMs: 2000, breakMs: 1000 });
  await b.block(2000, 1000);
  eq(b.hook.dump().blocks, 1, "the block completed");
  ok(b.lines.some(l => l.includes("log not written")), "its entry is reported as not written");
  eq(b.errors, [], "errors");
});

it("a write that returns false is reported, not thrown", async () => {
  const b = await boot({ storage: fs => { fs.fail("write"); fs.fail("append"); fs.fail("mkdir"); } });
  b.hook.do("set", { dim: true });
  await b.run(1000);
  ok(b.lines.some(l => l.includes("settings not saved")), "says not saved");
  eq(b.errors, [], "errors");
});

it("a read that throws at start is survived with defaults", async () => {
  const b = await boot({ storage: fs => fs.fail("read", { error: new TypeError("boom") }) });
  ok(b.hook, "the app is up");
  eq(b.hook.dump().settings.focusMs, 1500000, "default focus length");
  eq(b.errors, [], "errors");
});

it("a setting changed just before the app is left is written on the way out", async () => {
  const a = await boot();
  await a.run(1000);
  a.hook.do("set", { brightness: 40 });
  eq([a.fs.files[SETTINGS], a.hook.dump().savePending], [undefined, true], "the change is waiting");
  a.leave();
  eq(JSON.parse(a.fs.files[SETTINGS]).brightness, 40, "leaving wrote it");
  eq(a.hook.dump().savePending, false, "and nothing is waiting");
  const written = a.lines.filter(l => l.startsWith("focus: settings saved")).length;
  await a.run(2000);
  eq(a.lines.filter(l => l.startsWith("focus: settings saved")).length, written, "the timer does not write it again");

  const b = await boot();
  await b.run(1000);
  b.leave();
  eq(b.fs.files[SETTINGS], undefined, "leaving with nothing changed writes nothing");
  eq([a.errors, b.errors], [[], []], "errors");
});

it("settings survive a restart, and a bad field costs only itself", async () => {
  const a = await boot();
  await a.run(1000);
  eq([a.fs.files[SETTINGS], a.hook.dump().savePending], [undefined, false], "nothing is written before a setting changes");
  a.hook.do("set", { focusMs: 22 * 60000, breakMs: 10 * 60000, autoBreak: false, dim: true, brightness: 40 });
  eq(a.hook.dump().savePending, true, "a change is waiting to be written");
  await a.run(1000);
  eq(a.hook.dump().savePending, false, "and then is not");
  eq(a.fs.files[SETTINGS], '{"focusMin":22,"breakMin":10,"autoBreak":false,"dim":true,"brightness":40}', "the file");

  const b = await boot({ files: { ...a.fs.files } });
  eq(b.hook.dump().settings, a.hook.dump().settings, "restored");

  const c = await boot({ files: { [SETTINGS]: '{"focusMin":61,"breakMin":10,"dim":"yes","brightness":250}' } });
  eq(c.hook.dump().settings, { focusMs: 1500000, breakMs: 600000, autoBreak: true, dim: false, brightness: 100 },
     "out-of-range minutes and a wrong type fall back, the good field and a clamped one hold");
});

it("a test length the screen cannot produce is never written", async () => {
  const b = await boot({ files: { [SETTINGS]: '{"focusMin":45,"breakMin":10}' } });
  b.hook.do("set", { focusMs: 10000, breakMs: 5000 });
  await b.run(1000);
  ok(b.fs.files[SETTINGS].includes('"focusMin":45,"breakMin":10'), "the file keeps the last real choice");
});

it("a burst of changes is written once, 600 ms after the last of them", async () => {
  const b = await boot();
  let writes = 0;
  const write = b.fs.write;
  b.fs.write = (...args) => { writes++; return write(...args); };

  // A slider drag: five steps 100 ms apart.
  for (const v of [30, 35, 40, 45, 50]) { b.hook.do("set", { brightness: v }); await b.run(100); }
  eq(writes, 0, "writes during the burst");
  await b.run(400);
  eq(writes, 0, "writes 500 ms after the last change");
  await b.run(300);
  eq(writes, 1, "writes 800 ms after the last change");
  await b.run(3000);
  eq(writes, 1, "writes after that");
  ok(b.fs.files[SETTINGS].includes('"brightness":50'), "and it wrote where the drag ended");
});

it("set rejects lengths over 99:59 and accepts 99:59", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 1e12 });
  eq(b.hook.dump().settings.focusMs, 1500000, "1e12 ignored");
  b.hook.do("set", { focusMs: 5999001 });
  eq(b.hook.dump().settings.focusMs, 1500000, "one millisecond over ignored");
  b.hook.do("set", { focusMs: 5999000 });
  eq(b.hook.dump().settings.focusMs, 5999000, "99:59 accepted");
});

it("one tick timer while a block runs, none while it is paused", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 60000 });
  b.hook.do("start");
  await b.run(300);
  const counts = [];
  for (let i = 0; i < 10; i++) {
    b.hook.do("pause"); await b.run(200); counts.push(b.tickTimers());
    b.hook.do("resume"); await b.run(200); counts.push(b.tickTimers());
  }
  eq(counts.join(""), "01".repeat(10), "timers alive after each pause and each resume");
});

it("time comes from the clock, not from counting ticks", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 10000, breakMs: 4000 });
  b.hook.do("start");
  await b.run(200);

  // Three seconds pass with no tick at all, then one tick. A countdown that
  // took 100 ms off per tick would be three seconds behind here.
  b.wait(3000);
  await b.run(100);
  eq([b.hook.dump().remainingMs, b.hook.dump().time], [6700, "00:07"], "after the stall");

  b.wait(60000);
  await b.run(100);
  eq([b.hook.dump().phase, b.hook.dump().blocks], ["break", 1], "a long stall ends the block once");
  eq(b.lines.filter(l => l.includes("expire focus")).length, 1, "expire transitions logged");
});

it("a pause holds the time across screens", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 10000 });
  b.hook.do("start");
  await b.run(3200);
  b.hook.do("pause");
  const held = b.hook.dump().remainingMs;
  eq(held, 6800, "paused 3.2 s in");
  b.hook.do("screen", "log");
  await b.run(5000);
  b.hook.do("screen", "timer");
  await settle();
  eq(b.hook.dump().remainingMs, held, "nothing ran down while paused");
});

it("actions that are illegal in the current state change nothing", async () => {
  const b = await boot();
  const snap = () => {
    const d = b.hook.dump();
    return [d.phase, d.running, d.waiting, d.remainingMs, d.blocks, d.screen].join(",");
  };

  const idle = snap();
  for (const action of ["pause", "resume", "abandon", "expire", "nonsense", undefined]) b.hook.do(action);
  b.hook.do("screen", "nowhere");
  eq(snap(), idle, "while idle");

  b.hook.do("set", { focusMs: 60000 });
  b.hook.do("start");
  const running = snap();
  b.hook.do("start");
  b.hook.do("resume");
  b.hook.do("expire");
  eq(snap(), running, "while running");
  eq(b.errors, [], "errors");
});

it("a finished block becomes a break, then idle, with one log line and three flashes", async () => {
  const b = await boot({ files: { [SETTINGS]: '{"brightness":60}' } });
  b.hook.do("set", { focusMs: 2000, breakMs: 3000 });
  b.levels.length = 0;
  b.hook.do("start");
  await b.run(2200);
  eq(b.hook.dump().phase, "break", "phase after the focus block");
  eq(b.fs.files[LOG], entry(1, "focus", 2000), "the log file");
  eq(b.fs.files[COUNT], '{"seq":1,"done":1}', "the counters");

  // Six steps 180 ms apart, then back to what the settings ask for.
  await b.run(1200);
  eq(b.levels, [100, 5, 100, 5, 100, 5, 60], "the pulse, ending at the chosen brightness");
  eq(b.hook.dump().pulsing, false, "the pulse is over");

  await b.run(2000 + 1200);
  eq([b.hook.dump().phase, b.hook.dump().pulsing, b.hook.dump().backlight], ["idle", false, 60],
     "after the break and its pulse");
});

it("the board's own level is left alone until a setting asks for another", async () => {
  const b = await boot();
  eq([b.levels, b.hook.dump().backlight, b.hook.dump().settings.brightness], [[], 80, 80],
     "nothing written at launch, and the default brightness is the level the board starts at");
  b.hook.do("set", { brightness: 80 });
  eq(b.levels, [], "nor for a level it already has");
  b.hook.do("set", { brightness: 40 });
  eq([b.levels, b.hook.dump().backlight], [[40], 40], "one write for a new one");
});

it("the panel is dimmed only while a focus block is counting", async () => {
  const b = await boot({ files: { [SETTINGS]: '{"dim":true,"brightness":60}' } });
  b.hook.do("set", { focusMs: 60000 });
  b.hook.do("start");
  b.hook.do("pause");
  b.hook.do("resume");
  b.hook.do("abandon");
  eq(b.levels, [60, 18, 60, 18, 60], "at launch, start, pause, resume, abandon");
});

it("a setting changed while dimmed takes effect at once", async () => {
  const b = await boot({ files: { [SETTINGS]: '{"dim":true,"brightness":60}' } });
  b.hook.do("set", { focusMs: 60000 });
  b.hook.do("start");
  b.hook.do("set", { brightness: 50 });
  b.hook.do("set", { dim: false });
  b.hook.do("set", { dim: true });
  eq(b.levels, [60, 18, 15, 50, 15], "at launch, start, a new brightness, dimming off, dimming on");
});

it("an abandoned focus block is logged with its elapsed time; an abandoned break is not", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 60000, breakMs: 60000 });
  b.hook.do("start");
  await b.run(1500);
  b.hook.do("abandon");
  eq(b.fs.files[LOG], entry(1, "abandoned", 1500), "the abandoned block");

  b.hook.do("set", { focusMs: 1000 });
  b.hook.do("start");
  await b.run(1200);
  eq(b.hook.dump().phase, "break", "a finished block went to its break");
  await b.run(500);
  b.hook.do("abandon");
  eq(b.fs.files[LOG], entry(1, "abandoned", 1500) + entry(2, "focus", 1000), "abandoning the break added no line");
  eq([b.hook.dump().phase, b.hook.dump().blocks], ["idle", 1], "and did not count as a block");
});

it("with auto-start off the break waits, and takes a changed length until it begins", async () => {
  const b = await boot({ files: { [SETTINGS]: '{"autoBreak":false}' } });
  b.hook.do("set", { focusMs: 2000, breakMs: 5000 });
  b.hook.do("start");
  await b.run(2200);
  const d = b.hook.dump();
  eq([d.phase, d.running, d.waiting, d.time], ["break", false, true, "00:05"], "waiting break");
  b.hook.do("set", { breakMs: 600000 });
  await settle();
  eq(b.hook.dump().time, "10:00", "the waiting break took the new length");
  b.hook.do("toggle");
  eq([b.hook.dump().running, b.hook.dump().waiting], [true, false], "a tap begins it");
});

it("a new log row is added to the list and the old rows are kept", async () => {
  const b = await boot({ files: { [LOG]: entry(1) + entry(2) + entry(3), [COUNT]: '{"seq":3,"done":3}' } });
  b.hook.do("screen", "log");
  await settle();
  const list = b.find("list")[0];
  ok(list, "the log screen has a list");
  const before = list.kids.map(r => r.id);

  b.hook.do("set", { focusMs: 2000, breakMs: 1000 });
  b.hook.do("start");
  const deleted = b.env.stats.deleted;
  await b.run(2200);

  eq(b.find("list")[0].id, list.id, "the list widget survived");
  eq(list.kids.slice(1).map(r => r.id), before, "the old rows are the same widgets, below the new one");
  eq(list.kids[0].kids[0].props.text, "#4", "the new row is first");
  eq(b.env.stats.deleted - deleted, 0, "widgets deleted by the insert");
  const ns = b.hook.log().map(e => e.n);
  eq(new Set(ns).size, ns.length, "row numbers are unique");
});

it("the log is capped at 30 rows and the file is rewritten at 60 lines", async () => {
  const lines = n => Array.from({ length: n }, (_, i) => entry(i + 1)).join("");
  const a = await boot({ files: { [LOG]: lines(35) } });
  eq([a.hook.log()[0].n, a.hook.log().at(-1).n, a.hook.dump().seq], [6, 35, 35], "the last 30 of 35");
  eq(a.fs.files[LOG], lines(35), "a 35-line file is left alone");

  const b = await boot({ files: { [LOG]: lines(59) } });
  b.hook.do("set", { focusMs: 1000, breakMs: 1000 });
  for (let i = 0; i < 2; i++) await b.block(1000, 1000);
  eq(b.hook.dump().logFileLines, 30, "the append past 60 rewrote the file from memory");
  eq(b.fs.files[LOG].split("\n").length - 1, 30, "lines actually in the file");
  eq(Object.keys(b.fs.files).filter(p => p.startsWith(LOG)), [LOG], "and nothing is left beside it");

  // A card with no room: write() empties the file it was given and says no.
  const c = await boot({ files: { [LOG]: lines(59) } });
  c.hook.do("set", { focusMs: 1000, breakMs: 1000 });
  await c.block(1000, 1000);
  const before = c.fs.files[LOG];
  eq(before.split("\n").length - 1, 60, "60 lines, so the next entry rewrites");
  c.fs.write = path => { c.fs.files[path] = ""; return false; };
  await c.block(1000, 1000);
  eq(c.fs.files[LOG], before, "a rewrite the card refuses leaves the log as it was");
  eq(Object.keys(c.fs.files).filter(p => p.startsWith(LOG)), [LOG], "and takes away what it began");
  eq(c.errors, [], "errors");
});

it("a log row has four columns whose widths add up to the row", async () => {
  const b = await boot({ files: { [LOG]: entry(1, "focus", 1500000) + entry(2, "abandoned", 61000), [COUNT]: '{"seq":2,"done":1}' } });
  b.hook.do("screen", "log");
  await settle();
  const rows = b.find("row");
  eq(rows.map(r => r.kids.map(l => l.props.text)), [["#2", "stopped", "01:01", ""], ["#1", "focus", "25:00", ""]], "newest first");
  for (const r of rows) {
    eq([r.props.gap, "text" in r.props], [0, false], "a row has no gap and no caption");
    eq(r.kids.reduce((sum, l) => sum + parseInt(l.props.w), 0), 100, "the widths are all of it");
    eq(r.kids.map(l => [l.props.h, l.props.longMode]), Array(4).fill([16, "dots"]), "and no column can make its row higher");
    eq(r.kids.map(l => !!l.props.fixedDigits), [true, false, true, true], "the numbers are in line");
  }
});

it("an entry is dated when the board knows the time, and a row says when", async () => {
  const two = n => String(n).padStart(2, "0");
  const rows = b => { b.hook.do("screen", "log"); return settle().then(() => b.find("row").map(r => r.kids.map(l => l.props.text).filter(Boolean).join("  "))); };
  const noon = new Date(2027, 2, 14, 12, 0, 0).getTime();

  // No time yet: the entry is the one it always was.
  const a = await boot();
  a.hook.do("set", { focusMs: 1000, breakMs: 1000 });
  await a.block(1000, 1000);
  eq(a.fs.files[LOG], entry(1, "focus", 1000), "an entry made without the time has none");
  eq(await rows(a), ["#1  focus  00:01"], "and its row says none");

  // The time arrives, and the next entry has it.
  a.hook.do("screen", "timer");
  a.clockSet(noon);
  await a.block(1000, 1000);
  const second = JSON.parse(a.fs.files[LOG].trim().split("\n")[1]);
  ok(second.n === 2 && second.at >= noon && second.at < noon + 5000, "the next entry is dated: " + JSON.stringify(second));
  const at = new Date(second.at);
  eq(await rows(a), ["#2  focus  00:01  " + two(at.getHours()) + ":" + two(at.getMinutes()), "#1  focus  00:01"],
     "today's entry shows its time of day");

  // Read back on another day, and with a time in the file that is none.
  const files = { [LOG]: a.fs.files[LOG] + '{"n":3,"kind":"focus","ms":1000,"at":"noon"}\n' + '{"n":4,"kind":"focus","ms":1000,"at":5}\n' };
  const b = await boot({ files, clock: noon + 3 * 86400000 });
  eq(await rows(b), ["#4  focus  00:01", "#3  focus  00:01", "#2  focus  00:01  03-14", "#1  focus  00:01"],
     "an older entry shows its day, and a time that is none is dropped");
  const c = await boot({ files });
  eq(await rows(c), ["#4  focus  00:01", "#3  focus  00:01", "#2  focus  00:01", "#1  focus  00:01"],
     "and a board that does not know today's date shows neither");
  eq([a.errors, b.errors, c.errors], [[], [], []], "errors");
});

it("a damaged log loads what it can and is repaired", async () => {
  const b = await boot({ files: { [LOG]:
    entry(1, "focus", 1000) + "not json\n" + '{"n":2,"kind":"nap","ms":5}\n' +
    entry(3, "focus", 2000) + entry(3, "abandoned", 900) + '{"n":4,"kind":"fo' } });
  eq(b.hook.log().map(e => e.n + e.kind), ["1focus", "3abandoned"], "bad lines dropped, the last duplicate wins");
  eq(b.fs.files[LOG], entry(1, "focus", 1000) + entry(3, "abandoned", 900), "the torn last line is gone from the file");
  eq(b.errors, [], "errors");
});

it("a log too large to read is removed, and the app starts empty", async () => {
  const b = await boot({ files: { [LOG]: entry(1).repeat(10000) } });
  eq(b.hook.dump().logLength, 0, "no rows");
  ok(!(LOG in b.fs.files), "the unreadable file is gone, so appends do not grow it further");
  ok(b.lines.some(l => l.includes("is unreadable")), "and it says so");
  eq(b.errors, [], "errors");
});

it("a log that could not be read this time is left alone, and only added to", async () => {
  const old = entry(1) + entry(2);
  const b = await boot({ files: { [LOG]: old }, storage: fs => fs.fail("read", { path: LOG }) });
  eq(b.hook.dump().logLength, 0, "no rows, since nothing was read");
  eq(b.fs.files[LOG], old, "the file is as it was");
  ok(b.lines.some(l => l.includes("could not be read this time")), "and it says so");
  ok(!b.lines.some(l => l.includes("rewritten")), "nothing is repaired");
  b.hook.do("set", { focusMs: 2000, breakMs: 1000 });
  await b.block(2000, 1000);
  eq(b.hook.dump().blocks, 1, "a block completed");
  ok(b.fs.files[LOG].startsWith(old) && b.fs.files[LOG].length > old.length, "and its entry came behind what was there");
  eq(b.errors, [], "errors");
});

it("a count past 2^53 in storage does not stop numbering", async () => {
  const b = await boot({ files: {
    [COUNT]: '{"seq":9007199254740992,"done":9007199254740992}',
    [LOG]: '{"n":9007199254740992,"kind":"focus","ms":1000}\n' + entry(2, "focus", 1000),
  } });
  eq([b.hook.dump().seq, b.hook.dump().blocks], [2, 1], "fell back to what the log holds");
  b.hook.do("set", { focusMs: 1000, breakMs: 1000 });
  for (let i = 0; i < 2; i++) await b.block(1000, 1000);
  eq(b.hook.log().map(e => e.n), [2, 3, 4], "entries are numbered on");
  eq(b.fs.files[COUNT], '{"seq":4,"done":3}', "and written");
});

it("clearing removes the file, keeps the counters, and falls back when remove() refuses", async () => {
  const a = await boot({ files: { [LOG]: entry(1) + entry(2), [COUNT]: '{"seq":2,"done":2}' } });
  a.hook.do("clearLog");
  ok(!(LOG in a.fs.files), "the file is gone");
  eq([a.hook.dump().logLength, a.hook.dump().seq, a.hook.dump().blocks], [0, 2, 2], "rows cleared, counters kept");

  const b = await boot({ files: { [LOG]: entry(1) }, storage: fs => fs.fail("remove") });
  b.hook.do("clearLog");
  eq(b.fs.files[LOG], "", "the file is emptied instead");
  eq(b.hook.dump().logLength, 0, "rows cleared");
});

it("a one-second hold abandons and claims the click; a shorter press is a tap", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 60000 });
  b.hook.do("start");
  await b.run(200);

  const fire = event => b.env.fire(b.button(), event);

  // 600 ms: past LVGL's long press, short of the hold. The click lifts the finger.
  fire("press"); await b.run(450); fire("longpress"); await b.run(150); fire("click");
  eq([b.hook.dump().phase, b.hook.dump().running], ["focus", false], "a 600 ms press paused the block");
  await b.run(1000);
  eq(b.hook.dump().phase, "focus", "and the lift stopped the hold, which does not come later");

  fire("press"); await b.run(400); fire("longpress");
  eq(b.hook.dump().phase, "focus", "the long press alone does not abandon");
  await b.run(650);
  eq(b.hook.dump().phase, "idle", "the hold abandoned while the finger was down");
  fire("click");
  await settle();
  eq(b.hook.dump().phase, "idle", "the click on lift did not start a new block");
  eq(b.hook.dump().lastPress.abandoned, true, "and the press is recorded as the one that abandoned");

  fire("press"); fire("click");
  eq(b.hook.dump().phase, "focus", "the next tap starts normally");
});

it("a hold whose lift never reports a click cannot swallow the next tap", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 60000 });
  b.hook.do("start");
  await b.run(200);
  const fire = event => b.env.fire(b.button(), event);

  // The finger scrolls away after the abandon, so its lift is a release with no click.
  fire("press"); await b.run(1100);
  eq(b.hook.dump().phase, "idle", "abandoned");
  fire("release");

  fire("press"); fire("click");
  eq(b.hook.dump().phase, "focus", "a fresh press and its click start a block");
});

it("holding Start while idle is a slow tap: it starts on lift", async () => {
  const b = await boot();
  const fire = event => b.env.fire(b.button(), event);
  fire("press"); await b.run(400); fire("longpress"); await b.run(1100);
  eq(b.hook.dump().phase, "idle", "nothing happens while it is held");
  fire("click");
  eq(b.hook.dump().phase, "focus", "the lift starts the block");
  ok(!b.lines.some(l => l.includes("ignored")), "and no action was attempted and refused meanwhile");
});

it("the hint says to keep holding from the long press until the finger lifts", async () => {
  const b = await boot();
  b.hook.do("set", { focusMs: 60000 });
  b.hook.do("start");
  await b.run(200);
  const fire = event => b.env.fire(b.button(), event);
  const hint = () => b.find("label").map(l => l.props.text).find(t => /hold|Drag/i.test(t));

  eq(hint(), "Hold to stop", "before a press");
  fire("press"); await b.run(400); fire("longpress");
  await settle();
  eq(hint(), "Keep holding", "once LVGL calls it a long press");
  // A lift with no click: the finger scrolled away.
  fire("release");
  await settle();
  eq(hint(), "Hold to stop", "and no longer when the finger has gone, click or not");
  await b.run(1000);
  eq(b.hook.dump().phase, "focus", "nor does the hold abandon afterwards");

  // Leaving the screen with the finger down takes the hold along.
  fire("press"); await b.run(300);
  b.hook.do("screen", "log");
  await b.run(1500);
  eq(b.hook.dump().phase, "focus", "a hold does not outlive the screen it was on");
});

it("the idle ring is a dial, and geom() follows the ring through a start and a stop", async () => {
  const b = await boot();
  const parts = () => ["ring", "clock"].filter(k => k in b.hook.geom());

  const dial = b.find("arc")[0];
  eq([dial.props.value, dial.props.range], [25, [1, 60]], "the dial shows the focus length");
  ok(!("indicatorColor" in dial.props) || dial.props.indicatorColor === "theme", "in the theme's colour");
  b.env.change(dial, 22);
  await settle();
  eq(b.hook.dump().time, "22:00", "dragging it sets whole minutes");
  const clock = b.find("label").filter(l => l.props.font === 40);
  eq(clock.map(l => [l.props.text, l.props.fixedDigits]), [["22:00", true]], "the clock is one label whose digits have one width");
  eq(parts().length, 2, "ring and clock measured while idle");

  // The dial and the progress ring are one arc: starting a block takes its
  // knob away and gives it the block's range, and stopping gives both back.
  // Nothing is remounted, so the ring and the clock keep their refs.
  for (let round = 1; round <= 3; round++) {
    b.hook.do("start");
    await settle();
    const ring = b.find("arc")[0];
    ok(ring.id === dial.id && ring.props.knob === false, "a block shows the same arc with no knob");
    eq(ring.props.range, [0, 1000], "counting the block down");
    eq(ring.props.indicatorColor, "#FF7043", "in the colour of a focus block");
    let refused = false;
    try { b.env.change(ring, 500); } catch { refused = true; }
    ok(refused, "which a finger cannot move");
    eq(parts().length, 2, "ring and clock measured while running, round " + round);

    b.hook.do("abandon");
    await settle();
    const back = b.find("arc")[0];
    ok(back.id === dial.id && back.props.knob === true, "the knob is back");
    eq([back.props.value, back.props.range], [22, [1, 60]], "on the length that was dialled");
    eq(back.props.indicatorColor, "theme", "and the theme's colour");
    eq(parts().length, 2, "ring and clock measured once the dial is back, round " + round);
  }
});

// ---------------------------------------------------------------- run

for (const [name, fn] of tests) await test(name, fn);

if (failed) {
  console.error("");
  for (const [name, e] of failures) {
    console.error(`FAIL  ${name}`);
    console.error("      " + String(e.message).split("\n").join("\n      "));
  }
  console.error(`\n${failed} failed, ${passed} passed`);
  process.exit(1);
}
console.log(`ok — ${passed} focus app tests passed`);
