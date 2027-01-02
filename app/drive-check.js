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
const colors = listen(lv.dropdown(first, { x: 185, y: 6, w: 120, options: ["red", "green", "blue"] }), "dropdown", "ready", "change", "cancel");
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
listen(lv.arc(third, { x: 248, y: 4, w: 66, h: 66, range: [-32768, -32668], value: -32768 }), "low", "change");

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

// A text that does not fit, which stands at its end, where the cursor is.
const sixth = tabs.addTab("Field").set({ pad: 0, scroll: false });
const field = lv.textarea(sixth, { x: 8, y: 6, w: 200, h: 90, disabled: true, value: "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12" });
listen(field, "field", ...TOUCH, "change");
