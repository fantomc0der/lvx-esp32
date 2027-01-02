// selftest.js — exercises the binding surface and prints PASS/FAIL over serial.
//
//   .\push.ps1 app\selftest.js -Dest /app.js -Until 'SELFTEST \d+ passed'
//
// or from the SD card, watching the monitor at 115200. Takes about 27 seconds and
// ends with a SELFTEST line giving the count;
// anything other than "0 failed" means the binding layer regressed.
//
// Includes regression checks for two use-after-free bugs found on hardware:
// a timer callback stopping its own timer, and a widget handle used after its
// container was cleaned. Both crashed or silently corrupted memory once.
//
// Touch-driven behaviour is not covered here, because no script can make a tap;
// tools/drive-check.ps1 does that from the PC. So event coverage stops at registration,
// argument validation, and what does not raise an event. No call a script makes raises one.

function failedOutside(e) {
  console.log(`FAIL outside of a check: ${e}\n${e.stack}\nSELFTEST 0 passed, 1 failed`);
}

// A function, so that the last checks can leave the rest out: see finish(). It is async for
// pause(), without which all of this would be one call, and that has 5 seconds.
(async function selftest() {

// The files of the last checks, which take more than one app: see switchApps().
const NEXT_APP = "/selftest-next.js", EXIT_LOG = "/selftest-exit.txt", HUNG = "/selftest-hung.txt";

let pass = 0, fail = 0, skips = 0;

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
  } else if (ok instanceof Skip) {
    skips++;
    console.log(`SKIP ${name} — ${ok.why}`);
  } else {
    fail++;
    console.log(`FAIL ${name} — got ${ok}`);
  }
}

// What a check returns when the board is not in a state that can show it.
class Skip {
  constructor(why) { this.why = why; }
}

// True when fn() throws, which is the expected outcome for misuse.
function threw(fn) {
  try { fn(); return false; } catch (e) { return true; }
}

const pause = (ms = 10) => new Promise(go => lv.timer(ms, go, { once: true }));

// Long enough for LVGL to draw what was made right before, which it does every 33 ms. A timer
// that is due by the time the script lets go of the board would run before the first frame.
const drawn = () => new Promise(go => lv.timer(200, go, { once: true }));

const cameBack = hungBefore();
if (cameBack) return finish(cameBack);

// The level this script was started at, or null on firmware that cannot read it.
let levelAtStart = null;
try { levelAtStart = sys.backlight(); } catch (e) {}

const screenAtStart = screenLooks();
const scr = lv.screen().set({ bg: "#101418" });
lv.label(scr, { align: "top-mid", y: 4, font: 16, text: "selftest running" });

// ---------------------------------------------------------------- widgets
const panel = lv.obj(scr, { w: 200, h: 60, align: "center", pad: 4, scroll: false });

check("obj creates and returns a handle", () => typeof panel === "object");
check("set() is chainable", () => panel.set({ radius: 4 }) === panel);
check("label accepts text", () => typeof lv.label(panel, { text: "hi" }) === "object");
check("button accepts text", () => typeof lv.button(panel, { text: "b", w: 40, h: 20 }) === "object");

const slider = lv.slider(panel, { w: 100, h: 10, range: [0, 50], value: 25 });
check("slider stores its value", () => slider.value() === 25);
check("value() setter is chainable", () => slider.value(30) === slider);
check("slider round-trips a new value", () => slider.value() === 30);

const sw = lv.switch(panel, { value: true });
check("switch reads back true", () => sw.value() === true);
check("switch reads back false", () => { sw.value(false); return sw.value() === false; });

const arc = lv.arc(panel, { range: [0, 10], value: 7, knob: false });
check("arc stores its value", () => arc.value() === 7);
// Neither the knob nor whether a touch does anything can be read back, and this passes on
// firmware that ignores `knob: true`. What it sees is that toggling leaves the rest alone.
// The host build checks the drawing and the touch.
check("arc keeps its value and place as its knob comes and goes", () => {
  const seen = () => JSON.stringify([arc.value(), arc.bounds()]);
  const before = seen();
  return [true, false, true, true, false].every(knob => arc.set({ knob }) === arc && seen() === before);
});

const chart = lv.chart(panel, { w: 60, h: 30, points: 8, range: [0, 100] });
check("chart.push is chainable", () => chart.push(42) === chart);

const list = lv.list(panel, { w: 80, h: 40 });
check("list.add returns a row handle", () => typeof list.add("row") === "object");

// Text cannot be read back, but a second line of it makes a row taller.
check("a row's text can be changed", () => {
  const row = list.add("one");
  const h = row.bounds().h;
  row.set({ text: "one\ntwo" });
  return h > 0 && row.bounds().h > h;
});

const tabs = lv.tabview(scr, { bar: 20, w: 100, h: 40, align: "bottom-mid" });
check("tabview.addTab returns a container", () => typeof tabs.addTab("t1") === "object");

check("bounds() reports geometry", () => {
  const b = panel.bounds();
  return b.w > 0 && b.h > 0 && typeof b.x === "number" && typeof b.y === "number";
});

// lv.size() is what lets a script lay out for the panel it is on rather than the
// one it was written for, so it has to report the real display, not zeros.
check("size() reports the panel", () => {
  const s = lv.size();
  return s.w > 0 && s.h > 0;
});
check("size() agrees with the screen's own bounds", () => {
  const b = scr.bounds(), s = lv.size();
  // The screen's content area is the panel less its padding, so it cannot exceed
  // the display and should not be wildly smaller either.
  return b.w <= s.w && b.h <= s.h && b.w > s.w - 40 && b.h > s.h - 40;
});

// Resolution independence: a percentage must resolve against the parent's
// content area, not be mistaken for "content" sizing.
check("percentage width resolves against the parent", () => {
  const outer = lv.obj(scr, { w: 100, h: 40, pad: 0, border: 0, scroll: false });
  const half = lv.obj(outer, { w: "50%", h: 10, pad: 0, border: 0 });
  const got = half.bounds().w;
  outer.clean();
  return got > 40 && got < 60;  // ~50 of the parent's 100
});

check("flex row lays children out left to right", () => {
  const bar = lv.obj(scr, { w: 120, h: 30, pad: 0, border: 0, scroll: false, flex: "row" });
  const a = lv.label(bar, { text: "a" });
  const b = lv.label(bar, { text: "b" });
  const ax = a.bounds().x, bx = b.bounds().x;
  bar.clean();
  return bx > ax;
});

check("flex column stacks children downward", () => {
  const col = lv.obj(scr, { w: 60, h: 60, pad: 0, border: 0, scroll: false, flex: "column" });
  const a = lv.label(col, { text: "a" });
  const b = lv.label(col, { text: "b" });
  const ay = a.bounds().y, by = b.bounds().y;
  col.clean();
  return by > ay;
});

check("flex can be turned off again, whatever flexAlign says", () => {
  const box = lv.obj(scr, { w: 120, h: 60, pad: 0, border: 0, scroll: false });
  const a = lv.label(box, { text: "a", x: 30, y: 9 }), b = lv.label(box, { text: "b", x: 70, y: 25 });
  const seen = () => [a, b].map(w => { const { x, y } = w.bounds(); return `${x},${y}`; }).join();
  const before = seen();
  const during = box.set({ flex: "column", flexAlign: "end" }) && seen();
  const after = box.set({ flex: "none" }) && seen();
  const still = box.set({ flexAlign: "center" }) && seen();
  box.delete();
  return during !== before && after === before && still === before || `${before} ${during} ${after} ${still}`;
});

check("x, y and align each keep the other two", () => {
  const box = lv.obj(scr, { w: 120, h: 60, pad: 0, border: 0, scroll: false });
  const a = lv.obj(box, { w: 20, h: 10, pad: 0, border: 0, x: 5, y: 20 });
  const { x, y } = box.bounds(), at = [];
  const seen = () => { const b = a.bounds(); at.push(`${b.x - x},${b.y - y}`); };
  for (const props of [{ x: 9 }, { y: 7 }, { align: "center" }, { x: -9 }, { y: 0 }, { align: "bottom-right" }, { align: "nowhere", y: -4 }]) {
    a.set(props);
    seen();
  }
  box.delete();
  return at.join(" ") === "9,20 9,7 59,32 41,32 41,25 91,50 91,46" || at.join(" ");
});

check("flexAlign accepts a pair", () => {
  const box = lv.obj(scr, { w: 60, h: 30, flex: "row", flexAlign: ["center", "center"] });
  lv.label(box, { text: "c" });
  box.clean();
  return true;
});

// ---------------------------------------------------------------- symbols
check("lv.symbol has the icons by name", () =>
  lv.symbol.ok === "\uF00C" && lv.symbol.sd_card === "\uF7C2");
check("every lv.symbol entry is a non-empty string", () => {
  const all = Object.values(lv.symbol);
  return all.length > 0 && all.every(s => typeof s === "string" && s.length > 0);
});
// A missing glyph is laid out as a box half the line height wide plus 2, and the
// tick is wider than that at this size, so the widths tell the two apart.
check("a symbol is not laid out as a missing glyph", () => {
  const width = text => {
    const l = lv.label(scr, { font: 40, text });
    const w = l.bounds().w;
    l.delete();
    return w;
  };
  const box = width("\u2713");  // check-js-api: undrawable character on purpose
  return width("\u00B7") === box && width(lv.symbol.ok) > box;  // check-js-api: undrawable character on purpose
});

// ---------------------------------------------------------------- parts of a widget

// Neither a color nor the width of a line can be read back. What can be seen is which kinds
// look at the prop, and that a style takes some of LVGL's memory and gives it back.
const PARTS = { indicatorColor: ["slider", "bar", "arc", "spinner", "switch"], knobColor: ["slider", "arc", "switch"],
                trackColor: ["arc", "spinner"], arcWidth: ["arc", "spinner"] };
const ONLY = { ...PARTS, longMode: ["label"],
               disabled: ["button", "slider", "switch", "arc", "checkbox", "roller", "dropdown", "textarea"] };

check("a prop for some kinds is read by those and by no other", () => {
  const wrong = [];
  for (const tag of ["obj", "box", "button", "label", "slider", "bar", "arc", "switch", "spinner", "led", "checkbox", "roller",
                     "dropdown", "textarea"]) {
    const w = lv[tag](scr, { hidden: true });
    for (const key in ONLY) {
      let read = false;
      w.set({ get [key]() { read = true; return undefined; } });
      if (read !== ONLY[key].includes(tag)) wrong.push(`${key} on ${tag}`);
    }
    w.delete();
  }
  return wrong.length === 0 || wrong.join();
});

check('"theme" takes a style off again, and makes none where there was none', () => {
  const wrong = [], free = () => sys.info().lvglFree;
  const any = ["obj"], themed = { ...PARTS, bg: any, opacity: any, gap: any, textAlign: any };
  for (const key in themed) for (const tag of themed[key]) {
    const w = lv[tag](scr, { hidden: true }), v = key === "textAlign" ? "right" : 20;
    const seen = [free()].concat(["theme", v, "theme", v, "theme"].map(v => { w.set({ [key]: v }); return free(); }));
    const [bare, still, set, gone, again, last] = seen;
    if (still !== bare || set >= gone || again !== set || last !== gone) wrong.push(`${key} on ${tag}: ${seen}`);
    w.delete();
  }
  return wrong.length === 0 || wrong.join("; ");
});

// Its line would be half as wide as this arc, and LVGL has no memory to draw the ends of that
// with: without a limit the board restarts at the next frame, and there is no SELFTEST line.
const wide = lv.arc(scr, { x: -1000, y: -900, w: 1200, h: 1200, arcWidth: 1e9, value: 50, knob: false });
await drawn();
wide.delete();

// The same for an opacity, if LVGL drew each of these to a layer: about 20 KB for each strip of the
// screen, held until those inside it are drawn, and 300 KB is all there is. A background would
// halve that, because a layer that is covered needs no alpha.
const deep = lv.box(scr, { w: "100%", h: "100%", opacity: 0.9 });
for (let i = 0, at = deep; i < 20; i++) at = lv.box(at, { w: "100%", h: "100%", border: 1, opacity: 0.9 });
await drawn();
deep.delete();

// Round corners, rings and shadows larger than LVGL can draw. Without a limit it writes past
// its memory for these, or runs out of it, and there is no SELFTEST line either.
const huge = lv.box(scr, { w: 1844, h: 1844, radius: 922, bg: "#204060" });
for (const tag of ["obj", "button", "slider", "switch", "arc", "spinner", "led"])
  lv[tag](huge, { w: "100%", h: "100%", x: -200, y: -200, radius: 5000, border: tag === "obj" ? 9 : 0 });
await drawn();
huge.delete();

// Layers: one for the filled part of a bar, as large as that if it were not cut to what is
// drawn of it, and one for each list, all at the same time, until there is no memory for more.
for (const tag of ["bar", "slider"]) {
  const w = lv[tag](scr, { w: 1844, h: 1844, x: -40, value: 3 });
  await drawn();
  w.delete();
}
const fillers = lv.list(scr, { w: "100%", h: "100%", border: 0, pad: 0 });
for (let i = 1, at = fillers; i < 45; i++) at = lv.list(at, { w: "100%", h: "100%", border: 0, pad: 0 });
await drawn();
fillers.delete();

// ---------------------------------------------------------------- a plain box, and a label's text

// What `make` gives, read off a box that is gone again afterwards.
function inBox(props, make) {
  const box = lv.box(scr, props);
  try { return make(box); } finally { box.delete(); }
}

