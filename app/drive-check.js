// drive-check.js — widgets for tools/drive-check.ps1 to touch.
//
// Not an app: that script sends it to /drive-check.js, moves a finger over it with the
// firmware's `touch` command, reads the screen with `tree`, and removes it again. Run
//
//   .\tools\drive-check.ps1
//
// Everything a widget raises goes into `heard`, which the script takes over serial.

let heard = [];

function listen(widget, name, ...events) {
  for (const event of events) {
    const valued = event === "change" && widget.value() !== undefined;
    widget.on(event, w => { heard.push(name + ":" + event + (valued ? "=" + w.value() : "")); });
  }
  return widget;
}

// What was heard since the last time, once.
function take() {
  const all = heard.join(" ");
  heard = [];
  return all;
}

const TOUCH = ["press", "longpress", "release", "click"];
const S = lv.size();
lv.screen().set({ pad: 0, scroll: false });

const tabs = lv.tabview(lv.screen(), { w: "100%", h: "100%", bar: 30 });
listen(tabs, "tabs", "change");

const first = tabs.addTab("Touch").set({ pad: 0, scroll: false });
listen(lv.button(first, { x: 8, y: 6, w: 90, h: 36, text: "Tap me" }), "button", ...TOUCH);
listen(lv.switch(first, { x: 110, y: 8, w: 60, h: 30 }), "switch", "change");
listen(lv.slider(first, { x: 20, y: 60, w: 150, h: 12, range: [0, 100], value: 10 }), "slider", "press", "release", "change");
listen(lv.dropdown(first, { x: 185, y: 6, w: 120, options: ["red", "green", "blue"] }), "dropdown", "ready", "change", "cancel");
listen(lv.checkbox(first, { x: 8, y: 95, text: "Check me" }), "checkbox", "change");
// Gone with the first touch, while LVGL is in the middle of it.
const gone = listen(lv.button(first, { x: 185, y: 60, w: 100, h: 34, text: "Delete me" }), "gone", "press");
gone.on("press", () => gone.delete());

const second = tabs.addTab("Scroll").set({ pad: 0, scroll: false });
const list = lv.list(second, { x: 0, y: 0, w: S.w - 60, h: "100%" });
for (let i = 1; i <= 20; i++) listen(list.add("Row " + i), "row" + i, "click", "release");

const third = tabs.addTab("Turn").set({ pad: 0, scroll: false });
listen(lv.roller(third, { x: 10, y: 4, w: 90, h: 100, options: ["one", "two", "three", "four", "five"] }), "roller", "change");
listen(lv.arc(third, { x: 130, y: 4, w: 110, h: 110, range: [0, 100], value: 0 }), "arc", "change");

// Where a finger goes past the end of something. The list of the first dropdown has room for
// both its rows, and the second has a row that is wider than the screen.
const fourth = tabs.addTab("Ends").set({ pad: 0, scroll: false });
const full = lv.arc(fourth, { x: 6, y: 16, w: 100, h: 100, angles: [0, 360], rotation: 270, range: [0, 100], value: 80 });
listen(full, "full", "change");
listen(lv.arc(fourth, { x: 114, y: 16, w: 100, h: 100, range: [0, 5], value: 0 }), "few", "change");
listen(lv.dropdown(fourth, { x: 224, y: 4, w: 90, options: ["on", "off"] }), "onoff", "ready", "change", "cancel");
listen(lv.dropdown(fourth, { x: 224, y: 50, w: 90, options: ["short", "long ".repeat(16)] }), "long", "ready", "change", "cancel");

// A list whose rows have columns, each a label of its own.
const fifth = tabs.addTab("Columns").set({ pad: 0, scroll: false });
const log = lv.list(fifth, { x: 0, y: 0, w: S.w - 60, h: "100%" });
for (let i = 1; i <= 12; i++) {
  const row = listen(log.add().set({ gap: 0 }), "log" + i, "press", "release", "click");
  lv.label(row, { w: "25%", fixedDigits: true, text: "#" + i });
  lv.label(row, { w: "45%", text: i % 2 ? "Focus" : "Long break" });
  lv.label(row, { w: "30%", textAlign: "right", fixedDigits: true, text: i % 2 ? "11:11" : "0:00" });
}

// Two pads side by side, one of which keeps every drag, and under them the same in a box that
// scrolls, where one keeps only what goes up and down.
const sixth = tabs.addTab("Drag").set({ pad: 0, scroll: false });
const pad = { h: 60, pad: 0, scroll: false };
listen(lv.obj(sixth, { ...pad, x: 4, y: 4, w: 150, keepDrag: "both" }), "kept", ...TOUCH);
listen(lv.obj(sixth, { ...pad, x: 160, y: 4, w: 150 }), "free", ...TOUCH);
const column = lv.box(sixth, { x: 4, y: 70, w: 250, h: 68, scroll: true, clickable: true });
listen(lv.obj(column, { ...pad, x: 0, w: 120, keepDrag: "vertical" }), "upright", ...TOUCH);
lv.obj(column, { ...pad, x: 124, w: 120 });
lv.label(column, { y: 260, text: "the end" });