check("a box is as large as what is in it, and puts nothing around that", () => inBox({}, box => {
  const empty = box.bounds(), child = lv.box(box, { w: 60, h: 20 }).bounds(), full = box.bounds();
  const got = [empty.w, empty.h, full.w, full.h, child.x - full.x, child.y - full.y];
  return got.join() === "0,0,60,20,0,0" || got.join();
}));
check("gap is the room between children in a flex box", () => {
  const wrong = [];
  for (const [props, dx, dy] of [[{ flex: "row" }, 20, 0], [{ flex: "row", gap: 7 }, 27, 0], [{ flex: "column", gap: 7 }, 0, 17],
                                 [{ flex: "row", gap: 1e9 }, 1020, 0], [{ flex: "row", gap: -5 }, 20, 0]])
    inBox(props, box => {
      const [a, b] = [0, 1].map(() => lv.box(box, { w: 20, h: 10 })).map(w => w.bounds());
      if (b.x - a.x !== dx || b.y - a.y !== dy) wrong.push(`${JSON.stringify(props)}: ${b.x - a.x},${b.y - a.y}`);
    });
  return wrong.length === 0 || wrong.join("; ");
});
// Without that rule most of these hold the board for good, in the first call that asks for a size.
check("a size in percent adds nothing to a box as large as its content", () => {
  const wrong = [], sizes = ws => ws.map(w => w.bounds()).map(b => `${b.w}x${b.h}`).join(" ");
  const both = (first, second) => box => [box, lv.box(box, first), lv.box(box, second)];
  const cases = [
    ["in a row", { flex: "row", gap: 6 }, both({ w: 40, h: 10 }, { w: "50%", h: 10 }), "46x10 40x10 23x10"],
    ["in a column", { flex: "column" }, both({ w: 10, h: 40 }, { w: "100%", h: "50%" }), "10x40 10x40 10x20"],
    ["across a row", { flex: "row", flexAlign: ["start", "center"] }, both({ w: 10, h: 40 }, { w: 2, h: "200%" }), "12x40 10x40 2x80"],
    ["and nothing else", { flex: "row", gap: 6 }, both({ w: "50%", h: 10 }, { w: "50%", h: 10 }), "6x10 3x10 3x10"],
    ["with a place, and no flex", {}, box => [box, lv.box(box, { w: "50%", h: "50%", x: 10, y: 7 })], "0x0 0x0"],
    ["a field with a place", {}, box => [box, lv.textarea(box, { w: "50%", h: 40, pad: 0, border: 0, x: 10 })], "0x40 0x40"],
    ["given later", { flex: "row" }, box => {
      const all = both({ w: 40, h: 10 }, { w: 9, h: 10 })(box);
      box.bounds();
      all[2].set({ w: "50%" });
      return all;
    }, "40x10 40x10 20x10"],
    ["when the box gives up its size", { flex: "row", w: 100 }, box => {
      const all = both({ w: 40, h: 10 }, { w: "50%", h: 10 })(box);
      box.bounds();
      box.set({ w: "content" });
      return all;
    }, "40x10 40x10 20x10"],
  ];
  for (const [name, props, make, want] of cases)
    inBox(props, box => { const got = sizes(make(box)); if (got !== want) wrong.push(`${name}: ${got}`); });
  return wrong.length === 0 || wrong.join("; ");
});
check("longMode decides whether a text wraps", () => {
  const tall = props => inBox({ hidden: false }, box => lv.label(box, { w: 60, text: "one two three four five", ...props }).bounds().h);
  const wrap = tall({}), got = ["wrap", "nonsense", "dots", "clip", "scroll", "circular"].map(longMode => tall({ longMode }));
  return got.join() === [wrap, wrap, wrap, 16, 16, 16].join() && wrap >= 48 || `${wrap}: ${got}`;
});
check("with fixedDigits a number is as wide whatever its digits, in every font", () => {
  const wrong = [];
  for (const font of [14, 16, 20, 28, 40]) {
    const wide = (text, fixedDigits) => inBox({}, box => lv.label(box, { font, fixedDigits, text }).bounds().w);
    const got = ["11:11", "00:00", "47:29"].map(text => wide(text, true));
    if (new Set(got).size > 1 || !(wide("11:11", false) < wide("00:00", false)) || wide(":", true) !== wide(":", false)) wrong.push(`${font}: ${got}`);
  }
  return wrong.length === 0 || wrong.join("; ");
});
check("and one in the middle stays where it is as it changes", () => inBox({ w: 200, h: 60, pad: 0 }, box => {
  const clock = lv.label(box, { align: "center", font: 40, fixedDigits: true });
  const got = ["11:11", "00:00", "10:59"].map(text => JSON.stringify(clock.set({ text }).bounds()));
  return new Set(got).size === 1 || got.join();
}));
check("what is in a widget with fixedDigits has them too, until it is false", () => inBox({ font: 28, fixedDigits: true }, box => {
  const label = lv.label(box), wide = text => label.set({ text }).bounds().w;
  const inside = wide("11") === wide("00");
  box.set({ fixedDigits: false });
  return inside && wide("11") < wide("00") || `${inside}: ${wide("11")} ${wide("00")}`;
}));
check("textWidth is what a label measures", () => {
  const wrong = [];
  for (const text of ["", "11:11", "To 17.5 %", "one\ntwo and three", `21\u00b0 ${lv.symbol.wifi}`])
    for (const props of [{}, { font: 28 }, { font: 40, fixedDigits: true }]) {
      const is = lv.textWidth(text, props), as = inBox({}, box => lv.label(box, { ...props, text }).bounds().w);
      if (is !== as) wrong.push(`${JSON.stringify(text)}: ${is}, not ${as}`);
    }
  return threw(() => lv.textWidth()) && threw(() => lv.textWidth("a", 28)) && (wrong.length === 0 || wrong.join("; "));
});
check("the columns of two list rows are in line, the last one at the right edge", () => {
  const list = lv.list(scr, { w: 300, h: 100 });
  const add = (...texts) => {
    const row = list.add().set({ gap: 0 });
    return [row, ...texts.map((text, i) => lv.label(row, { w: ["25%", "45%", "30%"][i], textAlign: i === 2 ? "right" : "left", text }))];
  };
  const [row, ...a] = add("1", "Focus", "25:00"), [, ...b] = add("118", "Long break", "5:00");
  const at = cells => cells.map(c => c.bounds()).map(c => `${c.x}+${c.w}`).join(" ");
  const inside = row.bounds(), last = a[2].bounds(), short = inside.x + inside.w - last.x - last.w;
  const got = [at(a), at(b), a[0].index(), a[0].bounds().x - inside.x, short];
  list.delete();
  return got[0] === got[1] && got[2] === 0 && got[3] === 0 && short >= 0 && short < 3 || got.join("; ");
});
check("an opacity that is no number, and an align that is no name, are ignored", () => inBox({}, box => {
  // On a label, which has no style of its own until one is set, so that the first takes memory
  // wherever LVGL puts it. A box has one, and two values more can fit in the block it is in.
  const w = lv.label(box, { text: "a" }), free = () => sys.info().lvglFree, bare = free();
  w.set({ opacity: "half", textAlign: "middle" });
  const same = free();
  w.set({ opacity: "0.5", textAlign: "center" });
  return same === bare && free() < bare || [bare, same, free()].join(" ");
}));
check("a script goes on setting a disabled widget", () => inBox({ hidden: true }, box => {
  const got = [];
  for (const [tag, v] of [["slider", 40], ["arc", 40], ["switch", true], ["checkbox", true], ["roller", 1], ["dropdown", 1], ["textarea", "b"]]) {
    const w = lv[tag](box, { options: ["a", "b"], disabled: true });
    if (w.value(v).value() !== v || w.set({ disabled: false }).value() !== v) got.push(`${tag} is ${w.value()}`);
  }
  return got.length === 0 || got.join();
}));

// That no drag scrolls a disabled widget is for tools/drive-check.ps1 to see, and that the
// order of the two props does not matter for the host build: how far a widget is scrolled, or
// whether it can be, cannot be read back. What can be is what the two leave alone.
check("disabled leaves a field its size and its text, whatever scroll is given before or after", () => inBox({ hidden: true }, box => {
  const got = [], size = JSON.stringify(lv.textarea(box, { w: 90, h: 40, value: "1\n2\n3\n4" }).bounds());
  for (const steps of [[{ disabled: true }, { scroll: true }], [{ scroll: true }, { disabled: true }], [{ disabled: true, scroll: false }],
                       [{ scroll: false }, { disabled: true }, { scroll: true }]]) {
    box.clean();
    const t = lv.textarea(box, { w: 90, h: 40, value: "1\n2\n3\n4", ...steps[0] });
    for (const step of steps.slice(1)) t.set(step);
    for (const disabled of [true, false])
      if (JSON.stringify(t.set({ disabled }).bounds()) !== size || t.value() !== "1\n2\n3\n4") got.push(JSON.stringify(steps));
  }
  return got.length === 0 || got.join();
}));
check('bg "none" takes less of LVGL\'s memory than a color, having none', () => inBox({ hidden: true }, box => {
  const takes = bg => {
    box.clean();
    const before = sys.info().lvglFree;
    for (let i = 0; i < 8; i++) lv.label(box, { opacity: 0.5, bg });
    return before - sys.info().lvglFree;
  };
  takes("none");   // the box gets a list of its children with the first, and keeps it
  const none = takes("none"), color = takes("#102030");
  return none < color || [none, color].join(" ");
}));

// ---------------------------------------------------------------- forms and status
const forms = lv.obj(scr, { w: 120, h: 60, hidden: true, scroll: false });

const bar = lv.bar(forms, { w: 100, h: 10, range: [0, 200], value: 150 });
check("bar stores its value", () => bar.value() === 150);
check("bar clamps to its range", () => { bar.value(500); return bar.value() === 200; });

// LVGL multiplies the range by a size in 32 bits, so the second end comes nearer.
check("a range wider than 4000000 is held to that, from its first end", () => {
  const ends = [];
  for (const kind of ["slider", "bar", "arc"]) {
    const w = lv[kind](forms, { range: [0, 16777215], value: 16777215 });
    ends.push(w.value(), w.set({ range: [-2147483648, 2147483647], value: 2147483647 }).value());
    ends.push(w.set({ range: [5, 4000005], value: 9000000 }).value());
    w.delete();
  }
  const down = lv.slider(forms, { range: [2147483647, -2147483648], value: -2147483648 });
  ends.push(down.value());
  down.delete();
  return ends.join() === "4000000,-2143483648,4000005,".repeat(3) + "2143483647" || ends.join();
});
check("an end of a range past 32 bits is the nearest number in them", () => {
  const got = ["slider", "bar", "arc"].map(kind => {
    const w = lv[kind](forms, { range: [0, 3e9], value: 3000000 });
    const seen = [w.value(), w.set({ range: [3e9, 4e9] }).value()];
    w.delete();
    return seen.join();
  });
  return got.every(s => s === "3000000,2147483647") || got.join(" ");
});
check("a value past 32 bits is the nearest in them", () => {
  const options = ["a", "b", "c"], tabs = lv.tabview(forms, {});
  for (const name of options) tabs.addTab(name);
  const made = [lv.slider(forms, {}), lv.bar(forms, {}), lv.arc(forms, {}), lv.roller(forms, { options }),
                lv.dropdown(forms, { options }), tabs];
  const got = made.map(w => {
    const seen = [w.value(3e9).value(), w.value(-3e9).value(), w.set({ value: Infinity }).value(), w.set({ value: -(2 ** 32) + 1 }).value()];
    w.delete();
    return seen.join();
  }).join(" ");
  return got === "100,0,100,0 ".repeat(3) + "2,0,2,0 2,0,2,0 2,0,2,0" || got;
});
check("without a value, an arc reads 0 or the nearest to it, as a slider does", () => {
  const got = ["slider", "bar", "arc"].map(kind => {
    const w = lv[kind](forms), at = lv[kind](forms, { range: [-60, -20] });
    const seen = [w.value(), at.value(), w.set({ range: [20, 60] }).value()];
    w.delete();
    at.delete();
    return seen.join();
  });
  return got.every(s => s === "0,-20,20") || got.join(" ");
});
check("a range that goes down holds a value, on an arc too", () => {
  const got = ["slider", "bar", "arc"].map(kind => {
    const w = lv[kind](forms, { range: [10, 0], value: 7 });
    const seen = [w.value(), w.value(3).value(), w.value(20).value(), w.value(-1).value()];
    seen.push(w.value(4).set({ range: [0, 10] }).value());
    w.delete();
    return seen.join();
  });
  return got.every(s => s === "7,3,10,0,4") || got.join(" ");
});
// LVGL turns it round one turn at a time, which for this one is millions of times. Where the
// ring points cannot be read back, and neither can how it looks at a value of -32768. The host
// build checks both.
check("an arc's rotation takes no longer for being large", () => {
  const w = lv.arc(forms), from = sys.uptime();
  for (const rotation of [2147483647, -2147483648, 2147483647, -2147483648]) w.set({ rotation });
  const ms = sys.uptime() - from;
  w.delete();
  return ms < 50 || `${ms} ms`;
});

const cb = lv.checkbox(forms, { text: "Enable", value: true });
check("checkbox reads back true", () => cb.value() === true);
check("checkbox reads back false", () => { cb.value(false); return cb.value() === false; });

const roller = lv.roller(forms, { options: ["red", "green", "blue"], value: 1 });
// The trap this covers: apply_props applies `value` before it applies `options`,
// so a selection passed alongside the list it indexes into would land on 0
// unless it is applied a second time.
check("roller takes options and a selection in one call", () => roller.value() === 1);
check("roller selection round-trips", () => { roller.value(2); return roller.value() === 2; });
check("roller accepts a newline string too", () => {
  const r = lv.roller(forms, { options: "a\nb\nc", value: 2 });
  const ok = r.value() === 2;
  r.delete();
  return ok;
});
check("visibleRows outside 1 to 1000 is the nearest of the two", () => {
  const r = lv.roller(scr, { options: ["a", "b"], visibleRows: 1, hidden: true });
  const one = r.bounds().h, row = r.set({ visibleRows: 2 }).bounds().h - one;
  const got = [1000, 1001, 16777219, 2147483647, 3e9, 0, -3e9].map(n => (r.set({ visibleRows: n }).bounds().h - one) / row + 1);
  r.delete();
  return got.join() === "1000,1000,1000,1000,1000,1,1" || got.join();
});
// bounds() is the room inside both, and LVGL makes a roller as high as its rows and its border.
check("a border is held to 0 to 1000, and a pad to -1000 to 1000", () => {
  const r = lv.roller(scr, { options: ["a", "b"], border: 0, pad: 0, visibleRows: 1, hidden: true });
  const { x, y, h } = r.bounds(), got = [];
  for (const border of [7, 1001, 2 ** 28, 2 ** 30, 3e9, -50, -(2 ** 31)]) {
    const b = r.set({ border, visibleRows: 1 }).bounds();
    got.push(b.x - x, b.y - y, b.h - h);
  }
  r.set({ border: 0, visibleRows: 1 });
  for (const pad of [1001, 3e9, -5, -1001, -3e9]) got.push(r.set({ pad }).bounds().x - x);
  r.delete();
  const both = n => [n, n, 0];
  const want = [7, 1000, 1000, 1000, 1000, 0, 0].flatMap(both).concat(1000, 1000, -5, -1000, -1000);
  return got.join() === want.join() || got.join();
});

const dd = lv.dropdown(forms, { options: ["one", "two", "three"], value: 2 });
check("dropdown takes options and a selection in one call", () => dd.value() === 2);
check("dropdown selection round-trips", () => { dd.value(0); return dd.value() === 0; });
check("dropdown keeps its selection when given the options it has", () => {
  dd.set({ options: ["one", "two", "three"], value: 1 }).set({ options: ["one", "two", "three"] });
  return dd.value() === 1;
});

// Where the list is and how far it is scrolled cannot be read back: the host build sees that.
// What a finger makes of a list that a script opens or closes is in tools/drive-check.ps1.
const shown = lv.tabview(scr, { w: 200, h: 90, y: 24, bar: 20 });
const [listTab, otherTab] = ["a", "b"].map(name => shown.addTab(name).set({ pad: 0 }));
const opener = lv.dropdown(listTab, { options: ["one", "two", "three"], value: 1 });
const second = lv.dropdown(listTab, { x: 100, w: 60 });
const openerHeard = [];
for (const e of ["ready", "cancel", "change"]) opener.on(e, () => openerHeard.push(e));
await drawn();
check("a dropdown's list opens and closes, which isOpen() says", () =>
  [opener.isOpen(), opener.open() === opener, opener.isOpen(), opener.close() === opener, opener.isOpen()].join()
    === "false,true,true,true,false");
check("one list is open at a time", () =>
  opener.open().isOpen() && second.open().isOpen() && !opener.isOpen() && !second.close().isOpen());
check("other options, or the same again, leave an open list open and its selection as it was", () => {
  const seen = [["one", "two", "three"], ["zero", "one", "two", "three"], "two"]
    .map(options => { opener.open().set({ options }); return opener.isOpen() + " " + opener.value(); });
  opener.close().set({ options: ["one", "two", "three"], value: 1 });
  return seen.join() === "true 1,true 2,true 0" || seen.join();
});
for (const [name, away, back] of [
  ["hidden", () => opener.set({ hidden: true }), () => opener.set({ hidden: false })],
  ["in something hidden", () => listTab.set({ hidden: true }), () => listTab.set({ hidden: false })],
  ["on another tab", () => shown.value(1), () => shown.value(0)],
  ["disabled", () => opener.set({ disabled: true }), () => opener.set({ disabled: false })],
]) {
  check(`a dropdown that is ${name} has no list open, and opens none`, () => {
    const was = opener.open().isOpen();
    away();
    const then = opener.isOpen(), again = opener.open().isOpen();
    back();
    return was && !then && !again && !opener.isOpen() && opener.open().close() === opener;
  });
}
opener.open().set({ x: 1000 });
await pause(100);
check("nor does one that is moved out of sight", () => !opener.isOpen() && !opener.open().isOpen());
check("none of which raises an event", () => openerHeard.length === 0 || openerHeard.join());
check("only a dropdown has a list to open", () =>
  ["open", "close", "isOpen"].every(method => { try { otherTab[method](); } catch (e) { return e instanceof TypeError; } }));
shown.delete();

// Whether a roller goes round cannot be read back, so what these see of `infinite` is
// that the selection comes through it.
for (const [kind, make] of [
  ["dropdown", () => lv.dropdown(forms, { options: ["a", "b", "c"], value: 2 })],
  ["roller", () => lv.roller(forms, { options: ["a", "b", "c"], value: 2 })],
  ["infinite roller", () => lv.roller(forms, { options: ["a", "b", "c"], value: 2, infinite: true })],
]) {
  const after = (...sets) => {
    const w = make();
    for (const props of sets) w.set(props);
    const row = w.value();
    w.delete();
    return row;
  };
  check(`${kind} keeps the option it has selected when given others`, () =>
    after({ options: ["x", "y", "z", "c"] }) === 3 && after({ options: ["c", "c", "c"] }) === 2 &&
    after({ options: ["x", "c", "y", "c"], value: 0 }) === 0 &&
    after({ options: ["a", "", "b"], value: 1 }, { options: ["x", "y", ""] }) === 2 &&
    after({ options: ["a", ""], value: 1 }, { options: ["x", "y", ""] }) === 2);
  check(`${kind} keeps the row when that option is gone, or the last there is`, () =>
    after({ options: ["x", "y", "z"] }) === 2 && after({ options: ["x", "y"] }) === 1);
  check(`${kind} starts again after an empty list`, () =>
    after({ options: [] }) === 0 && after({ options: [] }, { options: ["a", ""] }) === 0);
  check(`${kind} raises no change when its options move the selection`, () => {
    const w = make();
    let raised = 0;
    w.on("change", () => raised++);
    const rows = [["c", "x", "y"], ["x", "y", "c"], ["v", "w"]].map(options => w.set({ options }).value());
    w.delete();
    return rows.join() === "0,2,1" && raised === 0;
  });
}
check("new pickers start on the first option, whatever LVGL had in them", () =>
  [lv.dropdown(forms, { options: ["none", "Option 1"] }), lv.roller(forms, { options: ["none", "Option 1"] })]
    .every(w => { const row = w.value(); w.delete(); return row === 0; }));
check("roller changes to infinite and back on the option it has selected", () => {
  const r = lv.roller(forms, { options: ["a", "b", "c", "d"], value: 1 });
  const rows = [r.set({ infinite: true }).value(), r.value(9).value(), r.set({ infinite: false }).value()];
  r.delete();
  return rows.join() === "1,3,3";
});

check("spinner creates and takes its timings", () => {
  const sp = lv.spinner(forms, { w: 20, h: 20, duration: 800, sweep: 60 });
  const ok = typeof sp === "object";
  sp.delete();
  return ok;
});

const led = lv.led(forms, { w: 12, h: 12, color: "#4CAF50", value: true });
check("led reads back on", () => led.value() === true);
check("led reads back off", () => { led.value(false); return led.value() === false; });
check("led accepts a brightness", () => led.set({ value: true, brightness: 120 }) === led);
// How bright a lamp is drawn cannot be read back, so what is checked here is that no
// brightness changes whether it is on. The host build covers the rest.
check("a low brightness does not turn an led off", () =>
  led.set({ value: true, brightness: 40 }).value() === true && led.set({ brightness: 0 }).value() === true);
check("a high brightness does not turn an led on", () =>
  led.value(false).set({ brightness: 200 }).value() === false);
check("led value and brightness in one call, in either order", () =>
  led.set({ value: false, brightness: 200 }).value() === false &&
  led.set({ brightness: 40, value: true }).value() === true);

// ---------------------------------------------------------------- delete and index
//
// The two the component runtime is built on: removing one child of a container
// while its siblings stay, and reordering without rebuilding.
check("delete() removes one child, leaving its siblings", () => {
  const box = lv.obj(scr, { w: 60, h: 40, hidden: true });
  const a = lv.label(box, { text: "a" });
  const b = lv.label(box, { text: "b" });
  const c = lv.label(box, { text: "c" });
  b.delete();
  const ok = threw(() => b.set({ text: "gone" })) &&
             a.index() === 0 && c.index() === 1;
  box.clean();
  return ok;
});

check("index() reports position among siblings", () => {
  const box = lv.obj(scr, { w: 60, h: 40, hidden: true });
  const a = lv.label(box, { text: "a" });
  const b = lv.label(box, { text: "b" });
  const ok = a.index() === 0 && b.index() === 1;
  box.clean();
  return ok;
});

check("index(n) moves a widget and is chainable", () => {
  const box = lv.obj(scr, { w: 60, h: 40, hidden: true });
  const a = lv.label(box, { text: "a" });
  const b = lv.label(box, { text: "b" });
  const c = lv.label(box, { text: "c" });
  const ok = c.index(0) === c && c.index() === 0 && a.index() === 1 && b.index() === 2;
  box.clean();
  return ok;
});

check("index(n) counts back from the end and ignores what is out of range", () => {
  const box = lv.obj(scr, { w: 60, h: 40, hidden: true });
  const [a, b, c] = ["a", "b", "c"].map(text => lv.label(box, { text }));
  const wrong = [[-1, 2], [-4, 2], [3, 2], [99, 2], [-3, 0], [-99, 0], [1, 1]]
    .filter(([n, at]) => b.index(n) !== b || b.index() !== at);
  box.delete();
  return wrong.length === 0 || JSON.stringify(wrong);
});

// The page a tabview shows is the one in its place, and each of the rest is as far
// from that as they are apart. The first is the one shown here, and the host build tries
// the others.
check("a deleted tab page leaves the others side by side", () => {
  const tabs = lv.tabview(scr, { w: 100, h: 60, bar: 20 });
  const [a, b, c] = ["a", "b", "c"].map(n => tabs.addTab(n));
  const x = w => w.bounds().x;
  const left = x(a), step = x(b) - left;
  const seen = [step > 0];
  b.delete();
  seen.push(threw(() => b.index()), x(a) === left, x(c) === left + step);
  a.delete();
  seen.push(x(c) === left);
  c.delete();
  const d = tabs.addTab("d");
  seen.push(x(d) === left, d.index() === 0);
  tabs.delete();
  return seen.every(Boolean) || seen.join();
});

// A script reads and picks the tab, and the page is the one in the tabview's place.
check("a tabview's value is its tab", () => {
  const tabs = lv.tabview(scr, { w: 100, h: 60, bar: 20, value: 1 });
  const seen = [tabs.value()];
  const pages = ["a", "b", "c"].map(n => tabs.addTab(n));
  const x = pages[1].bounds().x;
  for (const v of [2, 0, 9, -4, "1"]) seen.push(tabs.value(v).value());
  seen.push(tabs.set({ value: 2 }).value(), pages[2].bounds().x === x, pages[1].bounds().x < x);
  tabs.value(5);
  tabs.addTab("d");
  seen.push(tabs.value());
  tabs.delete();
  const want = "0,2,0,2,0,1,2,true,true,3";
  return String(seen) === want || String(seen);
});

// Only the width of the pages can be zero without a finger, and that divides in the
// layout. What a finger divides by is tried in the host build.
check("a tabview keeps its tab through any size", () => {
  const box = lv.obj(scr, { w: 120, h: 60, pad: 0, border: 0, scroll: false });
  const tabs = lv.tabview(box, { w: "100%", h: 60, bar: 20 });
  const pages = ["a", "b", "c"].map(n => tabs.addTab(n));
  const x = pages[0].bounds().x;
  tabs.value(2);
  // A halt in here is a division by zero, and the last line says at which size.
  const wrong = [];
  for (const [w, props] of [[tabs, { w: 0 }], [tabs, { w: 0, h: 0 }], [tabs, { w: 60, h: 60 }], [tabs, { w: "100%" }],
                            [box, { w: 0 }], [box, { w: "content" }], [box, { w: 120 }], [tabs, { pad: 60 }], [tabs, { pad: 0 }],
                            [tabs, { hidden: true }], [tabs, { w: 0 }], [tabs, { hidden: false }], [tabs, { w: 1, h: 1 }],
                            [tabs, { w: "100%", h: 60 }], [tabs, { font: 28 }], [tabs, { font: 14 }]]) {
    const what = (w === box ? "box " : "tabview ") + JSON.stringify(props);
    console.log("next: " + what);
    w.set(props);
    tabs.bounds();
    if (tabs.value() !== 2) wrong.push(what);
  }
  if (pages[2].bounds().x !== x) wrong.push("the page");
  box.delete();
  return wrong.length === 0 || wrong.join();
});

check("a field holds maxLength characters, a password too", () => {
  const got = [false, true].map(password => {
    const field = lv.textarea(scr, { hidden: true, password, maxLength: 4, value: "longer" });
    const seen = [field.value(), field.value("others").value(), field.value("°•°•°").value(), field.set({ maxLength: 2 }).value(),
                  field.set({ value: "longer", maxLength: 6 }).value(), field.set({ maxLength: 3, password: !password }).value()];
    field.delete();
    return seen.join();
  });
  return got.every(g => g === "long,othe,°•°•,°•,longer,lon") || got.join(" / ");
});

// Its button cannot be seen from here. What can is that it takes no memory of LVGL's.
check("a deleted tab page takes its button along", () => {
  const tabs = lv.tabview(scr, { w: 100, h: 60, bar: 20, hidden: true });
  const addAndDelete = n => { for (let i = 0; i < n; i++) tabs.addTab("tab " + i).delete(); return sys.info().lvglFree; };
  const taken = addAndDelete(10) - addAndDelete(100);
  const at = tabs.addTab("last").index();
  tabs.delete();
  return at === 0 && taken < 1000 || `index ${at}, ${taken} bytes taken`;
});

// A deleted widget's event binding must be released by the LV_EVENT_DELETE
// hook, the same path .clean() uses. Nothing here can observe the free
// directly; what it can observe is that deleting a widget with a handler
// attached does not fault.
check("delete() releases an event binding", () => {
  const box = lv.obj(scr, { w: 40, h: 20, hidden: true });
  const btn = lv.button(box, { w: 30, h: 16, text: "x" });
  btn.on("click", () => console.log("never"));
  btn.delete();
  box.clean();
  return true;
});

// ---------------------------------------------------------------- misuse is rejected
//
// The marked lines call a method on a widget that does not have it, which is
// the point: only the board can prove the C guard throws. Without the marker
// tools/check-js-api.mjs reports them as the mistake they are imitating.
check("delete() refuses the screen", () => threw(() => scr.delete()));
check("push() rejects a non-chart", () => threw(() => panel.push(1)));          // check-js-api: wrong kind on purpose
check("addTab() rejects a non-tabview", () => threw(() => panel.addTab("x")));  // check-js-api: wrong kind on purpose
check("add() rejects a non-list", () => threw(() => panel.add("x")));           // check-js-api: wrong kind on purpose
check("on() rejects a non-function", () => threw(() => panel.on("click", 42)));
check("on() rejects an unknown event", () => threw(() => panel.on("teleport", () => {})));
check("timer() rejects a non-function", () => threw(() => lv.timer(50, "nope")));
check("unknown props are ignored, not fatal", () => panel.set({ notAProp: 1 }) === panel);  // check-js-api: ignored prop on purpose

// REGRESSION: a handle whose container was cleaned must throw, never write
// into freed memory (it used to silently succeed).
check("stale handle throws after clean()", () => {
  const doomed = lv.obj(scr, { w: 10, h: 10 });
  const kid = lv.label(doomed, { text: "k" });
  doomed.clean();
  return threw(() => kid.set({ text: "boom" })) && threw(() => kid.value());
});

// ---------------------------------------------------------------- arguments that run script
//
// A getter or a toString() runs in the middle of a binding's own work, and these
// delete the widget it is working on. Firmware that goes on to use the widget
// writes to freed memory, so there a failure can be a crash or a hang here rather
// than a FAIL line, or a PASS with the heap already damaged. The host build has
// every binding under AddressSanitizer; these say the board does the same.
function refusesDeleted(fn) {
  try { fn(); return "did not throw"; } catch (e) { return e.message === "widget has been deleted" || e.message; }
}

check("set() refuses a widget its getter deleted", () => {
  const l = lv.label(scr, { text: "x", hidden: true });
  return refusesDeleted(() => l.set({ text: "y", get pad() { l.delete(); return 3; } }));
});
check("add() refuses a list its toString() deleted", () => {
  const l = lv.list(scr, { w: 20, h: 20, hidden: true });
  return refusesDeleted(() => l.add({ toString() { l.delete(); return "row"; } }));
});
check("on() refuses a widget its toString() deleted", () => {
  const o = lv.obj(scr, { w: 10, h: 10, hidden: true });
  return refusesDeleted(() => o.on({ toString() { o.delete(); return "click"; } }, () => {}));
});
check("a maker refuses a parent its props deleted", () => {
  const box = lv.obj(scr, { w: 10, h: 10, hidden: true });
  return refusesDeleted(() => lv.label(box, { get text() { box.delete(); return "x"; } }));
});
check("set() passes on what a getter throws and changes nothing", () => {
  const s = lv.slider(scr, { w: 20, h: 10, value: 5, hidden: true });
  let said = "";
  try { s.set({ value: 9, get pad() { throw new Error("mine"); } }); } catch (e) { said = e.message; }
  const v = s.value();
  s.delete();
  return (said === "mine" && v === 5) || `${said} ${v}`;
});
// Converted twice, the longer answer would overflow the space measured for the first.
check("options converts each item once", () => {
  let calls = 0;
  const d = lv.dropdown(scr, { hidden: true, options: [{ toString: () => "a".repeat(++calls * 200) }, "b"] });
  d.delete();
  return calls === 1 || calls;
});
check("value() refuses a widget its valueOf() deleted", () => {
  const s = lv.slider(scr, { w: 20, h: 10, hidden: true });
  return refusesDeleted(() => s.value({ valueOf() { s.delete(); return 1; } }));
});
check("value() refuses a textarea its toString() deleted", () => {
  const ta = lv.textarea(scr, { w: 40, h: 20, hidden: true });
  return refusesDeleted(() => ta.value({ toString() { ta.delete(); return "x"; } }));
});
check("push() refuses a chart its valueOf() deleted", () => {
  const c = lv.chart(scr, { w: 40, h: 20, hidden: true });
  return refusesDeleted(() => c.push({ valueOf() { c.delete(); return 1; } }));
});
check("index() refuses a widget its valueOf() deleted", () => {
  const o = lv.obj(scr, { w: 10, h: 10, hidden: true });
  return refusesDeleted(() => o.index({ valueOf() { o.delete(); return 0; } }));
});
check("addTab() refuses a tabview its toString() deleted", () => {
  const tabs = lv.tabview(scr, { w: 80, h: 60, hidden: true });
  return refusesDeleted(() => tabs.addTab({ toString() { tabs.delete(); return "x"; } }));
});
// Whether the new widget got the old one's address, where only its class gives it
// away, cannot be seen from here. test_reuse in the host build arranges for that.
check("set() refuses a widget its getter replaced", () => {
  const l = lv.label(scr, { text: "x", hidden: true });
  let s;
  const got = refusesDeleted(() =>
    l.set({ text: "y", get pad() { l.delete(); s = lv.slider(scr, { value: 5, hidden: true }); return 3; } }));
  const v = s.value();
  s.delete();
  return got === true ? v === 5 || v : got;
});

// A Symbol converts to nothing, and a BigInt not to a number.
check("set() throws on what it cannot convert and changes nothing", () => {
  const s = lv.slider(scr, { w: 20, h: 10, value: 5, hidden: true });
  const tried = [Symbol("no"), 1n].map(no => threw(() => s.set({ value: 9, w: no })) && threw(() => s.set({ value: no })));
  const v = s.value();
  s.delete();
  return (tried.every(Boolean) && v === 5) || `${tried} ${v}`;
});
check("value() throws on what it cannot convert and changes nothing", () => {
  const s = lv.slider(scr, { w: 20, h: 10, value: 5, hidden: true });
  const ta = lv.textarea(scr, { value: "kept", hidden: true });
  const tried = [() => s.value(Symbol("no")), () => s.value(1n), () => ta.value(Symbol("no"))].map(threw);
  const got = `${tried} ${s.value()} ${ta.value()}`;
  s.delete();
  ta.delete();
  return got === "true,true,true 5 kept" || got;
});
check("index() throws on what it cannot convert and moves nothing", () => {
  const box = lv.obj(scr, { w: 60, h: 40, hidden: true });
  lv.label(box, {});
  const b = lv.label(box, {});
  const got = `${[Symbol("no"), 0n].map(no => threw(() => b.index(no)))} ${b.index()}`;
  box.delete();
  return got === "true,true 1" || got;
});
// That no point was added cannot be read back, only that it threw.
check("push() throws on what it cannot convert", () => {
  const c = lv.chart(scr, { w: 40, h: 20, hidden: true });
  const got = [Symbol("no"), 1n].map(no => threw(() => c.push(no)));
  c.delete();
  return got.every(Boolean) || `${got}`;
});
check("add() throws on what it cannot convert and adds no row", () => {
  const l = lv.list(scr, { w: 40, h: 20, hidden: true });
  const refused = threw(() => l.add(Symbol("no")));
  const at = l.add("first").index();
  l.delete();
  return (refused && at === 0) || `${refused} ${at}`;
});
check("a maker throws on what it cannot convert and makes nothing", () => {
  const box = lv.obj(scr, { w: 60, h: 40, hidden: true });
  const tried = [() => lv.label(box, { text: Symbol("no") }), () => lv.slider(box, { value: 1n }),
                 () => lv.chart(box, { get seriesColor() { throw new Error("mine"); } })].map(threw);
  const at = lv.label(box, {}).index();
  box.delete();
  return (tried.every(Boolean) && at === 0) || `${tried} ${at}`;
});
// The timers that must not have been made would have run by the end of the test.
let strayTicks = 0;
check("timer() throws on a period it cannot convert", () => {
  const periods = [{ valueOf() { throw new Error("mine"); } }, Symbol("no"), 50n];
  const got = periods.map(ms => threw(() => lv.timer(ms, () => { strayTicks++; })));
  return got.every(Boolean) || `${got}`;
});
check("timer() throws on options that are not an object or that throw", () => {
  const options = [true, null, 1, "once", { get once() { throw new Error("mine"); } }];
  const got = options.map(o => threw(() => lv.timer(50, () => { strayTicks++; }, o)));
  return got.every(Boolean) || `${got}`;
});
check("an argument that throws is reported before a deleted widget", () => {
  const o = lv.obj(scr, { w: 10, h: 10 });
  o.delete();
  try { o.on({ toString() { throw new Error("mine"); } }, () => {}); } catch (e) { return e.message === "mine" || e.message; }
  return "did not throw";
});
check("empty options keep their places", () => {
  const r = lv.roller(scr, { options: ["", "a", "b"], value: 2, hidden: true });
  const v = r.value();
  r.delete();
  return v === 2 || v;
});
check("set() recursing without end throws", () => {
  const o = lv.obj(scr, { w: 10, h: 10, hidden: true });
  const props = { get pad() { o.set(props); return 0; } };
  const ok = threw(() => o.set(props)) && o.set({ pad: 1 }) === o;
  o.delete();
  return ok;
});

await pause();

// ---------------------------------------------------------------- text input
check("textarea round-trips its text", () => {
  const ta = lv.textarea(scr, { w: 80, h: 30, oneLine: true, hidden: true });
  ta.value("hello");
  const got = ta.value();
  ta.set({ hidden: true });
  return got === "hello";
});

// `scroll`, `clickable` and `hidden` go both ways too, and end a press in progress, but
// neither a flag nor a finger is something a script can see. test_props and test_ownership
// in the host build cover those.
check("a textarea has its height again after oneLine", () => {
  const ta = lv.textarea(scr, { w: 80, h: 70 });
  const tall = () => ta.bounds().h;
  const before = tall();
  const line = ta.set({ oneLine: true }) && tall();
  const held = ta.set({ h: 90 }) && tall();
  const after = ta.set({ oneLine: false }) && tall();
  ta.delete();
  return line < before && held === line && after === before + 20 || `${before} ${line} ${held} ${after}`;
});

check("keyboard targets a textarea", () => {
  const ta = lv.textarea(scr, { w: 80, h: 30, hidden: true });
  const kb = lv.keyboard(scr, { w: 100, h: 60, hidden: true });
  return kb.target(ta) === kb && kb.target(null) === kb;
});

check("target() rejects anything but a textarea", () => {
  const kb = lv.keyboard(scr, { w: 100, h: 60, hidden: true });
  return threw(() => kb.target(panel)) && threw(() => kb.target(kb)) && threw(() => kb.target());
});

// JS cannot see the keyboard's pointer to its field, so only a crash fails this,
// and only the field going first would cause one. test_ownership in the host build
// is what proves that both let go.
check("a keyboard outlives its textarea", () => {
  const kb = lv.keyboard(scr, { w: 100, h: 60, hidden: true });
  const box = lv.obj(scr, { w: 100, h: 60, hidden: true });
  kb.target(lv.textarea(box, { w: 80, h: 30 }));
  const next = lv.textarea(scr, { w: 80, h: 30, hidden: true });
  box.clean();
  kb.target(next);
  kb.delete();
  next.delete();
  box.delete();
  return true;
});

// These three are built out of children, and stop the panel if they lose them.
check("clean() refuses a textarea", () => {
  const ta = lv.textarea(scr, { w: 80, h: 30, hidden: true });
  const refused = threw(() => ta.clean());                    // check-js-api: wrong kind on purpose
  ta.value("kept");
  return refused && ta.value() === "kept";
});

check("clean() refuses a roller", () => {
  const roller = lv.roller(scr, { options: ["a", "b"], hidden: true });
  const refused = threw(() => roller.clean());                // check-js-api: wrong kind on purpose
  roller.set({ options: ["c", "d"], value: 1 });
  return refused && roller.value() === 1;
});

check("clean() refuses a tabview", () => {
  const tabs = lv.tabview(scr, { w: 80, h: 60, hidden: true });
  const refused = threw(() => tabs.clean());                  // check-js-api: wrong kind on purpose
  return refused && typeof tabs.addTab("x").bounds().w === "number";
});

// Nor can a script add to those children. Firmware that lets it makes the label and
// fails these, but does not crash: only one moved to the front of a roller does that.
const refusesInside = (kind, w) => {
  let said = "made one";
  try { lv.label(w, { text: "x" }); } catch (e) { said = `${e instanceof TypeError} ${e.message}`; }
  return said === `true an lv.${kind} cannot have other widgets inside it` || said;
};

check("a textarea refuses a widget inside it", () => {
  const ta = lv.textarea(scr, { w: 80, h: 30, hidden: true });
  const refused = refusesInside("textarea", ta);
  ta.value("kept");
  return ta.value() === "kept" && refused;
});

check("a roller refuses a widget inside it", () => {
  const roller = lv.roller(scr, { options: ["a", "b"], hidden: true });
  const refused = refusesInside("roller", roller);
  roller.set({ options: ["c", "d"], value: 1 });
  return roller.value() === 1 && refused;
});

check("a tabview refuses a widget beside its tabs", () => {
  const tabs = lv.tabview(scr, { w: 80, h: 60, hidden: true });
  const refused = refusesInside("tabview", tabs);
  return lv.label(tabs.addTab("x"), { text: "y" }).index() === 0 && refused;
});

// "change" means that a person changed something, so none of these raises it. Nobody
// can show here that a person does, only the host build.
for (const [kind, values, others] of [
  ["slider", [10, 90], [{ range: [20, 60] }]],
  ["arc", [10, 90], [{ range: [20, 60] }, { knob: false }]],
  ["bar", [10, 90], [{ range: [20, 60] }]],
  ["switch", [true, false], []],
  ["checkbox", [true, false], [{ text: "other" }]],
  ["led", [false, true], [{ brightness: 0 }]],
  ["roller", [1, 2], [{ options: ["c", "x", "y"] }, { options: ["z"] }, { infinite: true }]],
  ["dropdown", [1, 2], [{ options: ["c", "x", "y"] }, { options: ["z"] }]],
  ["textarea", ["hello", "world"], [{ maxLength: 9, value: "a longer text" }, { maxLength: 2 }, { placeholder: "p" },
                                    { password: true }, { oneLine: true }, { text: "t" }, { value: "" }]],
  ["tabview", [1, 2], [{ w: 90 }, { w: 0 }, { w: 200, hidden: false }, { bar: 30 }, { value: 0 }]],
]) {
  check(`nothing a script does raises change on a ${kind}`, () => {
    const props = { hidden: true };
    if (kind === "roller" || kind === "dropdown") props.options = ["a", "b", "c"];
    const w = lv[kind](scr, props);
    if (kind === "tabview") for (const name of ["a", "b", "c"]) w.addTab(name);
    const heard = [];
    w.on("change", () => heard.push(doing));
    let doing = "", moved = 0;
    const did = (what, call) => {
      const before = w.value();
      doing = what;
      call();
      if (w.value() !== before) moved++;
    };
    for (const v of values) did(`value(${JSON.stringify(v)})`, () => w.value(v));
    for (const v of values) did(`set({value: ${JSON.stringify(v)}})`, () => w.set({ value: v, pad: 1 }));
    for (const p of [...others, { disabled: true }, { disabled: false }, { opacity: 0.5, textAlign: "right", bg: "none" }]) did(`set(${JSON.stringify(p)})`, () => w.set(p));
    w.delete();
    if (moved < 3) return `its value moved ${moved} times`;
    return heard.length === 0 || heard.join();
  });
}

check("target() rejects a non-keyboard", () => threw(() => panel.target(panel)));  // check-js-api: wrong kind on purpose

// ---------------------------------------------------------------- fs
check("fs reports availability", () => typeof fs.available() === "boolean");

check("fs write/read/remove round-trip", () => {
  const p = "/selftest-tmp.txt";
  if (!fs.available()) return true;           // nothing mounted; not a failure
  const wrote = fs.write(p, "abc");
  const back = fs.read(p);
  const gone = fs.remove(p) && !fs.exists(p);
  return wrote && back === "abc" && gone;
});

check("fs.write and fs.append name themselves when something is missing", () => {
  const why = fn => { try { fn(); return "nothing"; } catch (e) { return e instanceof TypeError ? e.message : "other"; } };
  const said = why(() => fs.write("/x")) + ", " + why(() => fs.append());
  return said === "write(path, text) needs a path and a text, append(path, text) needs a path and a text" || said;
});

check("fs.append extends a file", () => {
  const p = "/selftest-tmp2.txt";
  if (!fs.available()) return true;
  fs.write(p, "a");
  fs.append(p, "b");
  const got = fs.read(p);
  fs.remove(p);
  return got === "ab";
});

check("fs.read of a missing file is null", () =>
  !fs.available() || fs.read("/definitely-not-here.txt") === null);

check("fs.list returns an array or null", () => {
  if (!fs.available()) return true;
  const l = fs.list("/");
  return l === null || Array.isArray(l);
});

check("relative paths are rejected", () => threw(() => fs.read("nope.txt")));

// Without a card all of this is done in flash, which is many times slower.
await pause();

// The table under "What each call gives back" in docs/binding-api.md. Most of it is up to
// the filesystem and not to the bindings, so only the board can show it.
check("fs calls give back what the docs say", () => {
  if (!fs.available()) return new Skip("no storage");
  const d = "/selftest-dir", wrong = [];
  const is = (what, got, want) => { if (got !== want) wrong.push(`${what}: ${got}`); };
  const wipe = () => ["/sub/f", "/g", "/f", "/sub", ""].map(n => fs.remove(d + n)).join();
  wipe();
  is("mkdir under a missing directory", fs.mkdir(d + "/sub"), false);
  is("write under a missing directory", fs.write(d + "/f", "x"), false);
  is("append under a missing directory", fs.append(d + "/f", "x"), false);
  is("read under a missing directory", fs.read(d + "/f"), null);
  is("exists under a missing directory", fs.exists(d + "/f"), false);
  is("isDir under a missing directory", fs.isDir(d + "/f"), false);
  is("list under a missing directory", fs.list(d + "/sub"), null);
  is("remove under a missing directory", fs.remove(d + "/f"), false);
  is("list of nothing", fs.list(d), null);
  is("mkdir", fs.mkdir(d), true);
  is("list of the root", (fs.list("/") || []).includes(d.slice(1)), true);
  is("mkdir of one that is there", fs.mkdir(d), true);
  is("mkdir in it", fs.mkdir(d + "/sub"), true);
  is("append to a missing file", fs.append(d + "/f", "one") && fs.read(d + "/f"), "one");
  is("write over a file", fs.write(d + "/f", "") && fs.read(d + "/f"), "");
  is("mkdir of a file", fs.mkdir(d + "/f"), false);
  is("write to a directory", fs.write(d, "x"), false);
  is("append to a directory", fs.append(d, "x"), false);
  is("read of a directory", fs.read(d), null);
  is("exists of a directory", fs.exists(d), true);
  is("exists of a file", fs.exists(d + "/f"), true);
  is("exists of nothing", fs.exists(d + "/no"), false);
  is("exists under a file", fs.exists(d + "/f/no"), false);
  is("exists of the root", fs.exists("/"), true);
  is("exists of a name that no file can have", fs.exists(d + "/a*b") || fs.exists(d + "/" + "x".repeat(300)), false);
  is("isDir of a file", fs.isDir(d + "/f"), false);
  is("isDir of nothing", fs.isDir(d + "/no"), false);
  is("list of a file", fs.list(d + "/f"), null);
  is("list", fs.list(d).sort().join(), "f,sub");
  is("size", fs.write(d + "/f", "\u00e9\u20ac") && fs.size(d + "/f"), 5);  // check-js-api: undrawable character on purpose
  is("size of a directory", fs.size(d), null);
  is("size of nothing", fs.size(d + "/no"), null);
  is("size under a missing directory", fs.size(d + "/no/f"), null);
  is("rename to a directory", fs.rename(d + "/f", d + "/sub"), false);
  is("rename under a missing directory", fs.rename(d + "/f", d + "/no/f"), false);
  is("rename of nothing", fs.rename(d + "/no", d + "/g"), false);
  is("rename of a directory", fs.rename(d + "/sub", d + "/g"), false);
  is("rename to itself", fs.rename(d + "/f", d + "/f") && fs.size(d + "/f"), 5);
  is("rename into a directory", fs.rename(d + "/f", d + "/sub/f") && fs.size(d + "/sub/f"), 5);
  is("the old name afterwards", fs.exists(d + "/f"), false);
  is("rename over a file", fs.write(d + "/f", "x") && fs.rename(d + "/sub/f", d + "/f"), false);
  is("both files after that", fs.size(d + "/f") + "," + fs.size(d + "/sub/f"), "1,5");
  is("remove of a full directory", fs.remove(d), false);
  is("remove of a missing file", fs.remove(d + "/no"), false);
  const threw = call => { try { return call(); } catch (e) { return e instanceof TypeError && /firmware's/.test(e.message); } };
  for (const name of [".upload-new", ".upload-over", ".UPLOAD-NEW", ".upload-over. "]) {
    is("write to x" + name, threw(() => fs.write(d + "/x" + name, "x")), true);
    is("append to x" + name, threw(() => fs.append(d + "/x" + name, "x")), true);
    is("mkdir x" + name, threw(() => fs.mkdir(d + "/x" + name)), true);
    is("rename to x" + name, threw(() => fs.rename(d + "/f", d + "/x" + name)), true);
  }
  is("what those left", fs.list(d).sort().join() + fs.size(d + "/f"), "f,sub1");
  is("write to a name with more behind it", fs.write(d + "/g.upload-news", "x") && fs.remove(d + "/g.upload-news"), true);
  is("remove, the empty directories included", wipe(), "true,false,true,true,true");
  is("exists afterwards", fs.exists(d), false);
  return wrong.length === 0 || wrong.join("; ");
});

await pause();

// FatFs ends a path at a control character and cuts one that is too long, so each of these
// calls would be about the file whose path is left. "Which names a path can have" in
// docs/binding-api.md.
check("a path that the filesystem would cut is refused, and the file it would be cut to is left alone", () => {
  const wrong = [];
  for (const root of ["/", "flash:/"]) {
    const d = root + "selftest-cut";
    try { fs.exists(root); } catch (e) { continue; }
    const why = call => { try { return "gave " + call(); } catch (e) { return e instanceof TypeError ? e.message : String(e); } };
    const refused = (path, want) => {
      for (const [name, call] of Object.entries({
        read: () => fs.read(path), size: () => fs.size(path), exists: () => fs.exists(path), isDir: () => fs.isDir(path),
        list: () => fs.list(path), write: () => fs.write(path, "new"), append: () => fs.append(path, "new"), mkdir: () => fs.mkdir(path),
        "rename to": () => fs.rename(d + "/g", path), "rename from": () => fs.rename(path, d + "/h"), remove: () => fs.remove(path),
      })) {
        const said = why(call);
        if (!said.includes(want)) wrong.push(`${name} ${JSON.stringify(path.slice(-12))}: ${said}`);
      }
    };
    fs.mkdir(d);
    fs.write(d + "/f", "old");
    fs.write(d + "/g", "g");
    for (const tail of ["/f\tx", "/f\n", "/f\x01x", "/f\x1fx", "/f\0x", "/\tx", "/f\t/x"]) refused(d + tail, "control character");
    refused("/" + "x/".repeat(512), "too long");
    const left = fs.list(d).sort().join() + " " + fs.read(d + "/f") + fs.read(d + "/g");
    if (left !== "f,g oldg") wrong.push("what is left: " + left);
    for (const name of ["/f", "/g", "/h", ""]) fs.remove(d + name);
  }
  return wrong.length === 0 || wrong.join("; ");
});

await pause();

check("a name has 255 units and a path 1024 bytes, and case does not count", () => {
  if (!fs.available()) return new Skip("no storage");
  const d = "/selftest-names", wrong = [];
  const is = (what, got, want) => { if (got !== want) wrong.push(`${what}: ${got}`); };
  const there = name => { const ok = fs.write(d + "/" + name, "n") && fs.read(d + "/" + name) === "n"; fs.remove(d + "/" + name); return ok; };
  fs.mkdir(d);
  is("255 letters", there("x".repeat(255)), true);
  is("256 letters", there("x".repeat(256)), false);
  is("254 letters and a dot", there("x".repeat(254) + "."), true);
  is("255 letters and a dot", there("x".repeat(255) + "."), false);
  is("255 letters of two bytes", there("\u00e9".repeat(255)), true);  // check-js-api: undrawable character on purpose
  is("256 letters of two bytes", there("\u00e9".repeat(256)), false);  // check-js-api: undrawable character on purpose
  is("255 units in pairs", there("\u{1f600}".repeat(127) + "x"), true);  // check-js-api: undrawable character on purpose
  is("256 units in pairs", there("\u{1f600}".repeat(128)), false);  // check-js-api: undrawable character on purpose
  is("a delete", there("a\x7fb"), false);  // check-js-api: undrawable character on purpose
  for (const [a, b, same] of [["f", "F", true], ["\u00e9", "\u00c9", true], ["\u00ff", "\u0178", true], ["\u0436", "\u0416", true], ["\u00df", "\u1e9e", false], ["\u0149", "\u02bcn", false], ["k", "\u212a", false], ["s", "\u017f", false]]) {  // check-js-api: undrawable character on purpose
    fs.write(d + "/" + a, "n");
    is(`${escape(a)} as ${escape(b)}`, fs.exists(d + "/" + b), same);
    fs.remove(d + "/" + a);
  }
  const folders = [d];
  while (folders.length < 6) folders.push(folders.at(-1) + "/" + "y".repeat(190));
  is("folders", folders.slice(1).every(path => fs.mkdir(path)), true);
  const longest = folders.at(-1) + "/" + "x".repeat(1023 - folders.at(-1).length);
  is("a path of 1024 bytes", fs.write(longest, "old") && fs.read(longest), "old");
  // The same path is cut the same way for a write and for a read, so the name that is there says it.
  is("under its whole name", fs.list(folders.at(-1)).join(), "x".repeat(1023 - folders.at(-1).length));
  is("one of 1025", threw(() => fs.write(longest + "x", "new")), true);
  is("the other after that", fs.read(longest), "old");
  fs.remove(longest);
  is("nothing is left", folders.reverse().every(path => fs.remove(path)), true);
  return wrong.length === 0 || wrong.join("; ");
});

await pause();

// FatFs finds a file by its short name too, which has no accents, and by the one it makes for a
// long name. The first of each pair is there, and the last says whether the second leads nowhere.
check("a path leads to the file it names, or to none", () => {
  if (!fs.available()) return new Skip("no storage");
  const d = "/selftest-names", wrong = [];
  const is = (what, got, want) => { if (got !== want) wrong.push(`${what}: ${got}`); };
  const taken = f => { try { return f(); } catch (e) { return /same short name/.test(e.message) && e instanceof TypeError; } };
  fs.mkdir(d);
  fs.write(d + "/other", "other");
  for (const [a, b, none] of [["cafe.txt", "caf\u00e9.txt", true], ["caf\u00e9.txt", "cafe.txt", true], ["\u00fcber.js", "uber.js", true], ["i", "\u0131", true], ["cafe-list.txt", "CAFE-L~1.TXT", true], ["\u0436\u0443\u043a.txt", "___~1.txt", true],  // check-js-api: undrawable character on purpose
    ["cafebabe1", "caf\u00e9babe1", false], ["n", "\u00f1", false], ["a.b", "a.b.c", false]]) {  // check-js-api: undrawable character on purpose
    const what = `${escape(b)} beside ${escape(a)}`, p = d + "/" + a, q = d + "/" + b;
    fs.write(p, "old");
    if (none) {
      is(what, [fs.exists(q), fs.read(q), fs.size(q), fs.isDir(q), fs.list(q), fs.remove(q), fs.rename(q, d + "/n")].join(), "false,,,false,,false,false");
      is(what + ", put there", [() => fs.write(q, "new"), () => fs.append(q, "new"), () => fs.mkdir(q), () => fs.rename(d + "/other", q)].map(taken).join(), "true,true,true,true");
    } else {
      is(what, [fs.write(q, "new"), fs.read(q), fs.remove(q)].join(), "true,new,true");
    }
    is(what + ", the first", fs.read(p), "old");
    fs.remove(p);
  }
  const long = d + "/" + "\u00e9".repeat(128);  // check-js-api: undrawable character on purpose
  fs.write(long, "old");
  const short = fs.list(d).find(name => name !== "other");
  is("a name of 256 bytes by what fs.list() gives", short.length < 9 && fs.read(d + "/" + short), "old");
  fs.remove(long);
  fs.write(d + "/cafe", "old");
  is("a file that gets an accent", fs.rename(d + "/cafe", d + "/caf\u00e9") && fs.list(d).sort().join(), "caf\u00e9,other");  // check-js-api: undrawable character on purpose
  is("nothing is left", fs.remove(d + "/caf\u00e9") && fs.remove(d + "/other") && fs.remove(d), true);  // check-js-api: undrawable character on purpose
  return wrong.length === 0 || wrong.join("; ");
});

// Each after a listing, since ESP-IDF's stat() takes what that was the last to see for a file
// with this path.
check("a path with a slash at the end is that of a folder", () => {
  if (!fs.available()) return new Skip("no storage");
  const d = "/selftest-slash", f = d + "/f", wrong = [];
  const is = (what, got, want) => { if (got !== want) wrong.push(`${what}: ${got}`); };
  fs.mkdir(d);
  fs.write(f, "old");
  for (const end of ["/", "//", "\\"]) {
    for (const [what, call, folder, file] of [
      ["list", p => String(fs.list(p)), "f", "null"], ["isDir", fs.isDir, true, false], ["exists", fs.exists, true, false], ["mkdir", fs.mkdir, true, false],
      ["read", fs.read, null, null], ["size", fs.size, null, null], ["write", p => fs.write(p, "new"), false, false], ["append", p => fs.append(p, "new"), false, false],
      ["rename", p => fs.rename(p, d + "/n"), false, false], ["rename to", p => fs.rename(f, p), false, false], ["remove", fs.remove, false, false],
    ]) {
      fs.list(d);
      is(`${what} of a folder with ${end}`, call(d + end), folder);
      fs.list(d);
      is(`${what} of a file with ${end}`, call(f + end), file);
    }
  }
  is("a new file", fs.write(d + "/n/", "new"), false);
  is("the file", fs.read(f), "old");
  is("the folder", fs.list(d).join(), "f");
  fs.remove(f);
  is("a file that is gone", fs.exists(f), false);
  is("remove of an empty folder", fs.remove(d + "/"), true);
  return wrong.length === 0 || wrong.join("; ");
});

await pause();

// Three things go through the filesystem in parts: a text, what is added to it, and the read.
check("fs.write and fs.append store a long text whole", () => {
  if (!fs.available()) return new Skip("no storage");
  const p = "/selftest-long.txt", text = Array.from({ length: 5000 }, (_, i) => i).join();
  const said = fs.write(p, text) + "," + fs.append(p, text) + "," + fs.size(p);
  const back = fs.read(p) === text + text;
  fs.remove(p);
  return back && said === `true,true,${2 * text.length}` || `${said} ${back}`;
});

await pause();

// The layer writes in pieces of 64 KB, and what is appended here begins in the middle of a
// sector. The text is the same nowhere, so a piece that is missing, doubled or in the wrong
// place shows. On the card only: in flash this is 65 sectors each time.
check("fs.write and fs.append store a text of more than one piece whole", () => {
  if (!fs.available()) return new Skip("no storage");
  const p = "/selftest-pieces.txt", wrong = [];
  const text = Array.from({ length: 24000 }, (_, i) => i).join().slice(0, 130000);
  const is = (what, want) => {
    const got = fs.read(p);
    if (got === want) return;
    let at = 0;
    while (got !== null && at < got.length && got[at] === want[at]) at++;
    wrong.push(`${what}: ${got === null ? "nothing read" : `${got.length} characters, wrong from ${at} on`}`);
  };
  try {
    if (!fs.write(p, "x")) return "nothing can be written";
    let flash = false;
    try { flash = fs.exists("flash:" + p); } catch (e) {}
    if (flash) return new Skip("no card");
    if (!fs.write(p, text)) wrong.push("the write failed");
    is("written", text);
    if (!fs.append(p, text)) wrong.push("the append failed");
    is("appended", text + text);
  } finally {
    fs.remove(p);
  }
  if (fs.exists(p)) wrong.push("the file is still there");
  return wrong.length === 0 || wrong.join("; ");
});

await pause();

// Over a file that is there, a text goes into its first sector in place if both fit. Seen by
// what it costs in flash: a file that is removed and made again is eight sectors, one that is
// emptied and filled seven, and one written in place two. Up to two more can come from wear
// levelling, which moves a sector after every 16.
check("fs.write over a small file in flash is quick, and leaves the new text alone", () => {
  const p = "flash:/selftest-over.txt";
  try { fs.remove(p); } catch (e) { return new Skip("no flash"); }
  const text = (n, c) => c.repeat(n), wrong = [];
  for (const [from, to] of [[100, 40], [40, 100], [4096, 1], [4097, 4096]]) {
    const said = [fs.write(p, text(from, "a")), fs.write(p, text(to, "b"))].join();
    if (said !== "true,true" || fs.read(p) !== text(to, "b")) wrong.push(`${to} over ${from}: ${said} ${fs.size(p)}`);
  }
  const ms = call => { const t = sys.uptime(); if (!call()) wrong.push("a timed call failed"); return sys.uptime() - t; };
  fs.write(p, text(100, "a"));
  const over = ms(() => fs.write(p, text(100, "b")));
  const same = ms(() => fs.write(p, text(100, "b")));
  const anew = ms(() => fs.remove(p) && fs.write(p, text(100, "c")));
  fs.remove(p);
  if (over * 2 > anew) wrong.push(`${over} ms in place, ${anew} ms anew`);
  if (same * 2 > over) wrong.push(`${same} ms for the text that is there, ${over} ms for another`);
  return wrong.length === 0 || wrong.join("; ");
});
await pause();

check("fs.rename does not move a file to the other filesystem", () => {
  if (!fs.available()) return new Skip("no storage");
  const p = "/selftest-move.txt", there = "flash:" + p;
  fs.write(p, "x");
  let flash = null;
  try { flash = fs.exists(there); } catch (e) {}
  const moved = flash === false && fs.rename(p, there);
  const after = flash === false && fs.remove(there);
  fs.remove(p);
  if (flash !== false) return new Skip(flash ? "no card" : "no flash");
  return !moved && !after;
});

await pause();
check("fs.read of a file over 256 KB throws a RangeError", () => {
  if (!fs.available()) return new Skip("no storage");
  const p = "/selftest-big.txt", part = "0123456789abcdef".repeat(4096);
  let said = "";
  fs.remove(p);
  for (let i = 0; i < 4; i++) fs.append(p, part);
  const full = (fs.read(p) || "").length;
  fs.append(p, "x");
  try { fs.read(p); } catch (e) { said = e.name; }
  fs.remove(p);
  return full === 256 * 1024 && said === "RangeError" || `${full} ${said}`;
});
await pause();

// ---------------------------------------------------------------- the clock
// A board that has just joined a network has its answer within some seconds, if it gets one.
if (typeof sys.time === "function") {
  const until = sys.uptime() + 8000;
  while (sys.time() === null && wifi.status().connected && sys.uptime() < until) await pause();
}
check("sys.time() is null or what Date says, and never a time in 1970", () => {
  const t = sys.time(), d = Date.now();
  return (t === null ? d < Date.UTC(2026, 0, 1) : t >= Date.UTC(2026, 0, 1) && d - t >= 0 && d - t < 100) || `${t} ${d}`;
});
check("a time server has set the clock", () =>
  sys.time() !== null || new Skip(wifi.status().connected ? "no answer from one" : "not connected"));

// Writes NVS, so put back whatever was set before the test ran.
check("sys.timezone() is what Date goes by, summer time included", () => {
  const before = sys.timezone(), seen = [];
  for (const zone of ["CET-1CEST,M3.5.0,M10.5.0/3", "EST5EDT,M3.2.0,M11.1.0", "<+0545>-5:45", "AEST-10AEDT,M10.1.0,M4.1.0/3", null]) {
    seen.push(sys.timezone(zone) && sys.timezone() === zone);
    for (const month of [0, 6]) {
      const d = new Date(Date.UTC(2026, month, 15, 12));
      seen.push(`${d.getHours()}:${d.getMinutes()}`);
    }
  }
  sys.timezone(before);
  seen.push(sys.timezone() === before);
  return String(seen) === "true,13:0,14:0,true,7:0,8:0,true,17:45,17:45,true,23:0,22:0,true,12:0,12:0,true" || String(seen);
});
check("a change of time before midnight comes at the right second, and sys.utcOffset() says the same", () => {
  const before = sys.timezone(), seen = [], nuuk = "<-02>2<-01>,M3.5.0/-1,M10.5.0/0";
  const at = [Date.UTC(2026, 0, 15), Date.UTC(2026, 2, 29, 1), Date.UTC(2026, 9, 25, 1)].flatMap(t => [t - 1000, t]);
  const other = at.map(ms => sys.utcOffset(nuuk, ms));
  seen.push(sys.timezone() === before, sys.timezone(nuuk), ...at.map(ms => -new Date(ms).getTimezoneOffset()));
  sys.timezone(before);
  return String([...seen, ...other]) === "true,true" + ",-120,-120,-120,-60,-60,-120".repeat(2) || String([...seen, ...other]);
});
check("sys.utcOffset() refuses what is no zone or no time", () => {
  const refused = (...args) => { try { sys.utcOffset(...args); } catch (e) { return e instanceof TypeError; } };
  return sys.utcOffset(null, 0) === 0 && refused("Europe/Berlin", 0) && refused("CET-1", NaN) && refused("CET-1");
});
check("sys.timezone() refuses what the C library would take for UTC", () => {
  const before = sys.timezone();
  const bad = ["Europe/Berlin", "CET-1CEST", "", "CET-1\0", 1, undefined, {}];
  return bad.every(zone => {
    try { sys.timezone(zone); return false; } catch (e) { return e instanceof TypeError; }
  }) && sys.timezone() === before;
});

// ---------------------------------------------------------------- network
check("wifi.status has the expected shape", () => {
  const s = wifi.status();
  return typeof s.connected === "boolean" && typeof s.ssid === "string" &&
         typeof s.ip === "string" && typeof s.saved === "boolean";
});

check("wifi.status never leaks the password", () => {
  const s = wifi.status();
  return !("password" in s) && !("pass" in s);
});

check("fetch exists", () => typeof fetch === "function");

check("fetch without a connection fails fast", () => {
  if (wifi.status().connected) return new Skip("connected");
  return threw(() => fetch("http://example.com"));
});

// The inner call takes the one slot there is. Firmware that checks the slot before
// it converts the url starts two, and loses the inner promise.
check("fetch from the url of another is the one that runs", () => {
  if (!wifi.status().connected) return new Skip("not connected");
  let said = "started";
  const url = { toString() { fetch("http://127.0.0.1/").catch(() => {}); return "http://127.0.0.1/"; } };
  try { fetch(url).catch(() => {}); } catch (e) { said = e.message; }
  return said === "a fetch is already in flight" || said;
});

// A request in flight, or no network, is what a url that fits is refused for here.
check("fetch refuses a url that is too long, before anything else", () => {
  const why = n => {
    try { fetch("http://127.0.0.1/".padEnd(n, "x")).catch(() => {}); return "started"; }
    catch (e) { return e instanceof TypeError ? e.message : "other"; }
  };
  const said = why(512);
  return said === "fetch(url) takes a url of at most 511 bytes, and this one has 512" && why(511) === "other" || said;
});

check("fetch refuses a url with a control character in it", () => {
  const why = url => { try { fetch(url).catch(() => {}); return "started"; } catch (e) { return e instanceof TypeError ? e.message : "other"; } };
  const wrong = ["http://127.0.0.1/\tx", "http://127.0.0.1/\r\nx: y", "http://127.0.0.1/\0x"].map(why).filter(said => !said.includes("control character"));
  return wrong.length === 0 || wrong.join("; ");
});

// wifi.save() with a password whose conversion throws has no check here. Firmware
// that gets it wrong stores what it was given with an empty password, and nothing a
// script can do first makes that safe for the network the board has saved. Nor could
// this see it, since wifi.status() does not tell one saved network from another.
// test_wifi in the host build has it, against storage it can read. Nor has what wifi.save()
// refuses and what it and wifi.forget() say when storing fails: firmware that gets the first
// wrong stores it, and a script cannot make storing fail.

// ---------------------------------------------------------------- app switching
check("sys.launch exists and defers", () => {
  // Calling it would switch apps out from under the test, and so would a path that firmware
  // takes which should refuse it (test_wifi in the host build has those), so only check the
  // shape. The switch itself is exercised by the launcher.
  return typeof sys.launch === "function";
});

// What the handlers do as the app is left is for the app after it to see: switchApps().
check("sys.onExit() takes a function, and returns one that returns nothing, however often", () => {
  const off = sys.onExit(() => {});
  return typeof off === "function" && off() === undefined && off() === undefined;
});
check("onExit() rejects anything else", () =>
  [[], [null], ["f"], [{}]].every(args => {
    try { sys.onExit(...args); return false; } catch (e) { return e instanceof TypeError; }
  }));

// ---------------------------------------------------------------- pinning
// Writes NVS, so put back whatever was pinned before the test ran.
const pinnedBefore = sys.pinned();

check("sys.pinned reports a path or null", () =>
  pinnedBefore === null || typeof pinnedBefore === "string");

check("pin/pinned/unpin round-trip", () => {
  const p = "/apps/selftest-pin.js";
  const set = sys.pin(p) && sys.pinned() === p;
  const cleared = sys.unpin() && sys.pinned() === null;
  return set && cleared;
});

check("pin() rejects a relative path", () => threw(() => sys.pin("apps/x.js")));
check("pin() rejects a path that the filesystem would end early", () =>
  ["/apps/x.js\tx", "/apps/x.js\0x", "flash:/apps/x.js\n"].every(path => threw(() => sys.pin(path))));
// One that is taken would end this run, before the line that push.ps1 -Until waits for.
check("sys.launch refuses a path with a control character in it", () =>
  ["/selftest-none.js\tx", "/selftest-none.js\0x", "flash:/selftest-none.js\n"].every(path => threw(() => sys.launch(path))));
// Firmware that says it otherwise refuses the path too, so that nothing is launched.
check("sys.launch names its limit for a path that is too long", () => {
  try { sys.launch("/selftest-none.js".padEnd(128, "x")); return "it returned"; }
  catch (e) { return (e instanceof RangeError && e.message === "launch(name) takes a path of at most 127 bytes, and this one has 128") || e.message; }
});
check("pin() rejects a missing argument", () => threw(() => sys.pin()));

if (pinnedBefore) sys.pin(pinnedBefore);
check("the pin the board had is back", () => sys.pinned() === pinnedBefore);

// ---------------------------------------------------------------- events
check("on() returns the widget", () => {
  const b = lv.button(panel, { text: "e", w: 20, h: 20 });
  return b.on("click", () => {}) === b;
});

check("on() accepts longpress", () => {
  const b = lv.button(panel, { text: "l", w: 20, h: 20 });
  return b.on("longpress", () => {}) === b;
});

check("on() accepts release", () => {
  const b = lv.button(panel, { text: "r", w: 20, h: 20 });
  return b.on("release", () => {}) === b;
});

// ---------------------------------------------------------------- sys / console
check("sys.heap reports both pools", () => {
  const h = sys.heap();
  return h.internal > 0 && h.psram > 0;
});
check("sys.heap has the largest piece and the least that was free of each", () => {
  const h = sys.heap();
  const fits = p => h[p + "Largest"] > 0 && h[p + "Largest"] <= h[p] && h[p + "Min"] > 0 && h[p + "Min"] <= h[p];
  return fits("internal") && fits("psram") || JSON.stringify(h);
});
check("sys.gc() frees cycles, and counts what is kept", () => {
  const cycles = () => Array.from({ length: 200 }, () => { const o = {}; o.o = o; return o; });
  let before;
  // The first round makes what stays: functions of the engine's own, and a result of sys.gc().
  for (let i = 0; i < 2; i++) { cycles(); "x".repeat(2); before = sys.gc(); }
  cycles();
  const dropped = sys.gc();
  const kept = cycles();
  kept[0].text = "x".repeat(50000);
  const after = sys.gc();
  // The result in `dropped` is another object that is held, and an array.
  return dropped.objects === before.objects && after.objects === before.objects + 202 &&
    after.bytes - dropped.bytes > 50000 + 200 * 16 && after.blocks > dropped.blocks + 200 ||
    JSON.stringify([before, dropped, after]);
});
// Nothing but its own callback refers to this handle. The second run needs it to be there
// after the first one has collected.
const collected = [];
(() => {
  const own = lv.timer(20, () => {
    collected.push(sys.gc().objects);
    if (collected.length === 1) own.restart();
  }, { once: true });
})();
// Some 94 with the stack kJsvmTaskStackBytes gives, and fewer on a board that gives less.
check("a script can call 80 deep, and past the limit gets a RangeError", () => {
  let calls = 0;
  const f = () => { calls++; return f() + 1; };
  try { f(); } catch (e) { return e instanceof RangeError && calls >= 80 || `${calls} calls, then ${e}`; }
});
check("sys.info says which build this is, or that nobody did", () => {
  const { commit, built } = sys.info();
  console.log(`  (firmware ${commit}, built ${built})`);
  return (commit === null || /^[0-9a-f]{7,}(-dirty)?$/.test(commit)) &&
    (built === null || new Date(built).toISOString() === built.replace("Z", ".000Z"));
});
check("sys.info identifies the chip", () => sys.info().model.indexOf("ESP32") === 0);
check("sys.uptime advances", () => sys.uptime() > 0);
check("sys.fps returns a number", () => typeof sys.fps() === "number");
check("sys.battery is a number or null", () => {
  const b = sys.battery();
  return b === null || typeof b === "number";
});
check("sys.backlight accepts a percent", () => { sys.backlight(80); return true; });
check("sys.backlight() reads the level in force", () => {
  const seen = [30, 62.7, -5, 999, 80].map(v => { sys.backlight(v); return sys.backlight(); });
  return String(seen) === "30,62,0,100,80" || String(seen);
});
// The panel is at 80 from the check above, and staying there is half of what
// these assert: converting any of them would dim it to the PWM floor. Watching the
// panel not change is the eye-checkable half. TypeError is pinned rather than
// using threw(), because the error type is the part a script would branch on.
check("sys.backlight rejects undefined", () => {
  try { sys.backlight(undefined); return false; } catch (e) { return e instanceof TypeError; }
});
// null is the one worth having on hardware: JSON has no undefined, so a config
// read off the card with a missing brightness arrives here as null, and JS would
// convert it to 0.
check("sys.backlight rejects null", () => {
  try { sys.backlight(null); return false; } catch (e) { return e instanceof TypeError; }
});
check("sys.backlight rejects a string", () => {
  try { sys.backlight("80"); return false; } catch (e) { return e instanceof TypeError; }
});
check("sys.backlight keeps its level when it refuses one", () => sys.backlight() === 80);
check("sys.backlight still accepts 0 deliberately", () => {
  sys.backlight(0);
  sys.backlight(80);
  return true;
});
check("console.log accepts many args", () => { console.log("  (console ok)", 1, true); return true; });
// What it prints is for the eye: "Symbol(x) (unprintable) (unprintable) end". A script sees that
// nothing is thrown, and that the error of the last one is let go: an engine that is left with
// it pending keeps it alive until something else throws. test_wifi in the host build reads the
// line, and test_runaway has the one whose time runs out.
check("console.log prints what has no text, and throws for none and keeps none", () => {
  let last;
  const bad = { toString() { const e = new Error("no"); last = new WeakRef(e); throw e; } };
  console.log("  (console:", Symbol("x"), Object.create(null), bad, "end)");
  return last.deref() === undefined || "the error is still there";
});
check("what a setter on Object.prototype throws comes out of the call that filled an object", () => {
  Object.defineProperty(Object.prototype, "psram", { configurable: true, set() { throw new Error("no"); } });
  try { sys.heap(); return "it returned"; } catch (e) { return e.message === "no" || e.message; }
  finally { delete Object.prototype.psram; }
});
// The setters after the one that throws catch what they can, which must not be its error.
check("and no other setter runs after it", () => {
  const w = lv.obj(scr), wrong = [];
  const calls = [["sys.heap()", () => sys.heap()], ["lv.size()", () => lv.size()], [".bounds()", () => w.bounds()]];
  if (fs.available()) calls.push(["fs.list()", () => fs.list("/")]);
  for (const [name, call] of calls) {
    const made = call(), on = Array.isArray(made) ? Array.prototype : Object.prototype, keys = Object.keys(made);
    if (!keys.length) continue;
    let ran = 0, inside = false, said = "it returned";
    for (const key of keys) Object.defineProperty(on, key, { configurable: true, set() {
      if (inside) return;
      if (ran++ === 0) throw new Error("no");
      inside = true;
      try { lv.size(); } catch {}
      inside = false;
    } });
    try { call(); } catch (e) { said = e.message; } finally { for (const key of keys) delete on[key]; }
    if (said !== "no" || ran !== 1) wrong.push(name + ": " + said + " after " + ran);
  }
  w.delete();
  return wrong.length === 0 || wrong.join("; ");
});

await pause();

// 9 MB of each, and there are 8. The engine counts neither texts nor buffers of this size
// when it decides whether to collect.
check("texts of 100 KB in cycles are collected before memory runs out", () => {
  const text = "x".repeat(100 * 1024);
  for (let i = 0; i < 90; i++) { const o = { text: ["", text].join("y") }; o.o = o; }
  return true;
});
check("so are buffers", () => {
  for (let i = 0; i < 90; i++) { const o = { buffer: new Uint8Array(100 * 1024) }; o.o = o; }
  return true;
});
// The engine takes its small pieces from pages it has already, so the first call of a hook
// after a collection can be the one for the next large piece.
check("and pieces of a third of what is free", () => {
  sys.gc();
  const size = sys.heap().psram * 0.35 | 0;
  for (let i = 0; i < 8; i++) { const o = { buffer: new Uint8Array(size) }; o.o = o; }
  return true;
});
// One comes once half of what the last one left is used. So 57% of what is free now brings
// one, unless a collection after the first 42% counts.
check("sys.gc() counts as a collection, and no other follows for nothing", () => {
  sys.gc();
  const free = sys.heap().psram;
  const take = part => Array.from({ length: free * part / 102400 | 0 }, () => new Uint8Array(100 * 1024));
  const held = [take(0.42)];
  sys.gc();
  const dropped = new WeakRef((() => { const o = {}; o.o = o; return o; })());
  held.push(take(0.15));
  return dropped.deref() !== undefined || `collected with ${sys.heap().psram} of ${free} free`;
});

await pause();

// ---------------------------------------------------------------- LVGL's memory
//
// Firmware that does not stop a script in time halts or restarts in one of these.

// Runs fn until it throws a RangeError, and answers how often it did not.
const untilFull = fn => {
  for (let n = 0; n < 1e5; n++) {
    try { fn(n); } catch (e) { if (e instanceof RangeError) return n; throw e; }
  }
  throw new Error("it never threw");
};
const memoryIs = what => console.log(`  (${what}: ${sys.info().lvglFree} bytes of LVGL's memory free)`);

check("sys.info() reads LVGL's free memory, and a widget takes some", () => {
  const before = sys.info().lvglFree, w = lv.keyboard(scr, { hidden: true }), during = sys.info().lvglFree;
  w.delete();
  const after = sys.info().lvglFree;
  return during < before - 1000 && after > before - 500 || [before, during, after].join();
});
check("a text too long for LVGL is a RangeError that changes nothing", () => {
  const field = lv.textarea(scr, { hidden: true, password: true, value: "was" });
  const roller = lv.roller(scr, { hidden: true, infinite: true, options: ["was"], value: 0 }), list = lv.list(scr, { hidden: true });
  const long = "a".repeat(9e5), some = "a".repeat(9e4);  // one that fits in no way, and one that does not fit as often as it is copied
  const seen = [() => lv.label(scr, { text: long }), () => list.add(long), () => field.set({ placeholder: long }),
                () => field.value(some), () => field.set({ value: some }), () => roller.set({ options: [some] })]
    .map(fn => { try { fn(); return "nothing"; } catch (e) { return e.name; } });
  seen.push(field.value(), list.add("fits").index());
  for (const w of [field, roller, list]) w.delete();
  return String(seen) === "RangeError,".repeat(6) + "was,0" || String(seen);
});
check("too many timers are a RangeError", () => {
  const timers = [];
  const n = untilFull(() => timers.push(lv.timer(1e6, () => {})));
  for (const t of timers) t.stop();
  lv.timer(1e6, () => {}).stop();
  return n > 1000 || n;
});

// Each link makes the next one first, which is due before it has returned. LVGL's own timers,
// the display's among them, are as old as this one or older.
{
  let beside = 0, links = 0;
  const older = lv.timer(10, () => { beside++; });
  await new Promise(done => {
    const link = () => {
      if (++links < 20) lv.timer(10, link, { once: true });
      const until = sys.uptime() + 20;
      while (sys.uptime() < until);
      if (links === 20) done();
    };
    link();
  });
  older.stop();
  check("a chain of one-shots slower than their period leaves other timers their turn", () => beside >= 18 || beside);
}

// ---------------------------------------------------------------- async
let asyncPending = 6;
const asyncDone = () => { if (--asyncPending === 0) crowding.restart(); };

// REGRESSION: a timer that stops itself. Stopping your own timer from inside its
// callback used to free the running closure and panic the board.
let oneshotRan = 0;
const oneshot = lv.timer(120, () => {
  oneshotRan++;
  oneshot.stop();
  check("timer callback survives stopping itself", () => true);
  check("stop() twice is a harmless no-op", () => { oneshot.stop(); return true; });
  asyncDone();
});

// A repeating timer must actually repeat, then stop on request.
let ticks = 0;
const repeater = lv.timer(60, () => {
  if (++ticks >= 3) {
    repeater.stop();
    check("repeating timer fired 3 times", () => ticks === 3);
    asyncDone();
  }
});

// uptime() has to be a clock a script can measure with: whole milliseconds that
// agree with the timers. The far timer has a period too long for an int32_t, which
// has to wait rather than fire at the floor.
let farFired = 0;
const far = lv.timer(30 * 86400000, () => { farFired++; });
const t0 = sys.uptime();
const clock = lv.timer(300, () => {
  const t1 = sys.uptime();
  clock.stop();
  far.stop();
  check("sys.uptime is a whole number", () => Number.isInteger(t0) && Number.isInteger(t1));
  check("sys.uptime keeps time with lv.timer", () => {
    const took = t1 - t0;
    return (took >= 300 && took < 1000) || took;
  });
  check("a 30-day timer has not fired", () => farFired === 0);
  check("a call to timer() that threw made no timer", () => strayTicks === 0 || strayTicks);
  asyncDone();
});

// Timers that fire once, and starting one again. Each list holds when its timer fired.
const fires = { plain: [], late: [], self: [], stopped: [], revived: [], again: [], repeating: [] };
const o0 = sys.uptime();
let lastRestart = 0;
const oneShot = (name, ms, then = () => {}, options = { once: true }) => {
  const t = lv.timer(ms, () => { fires[name].push(sys.uptime() - o0); then(t); }, options);
  return t;
};
check("a one-shot timer can be stopped and started again", () => {
  oneShot("plain", 60);
  oneShot("self", 60, t => { t.stop(); if (fires.self.length < 3) t.restart(); });
  oneShot("stopped", 60).stop();
  const revived = oneShot("revived", 60);
  revived.stop();
  revived.restart();
  const again = oneShot("again", 60);
  lv.timer(200, () => again.restart(), { once: true });
  const repeating = oneShot("repeating", 100, t => { if (fires.repeating.length === 3) t.stop(); }, {});
  repeating.stop();
  repeating.restart();
  const late = oneShot("late", 100);
  let puts = 0;
  const user = lv.timer(40, () => {
    late.restart();
    lastRestart = sys.uptime() - o0;
    if (++puts === 5) user.stop();
  });
  return true;
});
const settled = lv.timer(900, () => {
  settled.stop();
  const seen = name => `${name}: ${fires[name]}`;
  check("a one-shot timer fires once, when it is due", () => {
    const [at, ...more] = fires.plain;
    return (at >= 60 && at < 200 && more.length === 0) || seen("plain");
  });
  check("a one-shot timer put off fires once, a period after the last time", () => {
    const [at, ...more] = fires.late;
    return (at >= lastRestart + 99 && at < lastRestart + 250 && more.length === 0) || `${seen("late")}, last put off at ${lastRestart}`;
  });
  check("sys.gc() in a timer leaves a handle that only its callback has, which can restart it", () =>
    collected.length === 2 && collected.every(n => n > 100) || String(collected));
  check("a one-shot timer may restart itself", () => fires.self.length === 3 || seen("self"));
  check("a one-shot timer stopped in time never fires", () => fires.stopped.length === 0 || seen("stopped"));
  check("a stopped one-shot that is restarted fires once", () => fires.revived.length === 1 || seen("revived"));
  check("a one-shot that has fired fires once more if restarted", () =>
    (fires.again.length === 2 && fires.again[1] >= 259) || seen("again"));
  check("a stopped repeating timer that is restarted repeats", () => fires.repeating.length === 3 || seen("repeating"));
  asyncDone();
});

// LVGL sizes a buffer by the room inside a chart's padding, and when that is less than
// nothing it can write past the end: five points and a padding just over half the width
// are enough for a panic. Making a chart with -1 points or a million halts firmware that
// does not hold the count to what fits. Neither the count nor the drawing can be read
// back, so the check is that the board gets past both.
const cramped = [
  { w: 60, h: 60, pad: 31, points: 400, divs: [3, 5] }, { w: 60, h: 60, pad: 30, points: 400 },
  { w: 60, h: 60, pad: 31, points: 5 }, { w: 60, h: 60, pad: 32, points: 5 }, { w: 60, h: 60, pad: 33, points: 5 },
  { w: 60, h: 60, pad: 34, points: 5 }, { w: 60, h: 60, border: 40, points: 4 }, { w: 0, points: 1 },
  { w: 60, h: 60, points: -1 }, { w: 60, h: 60, points: 1e6 }, { w: 60, h: 60, points: 2 ** 30 },
  { w: 60, h: 60, points: 5, range: [-3e9, 3e9] },  // the layer stands in for LVGL's arithmetic here
];
let crampedBox, crampedCharts;
const drawing = lv.timer(100, () => {
  if (!crampedBox) {
    crampedBox = lv.obj(scr, { w: 320, h: 130, pad: 0, border: 0, scroll: false });
    crampedCharts = cramped.map((props, i) => {
      console.log("next: making a chart " + JSON.stringify(props) + " (a halt or a reset here is its points)");
      const c = lv.chart(crampedBox, { border: 0, x: (i % 6) * 50, y: i < 6 ? 0 : 62, ...props });
      for (const v of [10, 90, 40, 60]) c.push(v);
      if (props.range) c.set({ points: 3 });
      return c;
    });
    console.log("next: drawing charts with no room (a panic here means that LVGL got at one)");
    return;
  }
  drawing.stop();
  check("charts with no room or too many points are drawn and still answer", () => {
    const boxes = crampedCharts.map(c => c.set({ w: 60, h: 60, pad: 0, border: 0 }).bounds());
    crampedBox.delete();
    return boxes.every(b => b.w === 60 && b.h === 60) || JSON.stringify(boxes);
  });
  asyncDone();
});

// A list of an app that never stops adding to it, and boxes in one that puts each into the
// last. LVGL needs memory and stack to draw as well, and memory to change what is there, so
// that is tried while it is full. It holds up every timer, and leaves no memory for a new
// one, so it waits for the other checks.
let crowd, nest, crowded = 0, nested = 0;
const crowding = lv.timer(100, () => {
  if (!crowd) {
    nest = lv.obj(scr, { w: 100, h: 60 });
    let inner = nest;
    nested = untilFull(() => { inner = lv.obj(inner, { w: "100%", h: "100%", pad: 0, border: 0 }); });
    console.log(`  (${nested} boxes inside one another)`);
    crowd = lv.list(scr, { w: 200, h: 172 });
    crowded = untilFull(i => crowd.add("row " + i));
    memoryIs(`${crowded} rows`);
    console.log("next: drawing them (a halt or a restart here means that LVGL had no memory or stack left)");
    return;
  }
  crowding.stop();
  check("a script that makes too many widgets gets a RangeError, and the board goes on", () => {
    const full = untilFull(() => crowd.add("one more"));
    crowd.set({ pad: 2, bg: "#203040" }).on("click", () => {});
    crowd.clean();
    const again = crowd.add("room again").index();
    crowd.delete();
    nest.delete();
    memoryIs("cleaned");
    return crowded > 200 && full < 50 && again === 0 || [crowded, full, again].join();
  });
  check("widgets too deep inside one another are a RangeError", () => nested >= 35 && nested < 100 || nested);
  switchApps().catch(failedOutside);
});
crowding.stop();

// No script can read the serial port, but a reason is asked for its text when it is said there.
{
  const said = [];
  const rejects = what => Promise.reject({ toString() { said.push(what); return `${what}, which is part of the test`; } });
  const nine = async () => { for (let i = 0; i < 9; i++) await null; };
  rejects("nobody handles it");
  rejects("handled at once").catch(() => {});
  const p = rejects("handled nine jobs later");
  nine().then(() => p.catch(() => {}));
  await pause(50);
  check("a rejection that nothing handles is said over serial, once, and no other", () =>
    String(said) === "nobody handles it" || String(said));
  said.length = 0;
  for (let i = 0; i < 40; i++) rejects(i);
  await pause(50);
  check("of many at once the first five are", () => String(said) === "0,1,2,3,4" || String(said));
}

// Promises only resolve if the host pumps QuickJS's job queue.
Promise.resolve(21)
  .then(v => v * 2)
  .then(v => {
    check("promise chain resolves (job pump alive)", () => v === 42);
    return (async () => "awaited")();
  })
  .then(v => {
    check("async/await resolves", () => v === "awaited");
    asyncDone();
  });

function summarize(pass, fail, skips) {
  console.log(`SELFTEST ${pass} passed, ${fail} failed${skips ? `, ${skips} skipped` : ""}`);
  lv.label(lv.screen(), {
    align: "bottom-mid", y: -2, font: 16,
    color: fail === 0 ? "#4CAF50" : "#FF5252",
    text: fail === 0 ? `all ${pass} checks passed` : `${fail} of ${pass + fail} FAILED`,
  });
}

// Where the screen is and where it puts what is on it, which its place, padding, border, font
// and layout all change. Nothing can read its colors or its flags.
function screenLooks() {
  const screen = lv.screen(), on = [lv.label(screen, { text: "a" }), lv.box(screen, { w: "50%", h: "50%" })];
  const looks = JSON.stringify([screen, ...on].map(w => w.bounds()));
  on.forEach(w => w.delete());
  return looks;
}

// The last checks are about what one app leaves the next, so the next one has to
// make them: a script written here from the source of the function below, which is
// why that uses nothing from outside itself but summarize() and screenLooks(). It removes its own
// file, so a reload after it finds nothing and falls back to the launcher.
//
// Then that one hangs, which the firmware has to end. The launcher comes up in its place,
// and if this script is that, it finds HUNG and makes the checks that are left.
function nextApp(path, log, hung, wanted, looked, pass, fail, skips) {
  const is = (name, got, want) => {
    if (got === want) { pass++; console.log("PASS " + name); }
    else { fail++; console.log(`FAIL ${name}: got ${got}, wanted ${want}`); }
  };
  const reads = (name, want) => {
    let level;
    try { level = sys.backlight(); } catch (e) { level = e.message; }
    is(name, level, want);
  };
  const started = sys.uptime();
  fs.remove(path);
  reads("an app starts at the board's backlight level, not the last app's", wanted);
  is("and with a screen that has nothing of the last app's", screenLooks(), looked);
  sys.backlight(55);
  const t = lv.timer(50, () => {
    t.stop();
    reads("a backlight level set while an app starts stands", 55);
    is("a script goes on behind a NUL", globalThis.behindNul, true);
    // Read only now, because a timer of the last app would have added a line by then.
    const said = (fs.read(log) || "").trim().split("\n");
    const took = started - Number(said.pop());
    is("exit handlers run before the next app, the newest first, and none after the time is up", said.join(), "first,looping");
    is("and one that never returns is stopped after two seconds", took >= 2000 && took < 4000 || took + " ms", true);
    fs.remove(log);
    sys.backlight(wanted === null ? 80 : wanted);
    if (hung === null) {
      console.log("SKIP an app that hangs: this script is not the launcher");
      summarize(pass, fail, skips + 1);
      return;
    }
    sys.onExit(() => fs.write(log, "left"));
    fs.write(hung, JSON.stringify({ pass, fail, skips, at: sys.uptime() }));
    // Each read takes long enough that the engine would be minutes in asking for the time.
    lv.timer(10, () => { while (true) fs.read("/app.js"); });
  });
}

// What the app that hung left for this one, or null. A file from before a reset, or from a
// board that hung for good, is not from a moment ago.
function hungBefore() {
  let left = null;
  try {
    left = JSON.parse(fs.read(HUNG));
    fs.remove(HUNG);
  } catch (e) {}
  const ago = left ? sys.uptime() - left.at : -1;
  return ago >= 0 && ago < 30000 ? left : null;
}

function finish(left) {
  const took = sys.uptime() - left.at;
  ({ pass, fail, skips } = left);
  check("an app that hangs is ended after five seconds, and the launcher takes its place", () =>
    took >= 5000 && took < 9000 || took + " ms");
  check("and its exit handler ran", () => fs.read(EXIT_LOG) === "left");
  fs.remove(EXIT_LOG);
  summarize(pass, fail, skips);
}

async function switchApps() {
  // LVGL draws nothing on a screen that is hidden, and the frames are counted once a second.
  // This never asks for `hidden: false`, which restarts the board if LVGL has one.
  const turning = lv.spinner(scr.set({ hidden: true }), { w: 30, h: 30 });
  await pause(2100);
  check("the screen cannot be hidden", () => sys.fps() > 0);
  turning.delete();

  const hung = new Error().stack.includes("/app.js:") ? HUNG : null;
  const args = [NEXT_APP, EXIT_LOG, hung, levelAtStart, screenAtStart, pass, fail, skips].map(a => JSON.stringify(a));
  const source = `${summarize}\n${screenLooks}\n${nextApp}\nnextApp(${args});\n// \0\nglobalThis.behindNul = true;\n`;
  if (!fs.available() || !fs.write(NEXT_APP, source) || fs.read(NEXT_APP) !== source) {
    check("what one app leaves the next", () => new Skip("no storage to put a second app on"));
    summarize(pass, fail, skips);
    return;
  }
  sys.backlight(levelAtStart === 10 ? 20 : 10);

  // The last of these runs first. If the launch in there counted, the board would leave
  // the next app before that had printed its SELFTEST line. The first of them to run takes
  // the time, which is that of all of them together.
  const say = line => fs.append(EXIT_LOG, line + "\n");
  fs.remove(EXIT_LOG);
  sys.onExit(() => say("out of time"));
  let began;
  sys.onExit(() => { say("looping\n" + began); while (true) {} });
  const off = sys.onExit(() => say("taken back"));
  sys.onExit(() => { throw new Error("this one is part of the test"); });
  sys.onExit(() => {
    began = sys.uptime();
    off();
    sys.launch("/selftest-nowhere.js");
    lv.timer(10, () => say("timer"));
    lv.label(lv.screen(), { text: "late" });
    say("first");
  });
  scr.set({ x: 9, y: 7, pad: 12, border: 3, font: 28, flex: "column", hidden: true });
  sys.launch(NEXT_APP);
}

console.log("selftest: synchronous checks done, waiting on timers/promises");

})().catch(failedOutside);
