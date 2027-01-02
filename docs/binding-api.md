# Binding API

The JavaScript surface exposed by the [`lvgl-js-bindings`](../firmware/lvgl-js-bindings/README.md) library. Deliberately curated, not exhaustive: 18 widget makers plus around 30 module functions and [a table of icons](#symbols), covering the 20% of LVGL that delivers 80% of a small-panel UI. Everything runs on one FreeRTOS task (the same one that runs `lv_timer_handler`), so there is no locking anywhere and callbacks never race the renderer.

This page is the whole API, and everything below is what the firmware provides. There is also an optional layer above it: [`ui-runtime.md`](ui-runtime.md) describes a JSX component model with hooks, written in JavaScript on top of these same calls and bundled into apps that ask for it. It changes how a layout is expressed, not what is available — every prop and every method here means the same thing under it.

## Globals

Six globals exist in every script: `lv`, `sys`, `fs`, `wifi`, `fetch`, and `console`. There is no module system and no `import`; one script file is the whole app, and `fs` is how it reaches storage.

The full modern language is available (closures, template literals, BigInt, JSON, `Promise`, `async`/`await` — the host pumps QuickJS's job queue every loop, so promise reactions actually run). There is no `setTimeout`; use [`lv.timer` with `{ once: true }`](#timers).

`Date` is there too, but **the board knows what time it is only once it has been on a network**: until then `new Date()` is some time in 1970, and `sys.time()` is `null`. [What time it is](#what-time-it-is) has the rules, and how to get local time.

## lv — widgets

| Call | Notes |
|---|---|
| `lv.screen()` | [the screen](#the-screen) as a widget handle, a [new one on every call](#ownership-and-gc-rules-why-scripts-cant-crash-the-firmware) |
| `lv.size()` | `{w, h}` of the display in pixels — read it once and compute from it, for the cases percentages cannot express |
| `lv.textWidth(text, props?)` | how many pixels wide [a text is](#how-wide-a-text-is) in the `font` and with the `fixedDigits` that `props` give |
| `lv.obj(parent, props?)` | a card: the theme's background, border, round corners and padding around whatever is in it |
| `lv.box(parent, props?)` | [a plain box](#a-box-and-a-card) to group widgets in, with nothing of its own to see or to touch, as large as what is in it |
| `lv.button(parent, props?)` | `text` prop creates/updates a centered child label |
| `lv.label(parent, props?)` | |
| `lv.slider(parent, props?)` | `range: [min, max]`, `value` |
| `lv.switch(parent, props?)` | boolean `value` |
| `lv.arc(parent, props?)` | `range`, `value`. [A dial](#an-arc-as-a-dial) that a finger turns, unless `knob: false` makes it [an indicator](#an-arcs-knob) |
| `lv.list(parent, props?)` | rows via `list.add(text)`, or `list.add()` for a row [with columns](#a-row-with-columns) |
| `lv.chart(parent, props?)` | single-series line chart in shift mode, point dots hidden; feed it with `.push(n)` |
| `lv.tabview(parent, props?)` | swipeable/tappable tabs; `bar` prop sets tab-bar height, `.addTab(name)` returns the tab's content container. `.value()` is the active tab's **index** |
| `lv.textarea(parent, props?)` | text field; `placeholder`, `password` (masks input), `oneLine`, `maxLength`. `.value()` reads and writes its text |
| `lv.keyboard(parent, props?)` | on-screen keyboard; [`.target(textarea)`](#widget-methods) routes typing into a field, and it [raises `ready` and `cancel`](#events) for its tick key and for the one that shows a keyboard or a cross |
| `lv.bar(parent, props?)` | progress bar: a slider with no knob, whose value no touch changes. `range`, `value` |
| `lv.checkbox(parent, props?)` | `text` is its label, `value` is the boolean |
| `lv.roller(parent, props?)` | scrolling picker; `options`, `visibleRows`, `infinite`. `.value()` is the selected **index** |
| `lv.dropdown(parent, props?)` | drop-down picker; `options`. `.value()` is the selected **index**. [Its list](#a-dropdowns-list) opens over the screen, and has a look of its own |
| `lv.spinner(parent, props?)` | indeterminate busy indicator; `duration` (ms per turn), `sweep` (arc degrees) |
| `lv.led(parent, props?)` | status lamp; `color` is the lamp colour, `value` is on/off, `brightness` is how bright it is [while it is on](#an-leds-value-and-brightness) |
| `lv.timer(ms, fn, options?)` | calls `fn` every `ms` milliseconds, or once with `{ once: true }`; returns a handle with `.stop()` and `.restart()`, see [timers](#timers) |

**What can be a parent.** Any widget but a roller, a tabview and a textarea, whose own children are the parts LVGL draws them from: a maker given one of those as its parent throws a `TypeError` that names it (`an lv.roller cannot have other widgets inside it`) and makes nothing. A tabview's content goes into the container `.addTab(name)` returns. Everything else takes widgets, the screen, list rows and tab pages included, so a badge on a button, a value in the middle of an arc and an icon in a list row all work. LVGL does not lay such a child out around what the parent draws, so place it with `align` (in a list row, which is a flex row, it follows the caption instead). [`tools/check-js-api.mjs`](../tools/check-js-api.mjs) reports a refused parent where it can see what the parent is, by the same rule as for [methods](#widget-methods), and with the same opt-out comment. Firmware older than this rule makes the widget, and there moving it to the front of a roller with `.index(0)` corrupts memory at the roller's next change of options.

### Props

Accepted at creation and via `.set(props)`. Unknown keys are ignored (scripts should degrade, not throw, on older firmware). On the PC they are an error: [`tools/check-js-api.mjs`](../tools/check-js-api.mjs) fails on a key no widget reads (`flexAling`) and on one the widget it is given to never uses (`points` on a label), wherever it can see both the key and the kind of widget: JSX attributes, and object literals passed to a maker or to `.set()` on a widget it can follow (the same rule as for [methods](#widget-methods)). A line that means it opts out with a `// check-js-api: ignored prop on purpose` comment.

| Key | Value |
|---|---|
| `w`, `h` | pixels (`120`), a percentage of the parent's content area (`"50%"`), or `"content"` to shrink-wrap children. A percentage in a parent that is itself as large as its content [adds nothing to it](#a-percentage-of-a-box-that-fits-its-content). What each kind is without them is [in this table](#default-sizes) |
| `flex` | `"row"`, `"column"`, `"row-wrap"`, `"column-wrap"` — children position themselves instead of being placed by hand. `"none"` turns that off again, and they go back to their own `x`, `y` and `align`. What each kind is made with is [in this table](#touch-and-scrolling) |
| `flexAlign` | `"center"`, or `["main", "cross"]`; each of `start`, `end`, `center`, `between`, `around`, `evenly`. On a widget with no `flex` it turns that on, as `"row"`, unless the widget was told `"none"` |
| `align` | `center`, `top-left`, `top-mid`, `top-right`, `left-mid`, `right-mid`, `bottom-left`, `bottom-mid`, `bottom-right`; `x`/`y` are offsets from it. A name that is none of these is ignored |
| `x`, `y` | pixels from where `align` puts the widget, which until it is given one is the top left of the parent's content area, or `bottom-mid` for a keyboard. Each starts at 0. `x`, `y` and `align` are separate: `.set({ x: 9 })` moves the widget sideways and keeps its `y`, and a new `align` keeps both offsets, so give it with `x: 0, y: 0` to drop them |
| `gap` | pixels between the children of a widget with `flex`, and between its lines if they wrap, from 0 to 1000 (one outside that is the nearest), or `"theme"` for what the kind starts with: 0 for a box and a list, 8 for an obj, 4 for a button. Children that are placed by hand have none |
| `text` | labels, buttons, list rows and checkboxes |
| `textAlign` | `"left"`, `"center"` or `"right"`: where the lines of a text are in [the width it has](#text-in-its-label), or `"theme"`. What is inside a widget takes it on, as it does `color` and `font`. A name that is none of these is ignored |
| `longMode` | label only: what is done with [text wider than its `w`](#text-in-its-label). `"wrap"` until set, `"dots"`, `"clip"`, `"scroll"` or `"circular"` |
| `bg`, `color` | background / text color: `"#RRGGBB"` string or `0xRRGGBB` number. `bg` can also be `"none"`, which shows what is behind, or `"theme"` for [what the widget starts with](#a-box-and-a-card). An LED's `color` is the lamp's. On a slider, a bar and a switch `bg` is the track behind the filled part, and on an arc the square box |
| `opacity` | from 0, which cannot be seen, to 1, or `"theme"`: how much the widget covers what is behind it, [with everything in it](#opacity). A number outside that is the nearest, and what is no number is ignored |
| `indicatorColor` | slider, bar, arc, spinner and switch: the color of [the filled part](#the-filled-part-and-the-knob), which on a switch shows while it is on. A color, or `"theme"` for the one it starts with |
| `knobColor` | slider, arc and switch: the color of [the knob](#the-filled-part-and-the-knob), or `"theme"` |
| `trackColor` | arc and spinner: the color of [the ring behind the filled part](#the-filled-part-and-the-knob), or `"theme"` |
| `font` | `14`, `16`, `20`, `28`, or `40` (the compiled-in montserrat sizes). All five draw the same characters: printable ASCII, `°`, `•` and [the icons in `lv.symbol`](#symbols), and nothing else |
| `fixedDigits` | `true` makes every digit as wide as any other, so [a number that changes](#a-number-that-changes) stands still. `false` until set. What is inside a widget takes it on along with its font |
| `range` | `[min, max]` for slider/bar/arc, Y axis for chart. Both ends may be the same number, or the larger one may come first, which turns the widget round: a slider, a bar and an arc then start at the larger one and are filled from the smaller. For a slider, a bar and an arc [how wide it can be](#how-wide-a-range-can-be) is limited |
| `value` | number for slider/bar/arc, boolean for switch/checkbox/led, selected index for roller/dropdown, [active tab's index](#which-tab-is-shown) for tabview, text for textarea |
| `options` | roller and dropdown: an array of strings (or one `"\n"`-separated string). New ones [keep the option that is selected](#what-a-picker-has-selected) |
| `visibleRows`, `infinite` | roller only: how many rows show, from 1 to 1000 (one outside that is the nearest), and whether it wraps around. Each can be set alone, and new `options` leave both [as they are](#what-a-picker-has-selected) |
| `brightness` | led only: how bright it is while it is on, 0–255, and a number outside that is held to it. 255 until set |
| `duration`, `sweep` | spinner only: milliseconds per turn, and the arc's length in degrees |
| `pad` | pixels between the edge of a widget, its border included, and what is in it, on all four sides, from -1000 to 1000 (one outside that is the nearest). Less than 0 gives the content more room than the widget has |
| `radius` | how round the corners are, in pixels: 0 or less is square, and half of the shorter side is as round as it gets. A corner is never rounder than [a radius of 921](#round-parts-of-something-huge) |
| `border`, `borderColor` | border width in pixels, from 0 to 1000 (one outside that is the nearest), and color |
| `scroll` | boolean: whether a drag scrolls what does not fit, which it never does while the widget is [disabled](#disabled). [What it starts as](#touch-and-scrolling) depends on the widget |
| `clickable` | boolean: whether the widget takes touches. Most do [until told otherwise](#touch-and-scrolling), a plain `lv.obj` included. An arc also needs [its knob](#an-arcs-knob) |
| `disabled` | boolean, `false` until set: grays out a button, list row, slider, switch, arc, checkbox, roller, dropdown or textarea and [lets nobody use it](#disabled). Does nothing on the other kinds |
| `hidden` | boolean, `false` until set. What is hidden is not drawn, nor is anything in it, and takes [no touches](#touch-and-scrolling). Ignored on [the screen](#the-screen) |
| `placeholder`, `maxLength` | textarea only: what an empty field shows, and how many characters it holds, `0` for any number. Text from a script is cut to it, a password as well, and so is what the field holds when the limit is lowered |
| `password`, `oneLine` | textarea only: booleans, `false` until set. A field with `oneLine` is as tall as its line whatever its `h`, which it has again when that is turned off |
| `rotation`, `angles` | arc only: where the ring starts and ends, as `[start, end]` in degrees clockwise from the right, `[135, 45]` until set, and a number of degrees to turn both by. [How they combine](#angles-and-values) |
| `knob` | arc only: boolean, `true` until set. `false` makes the arc [a pure indicator](#an-arcs-knob), with no knob and not touchable, and `true` makes it a dial again |
| `arcWidth` | arc and spinner: how wide its line is in pixels, the ring and the filled part alike, from 0 to 100 (one outside that is the nearest), or `"theme"` for the 12 it starts with. [What is left in the middle](#the-size-of-the-ring-and-the-knob), and how large the knob is, follow from it |
| `points`, `divs` | chart only: point count, from 1 to 1024 (one outside that is the nearest), `[hDiv, vDiv]` grid lines. A point takes 4 bytes of [the memory that all widgets share](#how-many-widgets-fit). More `points` than before leave the values where they are, at the right end, with room to the left of them, and fewer keep the newest |
| `seriesColor` | chart only, **at creation only**: the line color. Ignored by `.set()`, since the series is created with the widget. |
| `bar` | tabview only: tab-bar height in pixels |

### A box and a card

`lv.obj` is a card: 130 x 130 with a background, a border of 2 pixels, round corners and 13 pixels of padding, and it scrolls and takes touches. `lv.box` is for grouping. It has none of that, is as large as what is in it until it is given a `w` or an `h`, and a finger goes through it to whatever is behind:

```js
const row = lv.box(lv.screen(), { w: "100%", flex: "row", flexAlign: ["between", "center"], gap: 8 });
lv.label(row, { text: "Volume" });
lv.slider(row, { w: 150, value: 40 });
```

Every prop works on a box as it does on an obj, so `bg`, `radius` or `border` give it that one part of a card, and `clickable: true` makes it one thing to tap. A percentage inside a box is a part of the box, so give the box a `w` for children that are to share it.

#### A percentage of a box that fits its content

A box without a `w` is as wide as what is in it, and a child with `w: "50%"` is half as wide as the box, so each would wait for the other. The child is the one that waits: a size in percent adds nothing to a parent as large as its content, and is then worked out from what the others came to. That holds for `w` and `h` alike, for every widget that can be a parent, with `flex` or without, whichever of the two sizes is given first or changed later:

```js
const card = lv.box(lv.screen(), { flex: "column", gap: 4 });
lv.label(card, { text: "Volume" });
lv.box(card, { w: "100%", h: 1, bg: "#808080" });   // a line as wide as the text
```

- **With `flex`, a `gap` still counts for such a child**, and so does what it needs in the other direction. In a row that wraps, how many lines the parent makes room for is worked out without it.
- **It can stick out.** In a row of a 40 pixel box and one with `w: "50%"`, the row is 40 wide and the second one 20, which starts where the row ends. Give the row a `w` if both are to be in it.
- **If all children are in percent there is nothing to be a part of**, and they are 0 wide, or a part of the gaps between them. That is a box that shows nothing: `lv.box(scr, { flex: "row" })` with two labels of `w: "50%"` needs a `w` of its own. [`tools/check-js-api.mjs`](../tools/check-js-api.mjs) warns about one, an `lv.box` or an `lv.obj` with `"content"`, where the file shows the box, all that is in it, and nothing that could give either another size: no spread, no size in a variable, no `{…}` child, component, `ref` or event handler, and no widget that is handed to another function. A line that means it opts out with a `// check-js-api: percentage of nothing on purpose` comment.

Firmware older than this rule hangs on many of these, for good and with the screen as it was, until the board is reset.

**`bg` takes two words beside a color.** `"none"` is no background, on any widget: what is behind shows through, while the border, the text and the children stay. `"theme"` takes back both a color and a `"none"`, which on a box is none and on an obj the card's. A screen with `bg: "none"` is white, since there is nothing behind it.

**A box that a drag scrolls needs `scroll: true` and `clickable: true`**, and a size that is too small for what is in it. With `scroll: true` alone it scrolls only for a drag that starts on something in it that can be touched, such as a button, while one that starts on a label or on the box itself goes to what is behind the box:

```js
const lines = lv.box(lv.screen(), { w: "100%", h: 100, flex: "column", gap: 4, scroll: true, clickable: true });
for (let i = 1; i <= 20; i++) lv.label(lines, { text: "Line " + i });
```

[`tools/check-js-api.mjs`](../tools/check-js-api.mjs) warns about a `<box>` and an `lv.box()` that are made with `scroll: true` and without `clickable: true`. It is a warning and no error, because a box of buttons may do without, and because a script can make the box clickable later: the check sees that in a chain and in a `.set()` on [a widget it can follow](#widget-methods), and says nothing if there is a spread or a `clickable` that it cannot work out. A line that means it opts out with a `// check-js-api: scroll without clickable on purpose` comment.

On firmware older than these, `lv.box` is not there, so calling it throws a `TypeError`, and `bg: "none"` and `bg: "theme"` are black.

### The screen

`lv.screen()` is a widget like an obj, without a border, round corners or padding, and takes the same props and methods. But it is in nothing, and it is always there:

- **It cannot be hidden.** `hidden` is ignored on it, `true` and `false` alike, and what else is in the same call is set. To show and hide all of an app at once, put it into one box, `lv.box(lv.screen(), { w: "100%", h: "100%" })`, and hide that.
- **It cannot be deleted.** `.delete()` throws a `TypeError`, and `.clean()` is what empties it. Its `.index()` is -1, and `.index(n)` does nothing.
- **It is as large as the panel.** `w`, `h` and `align` do nothing. `x` and `y` move it, with everything on it, and the part of the panel that it leaves is white.
- **Every script starts with it as new.** What the last one set on it, its handlers, how far it was scrolled and what a finger was doing to it are all gone.

Firmware older than this rule hides the screen, and restarts the board when it is shown again or when the app is left.

### Text in its label

A label with no `w` is as wide as its text, on one line, so there is nothing to align and nothing too wide. With a `w`, `textAlign` says where each line is in it, and `longMode` what happens to a text that is wider:

| `longMode` | A text that is too wide |
|---|---|
| `"wrap"` | goes on in the next line, and the label gets taller unless it has an `h`. What a label starts as |
| `"dots"` | is cut to the `h` and ends in `...`. That needs an `h` of less than two lines for a single one, 16 in the default font: without an `h` it wraps |
| `"clip"` | is one line, cut off at the edge |
| `"scroll"` | is one line that moves to its end and back, over and over |
| `"circular"` | is one line that runs round, over and over |

```js
const title = lv.label(lv.screen(), { w: 120, h: 16, longMode: "dots", text: "A long name for a song" });
const total = lv.label(lv.screen(), { y: 30, w: 120, textAlign: "right", text: "12.50" });
```

The two that move are drawn again all the time, as long as the text does not fit. A button's `text` is in a label that LVGL makes for it, as wide as the text. For any of this put an `lv.label` of your own in the button. In a textarea `textAlign` aligns what is typed.

### A number that changes

In these fonts a `1` is narrower than a `0`, so a time that ticks changes its width every second, and centred or right-aligned it moves from side to side. `fixedDigits: true` gives each digit the width of the widest one of its font, and puts it in the middle of that:

```js
const two = n => String(n).padStart(2, "0");
const show = s => two(Math.floor(s / 60)) + ":" + two(s % 60);

let left = 25 * 60;
const clock = lv.label(lv.screen(), { align: "center", font: 40, fixedDigits: true, text: show(left) });
const tick = lv.timer(1000, () => {
  clock.set({ text: show(--left) });
  if (left === 0) tick.stop();
});
```

- **Only digits change.** `:`, `.`, `,`, `-`, `%`, a space and letters are as wide as without it. So two texts are equally wide when they differ only in which digits they have. From `9:59` to `10:00` there is one more, and the text gets wider.
- **A space is narrower than a digit**, so it does not hold the place of one. Write `09`, or give the label a `w` and `textAlign: "right"`, which keeps the last digit where it is. The same goes for a minus that comes and goes.
- **A digit is not moved closer to what is next to it**, as LVGL does with some pairs of characters. So a text with one digit in it can also be a few pixels wider.
- **It works in every size of `font`**, on every kind of widget that shows text, and for what is inside one: a button's caption, a list row's, the labels in a box. A widget inside that has a `font` of its own does not take it on and needs its own `fixedDigits`. A dropdown's open list [takes its font from the screen](#what-it-looks-like), and this with it.
- **`false` takes back only the widget's own.** In a box that has `fixedDigits`, a label with `false` still takes it on.

Firmware older than this ignores the prop, and the text jitters there.

#### How wide a text is

`lv.textWidth(text, { font, fixedDigits })` is the width in pixels of a label that has this text and these props, and no `w`. With several lines it is that of the widest. Both props can be left out, and so can the object; the font is then the screen's. It makes no widget, so it is cheap enough to choose a font by, or the `w` of a column:

```js
const numbers = lv.textWidth("00:00", { font: 20, fixedDigits: true });
```

Other props are ignored, and so is a `font` that is not one of the five sizes. A missing text throws a `TypeError`, and so does a second argument that is no object. 1,000 characters take about 2 ms on this board, and more take longer in proportion. Firmware older than this has no `lv.textWidth`, so calling it throws a `TypeError` there.

### A row with columns

`list.add(text)` makes a row with one text. Called without one, `list.add()` makes an empty row, which lays out what a script puts in it from left to right. Labels with a `w` in percent are columns, and since every row has the same width, those of one row are in line with those of the next:

```js
const list = lv.list(lv.screen(), { w: "100%", h: "100%" });
const COLUMNS = [
  { w: "25%", fixedDigits: true },
  { w: "45%" },
  { w: "30%", textAlign: "right", fixedDigits: true },
];
const addRow = (...texts) => {
  const row = list.add().set({ gap: 0 });
  texts.forEach((text, i) => lv.label(row, { h: 16, longMode: "dots", ...COLUMNS[i], text }));
  return row;
};

addRow("09:05", "Focus", "25:00");
addRow("09:30", "Break", "5:00");
addRow("11:11", "A long name for some work", "1:15");
```

- **`gap: 0` goes with percentages that add up to 100%.** A row starts with a `gap` between its children, which comes on top of their widths and pushes the last one off the edge. To keep a gap, let the widths add up to less.
- **The last column is right-aligned** by `textAlign: "right"` in a label with a `w`. The labels' `fixedDigits` puts the digits of one row under those of another.
- **A text too wide for its column wraps** and makes its row higher, unless it has a [`longMode`](#text-in-its-label) that says otherwise.
- **A tap on a label or a box in the row is one on the row**, and so is a drag that scrolls the list. What takes touches itself, a button or a plain `lv.obj`, keeps them. `clickable: false` lets them through.
- **A row with nothing in it is as high as its padding.** `list.add("")` is another thing: it has a caption, which is empty and takes all the room that the columns leave.
- **To change a column, keep its label** and `.set()` that. The row's own `text` goes to the first label inside it, whoever made that, so with columns it changes the first one.
- **An icon in front of a text** needs no columns: `list.add(lv.symbol.wifi + "  Network")`.

To turn a row with a caption into one with columns, `.clean()` it first. A `text` that is set on a row without a label makes a caption, like the one `add(text)` makes. `.clean()`, `.delete()` and `.index()` work on the columns of a row as on the children of any widget. Each label takes [memory for widgets](#how-many-widgets-fit), so there is room for fewer rows: one like those above takes about 1,000 bytes of it on this board, and one with a caption 450. On firmware older than this, `list.add()` makes an empty caption, which leaves the columns too little room; `list.add("").clean()` is a row without one on any firmware.

### Opacity

`opacity: 0.5` mixes the widget half and half with what is behind it, and with it everything inside: a child with 0.5 in a parent with 0.5 is seen at a quarter. Each thing is mixed by itself, so where two overlap, a child and its parent's background say, the lower one shows through the upper. It takes no more [memory for widgets](#how-many-widgets-fit) than any other prop. A widget with `opacity: 0` cannot be seen and still takes touches and its place in a `flex`, unlike one that is `hidden`. A screen with less than 1 shows white behind it.

### Disabled

A widget with `disabled: true` is drawn grayer, with everything in it, and no finger does anything to it. It raises none of [the events](#events), and its value stays what it is, while a script goes on setting that and every prop as before. `disabled: false` brings back both the look and the touches, and a `clickable: false` that was there still holds.

```js
const send = lv.button(lv.screen(), { align: "center", text: "Send", disabled: true });
```

It is for what a person operates: a button, a row of a list, a slider, a switch, an arc, a checkbox, a roller, a dropdown and a textarea. On any other kind it does nothing, and it does not go on to what is inside one: a slider in a disabled button can still be dragged. To turn off a whole form, disable each of its inputs.

- **A touch stops there.** What is behind a disabled widget does not get it, unlike one with `clickable: false`.
- **A finger that is on it when it is disabled** [is let go of](#touch-and-scrolling).
- **An open dropdown closes**, without a `"cancel"`, since a script did it.
- **A disabled textarea takes nothing from a keyboard** that has it as its [target](#widget-methods). The keyboard still raises its own events, and its tick key and the one to leave still raise `"ready"` and `"cancel"` on the field too. A tap on the field may still show its cursor.
- **A drag does not scroll it**: not the text of a textarea that does not fit, and not what is in a button that was given `scroll: true`. It scrolls what the widget is in, if that can be scrolled. A `scroll` that was there, or is set in the meantime, counts again with `disabled: false`. It shows no scrollbar either, so a disabled field with more text than fits gives no sign of the rest. On firmware older than this rule a drag scrolls a disabled widget, without an event.

### How wide a range can be

LVGL works out where a slider, a bar and an arc stand in 32-bit numbers, by multiplying the range by a length in pixels or by an angle. A `range` too wide for that would draw them in the wrong place and make the value jump under a finger, so the layer holds the second end to no more than 4000000 from the first. The first end is the one that stays, so `[0, 16777215]` becomes `[0, 4000000]` and `[10000000, 0]` becomes `[10000000, 6000000]`, and a `value` outside that is the nearest end, as it is for any range. An end that does not fit in 32 bits is first taken for the nearest number that does, from -2147483648 to 2147483647, so `[0, 3e9]` is `[0, 4000000]` too. A `value` that does not fit is taken for the nearest that does as well, on every kind that has a number for one, so `3e9` and `Infinity` are the top of a slider and the last option of a roller. So are a `.push()`, an LED's `brightness`, a chart's `points`, a roller's `visibleRows`, an arc's `arcWidth`, and what is in `angles` and `divs`. Any other number, such as `w` or `x`, keeps its low 32 bits and comes out as some other number. For numbers wider apart than that, such as a count of bytes, divide them and the value by the same number first.

That leaves room for a slider or a bar up to 536 pixels long. A longer one, or one a finger is more than 536 pixels from the start of, can still go wrong with a range near the limit. A chart's `range` can be as wide as 32 bits hold, at any height.

### Symbols

The compiled fonts cover much less than Unicode. Text can show printable ASCII (U+0020 to U+007E), `°` (U+00B0), `•` (U+2022) and the 60 FontAwesome icons LVGL ships, at every size. There are no accented letters, no `·`, `×`, `…` or `—`, no curly quotes, no no-break space and no emoji. A character the font lacks is drawn as an empty box, and nothing reports it on the board. Text that arrives at run time (a network name, a `fetch()` body) can bring one in, so replace what you cannot draw before showing it.

`lv.symbol` holds the icons, plus the bullet, as one-character strings that go anywhere text does and take the label's `font` and `color`:

```js
lv.button(lv.screen(), { text: lv.symbol.play + "  Start", align: "center" });
```

Each name is LVGL's own `LV_SYMBOL_*` name in lower case with its underscores kept, so `LV_SYMBOL_SD_CARD` is `lv.symbol.sd_card`. `LV_SYMBOL_DUMMY` is left out, because no font draws it.

| Name | Character |
|---|---|
| `bullet` | `U+2022` |
| `audio` | `U+F001` |
| `video` | `U+F008` |
| `list` | `U+F00B` |
| `ok` | `U+F00C` |
| `close` | `U+F00D` |
| `power` | `U+F011` |
| `settings` | `U+F013` |
| `home` | `U+F015` |
| `download` | `U+F019` |
| `drive` | `U+F01C` |
| `refresh` | `U+F021` |
| `mute` | `U+F026` |
| `volume_mid` | `U+F027` |
| `volume_max` | `U+F028` |
| `image` | `U+F03E` |
| `tint` | `U+F043` |
| `prev` | `U+F048` |
| `play` | `U+F04B` |
| `pause` | `U+F04C` |
| `stop` | `U+F04D` |
| `next` | `U+F051` |
| `eject` | `U+F052` |
| `left` | `U+F053` |
| `right` | `U+F054` |
| `plus` | `U+F067` |
| `minus` | `U+F068` |
| `eye_open` | `U+F06E` |
| `eye_close` | `U+F070` |
| `warning` | `U+F071` |
| `shuffle` | `U+F074` |
| `up` | `U+F077` |
| `down` | `U+F078` |
| `loop` | `U+F079` |
| `directory` | `U+F07B` |
| `upload` | `U+F093` |
| `call` | `U+F095` |
| `cut` | `U+F0C4` |
| `copy` | `U+F0C5` |
| `save` | `U+F0C7` |
| `bars` | `U+F0C9` |
| `envelope` | `U+F0E0` |
| `charge` | `U+F0E7` |
| `paste` | `U+F0EA` |
| `bell` | `U+F0F3` |
| `keyboard` | `U+F11C` |
| `gps` | `U+F124` |
| `file` | `U+F15B` |
| `wifi` | `U+F1EB` |
| `battery_full` | `U+F240` |
| `battery_3` | `U+F241` |
| `battery_2` | `U+F242` |
| `battery_1` | `U+F243` |
| `battery_empty` | `U+F244` |
| `usb` | `U+F287` |
| `bluetooth` | `U+F293` |
| `trash` | `U+F2ED` |
| `edit` | `U+F304` |
| `backspace` | `U+F55A` |
| `sd_card` | `U+F7C2` |
| `new_line` | `U+F8A2` |

Firmware built before `lv.symbol` existed has the same icons in its fonts but not the table, and `lv.symbol.ok` throws a `TypeError` there. A script that has to run on it can write the character itself: `const OK = lv.symbol?.ok ?? "\uF00C"`.

[`tools/check-js-api.mjs`](../tools/check-js-api.mjs) fails on a name that is not in the table. It also looks for characters the fonts lack in string literals, escapes included. One that is certainly a widget's text is an error: a `text`, `placeholder` or `options` value given to a maker, to a JSX element or to `.set()` on a widget it can follow, a `<tab>`'s `name`, an element's text children, and the argument of `.add()` and `.addTab()`. Anywhere else it is a warning, because a constant may end up in a label or may never leave the script. What `console.log()` and `console.error()` are given is not checked, and text that arrives at run time cannot be. A line that means it opts out with a `// check-js-api: undrawable character on purpose` comment.

### Default sizes

How large each widget is, in pixels and with its padding and border, until a `w` or an `h` overrides it, as measured in [the host build](host-test.md), which runs the board's LVGL version, `lv_conf.h`, theme and default font on a 320x172 display:

| Widget | Width | Height | What it follows |
|---|---|---|---|
| obj | 130 | 130 | nothing, whatever is in it. `"content"` makes it follow its children |
| button | 26 | 16 | its `text`, or the widgets in it. With neither it is only its padding. `text: "OK"` is 48 x 32, `text: "Start"` is 61 x 32 |
| label | 29 | 16 | its `text`, which is the word `Text` until it is given one. It stays on one line, past the edge of the screen too, unless it has a `w` to wrap at. `text: "Hello"` is 37 x 16, `text: "a\nb"` is 10 x 32, `text: "Hello", font: 28` is 74 x 30 |
| slider | 260 | 13 | nothing |
| switch | 52 | 30 | nothing |
| arc | 130 | 130 | nothing |
| list | 195 | 260 | nothing, however many rows it has |
| chart | 320 (`"100%"`) | 260 | its parent's width |
| tabview | 320 (`"100%"`) | 172 (`"100%"`) | its parent |
| textarea | 260 | 130 | nothing, whatever is typed. With `oneLine`, its height is that of a line in its font. `oneLine: true` is 260 x 36, `oneLine: true, font: 28` is 260 x 50 |
| keyboard | 320 (`"100%"`) | 86 (`"50%"`) | its parent |
| bar | 260 | 13 | nothing |
| checkbox | 105 | 20 | its `text`, which is `Check box` until it is given one. `text: "Wi-Fi"` is 66 x 20, `text: "Sound"` is 76 x 20 |
| roller | 94 | 130 | its longest option for the width, the first of its own being `Option 1`. The height follows `visibleRows` once that is given, and never the number of options. `options: ["Monday", "Tuesday"]` is 90 x 130, `options: ["Monday", "Tuesday"], visibleRows: 3` is 90 x 100 |
| dropdown | 130 | 36 | its font for the height. The width is the same for any options. `options: ["a long option that goes on and on"]` is 130 x 36, `font: 28` is 130 x 50 |
| spinner | 130 | 130 | nothing |
| led | 26 | 26 | nothing |
| box | 0 | 0 | what is in it, with its padding. `pad: 8` is 16 x 16 |
| the row `.add()` returns | 165 (`"100%"`) | 33 | the width inside its list, and the lines of its caption. `text: "a\nb"` is 165 x 49 |
| the page `.addTab()` returns | 320 (`"100%"`) | 107 (the rest) | its tabview, less the 65 of the tab bar, which `bar` sets |

So a list, a chart and a label with much to say are larger than this screen until they are given a size, and a slider, a bar and a textarea leave 60 pixels of its width. A percentage is one of the parent's content area: a chart in a plain `lv.obj`, which has 100 pixels inside its padding and border, is 100 wide. `.bounds()` returns that inner area of a widget, so for a kind with padding or a border it is smaller than the size here.

Another board can have other numbers. All but the label's and the percentages come at least in part from `LV_DPI_DEF` in its `lv_conf.h`, 130 here, and not from its resolution: with 260 there, a switch is 104 x 61. The padding that is part of the size of a button, a checkbox, a roller, a dropdown, a list row and a textarea with `oneLine` comes from LVGL's theme, which has more of it for a larger display: on one of 480x320, a button with nothing in it is 32 x 20.

### How many widgets fit

All widgets, their styles and texts and the timers share one memory of about 300 KB, apart from the JavaScript heap. A script can fill half of it with new things. The rest is for changing what is there and for drawing. Past the half, whatever would make something new throws a `RangeError` that a script can catch: `out of memory for widgets: 142320 of LVGL's 309072 bytes are left, which it needs to draw`. That goes for every maker, `.add()`, `.addTab()` and `lv.timer()`.

These are what one takes, and how many there were when the error came, each measured on the board with nothing else on the screen:

| Widget | Bytes for one | How many fit |
|---|---|---|
| obj | 80 | 1,934 |
| box | 100 | 1,666 |
| label, with a text like `Row 12` | 190 | 762 |
| the row `.add()` returns | 450 | 349 |
| button, with a text | 440 | 352 |
| slider | 390 | 407 |
| roller, with four options | 490 | 319 |
| tabview, without tabs | 620 | 270 |
| a tab, with its page | 620 | not measured |
| chart, with 60 points | 630 | 248 |
| textarea | 620 | 262 |
| dropdown, with four options | 700 | 231 |
| keyboard | 1,200 | 127 |

The other kinds take from 130 bytes (led, list, a button without a text) to 470 (spinner). A widget's first `w`, `color`, `font` and the like add to that, 67 bytes for a label with five of them (a size in percent counts for two), and so do its first handler and each character of its text. A chart takes 4 bytes for each of its `points`.

**An app gets slow long before it is full.** Each new widget takes longer than the last, and so does laying them out. A list took 0.1 s to make 50 rows, 0.4 s for 150 and 0.9 s for 300, and the frame after its 349th row came 2.6 s later. Nothing runs in the meantime, touch included. With many of the cheapest kind it is worse: 1,934 plain containers in a flex column took 22 s to come up. This screen shows five or six rows at a time, so show a page of a long list and fill it again (`.clean()`, then `.add()`) as a person goes on. An app that only ever adds, a log for instance, has to delete its oldest: `rows.push(list.add(line)); if (rows.length > 50) rows.shift().delete();`.

**What still works when it is full.** `.set()`, `.on()`, `.value(text)` on a textarea, `.open()` on a dropdown and `.restart()` of a timer that is not running go on until three quarters are taken, so an app that caught the error can say so in a label it already has. Then they throw the same error. `.delete()`, `.clean()`, a dropdown's `.close()` and the methods that read never throw it, and what is deleted makes room at once. A timer is a new thing as well, so make the one that is to clean up before it is needed.

**A refused call changes nothing.** That goes for all of these calls (a maker, `.add()`, `.addTab()`, `lv.timer()`, `.set()`, `.on()`, `.value(text)`, `.open()` and `.restart()`), whether it is the memory that is short or the nesting that is too deep. No widget, row, tab, timer or handler is made, a widget keeps every prop and the text it had, and none of the memory is taken, so a script can try the same call again as often as it likes.

**A long text is held to the same limits**, by itself: one that would leave less than that is refused. A `password` counts 8 times, and the `options` of an `infinite` roller 32 times, since LVGL makes that many copies of them.

`sys.info().lvglFree` reads what is left. An exception that nobody catches [ends what threw it](#ownership-and-gc-rules-why-scripts-cant-crash-the-firmware) and not the app, but at the top level of a script it does end the app, as any other does.

**How deep widgets can go inside one another** has a limit too, because LVGL needs stack for each level. A widget at the 50th throws `RangeError: too many widgets inside one another: 49 is the most`, where the screen is the first and a page of a tabview is two below it.

**What there is no memory to draw is left out**, and the app goes on. That happens to lists that fill one another, without a border or padding, since each takes memory for its round corners while the ones inside it are drawn: 31 of them are drawn whole with nothing else there, and 16 with half of the memory taken. Of any more, what is at their very top and bottom is missing, and `radius: 0` avoids it. Serial has `[js] LVGL cannot draw a layer of 320 x 7 pixels, so it is left out`, once for each script. A text, a shadow and a round shape are left out in the same way. Firmware older than this rule restarts the board instead, and does so for a bar or a slider far larger than the screen as well, one of 600 x 600 at 20 of 100 for instance.

#### Round parts of something huge

LVGL can cut a round corner with a radius of up to 921 pixels, and draws a shadow in memory that grows with the square of its size. So on a widget several times as large as the screen:

- **A corner is drawn with a radius of at most 921**, whatever `radius` or the size of the widget asks for. That goes for the round parts of a slider, a switch, a knob and an LED as well.
- **An arc or a spinner whose ring is over 1,843 pixels across is not drawn**, since a ring cannot be drawn smaller. Its knob is, and it works as before.
- **The shadow is left out** where it and the radius of the corner come to more than 128 pixels. That is the glow around an LED from somewhere over 200 pixels on, and the thin shadow under a button that is rounded to a circle of that size.

Serial says so once for each script when an arc or a shadow is left out.

Firmware older than this rule can write past its memory for a radius from 922 on, which hangs or restarts the board.

### Writing for more than one screen

Three tools, in the order you should reach for them.

**Percentages and `flex`, for anything whose parent is already sized.** This is most of a layout, and it needs no arithmetic:

```js
const bar = lv.box(lv.screen(), { w: "100%", h: "20%", flex: "row", flexAlign: ["evenly", "center"] });
lv.label(bar, { text: "left" });
lv.label(bar, { text: "right" });
```

**Alignment, for anything that should hang off an edge or the middle.** An element aligned `bottom-mid` stays at the bottom of any panel with no size involved, so the extra space on a larger display goes into the margin instead of into a gap. The weather app is laid out entirely this way and reads no dimensions at all ([`app/src/weather.jsx`](../app/src/weather.jsx), or [its pre-port original](../tools/fixtures/weather-imperative.js) for the same layout in plain `lv` calls).

**`lv.size()`, for the decisions a percentage cannot express.** It returns `{w, h}` of the display. Read it once at startup, since a panel does not resize:

```js
const S = lv.size();
// A header is one line of a fixed-size font, so its height is a constant and the
// list takes whatever is left — not "74%", which is only right on one panel.
const list = lv.list(scr, { w: "94%", h: S.h - 44, align: "bottom-mid" });
// How much history to show, rather than the same history stretched wider.
const chart = lv.chart(box, { w: "100%", h: "70%", points: Math.max(20, (S.w / 8) | 0) });
```

The pattern worth copying from [`app/src/app.jsx`](../app/src/app.jsx) and [`app/src/vitals.jsx`](../app/src/vitals.jsx): mixing units on purpose. Percentages for what scales, pixel constants for what holds text, and a computed remainder for whatever fills the rest. A layout expressed purely in percentages looks resolution-independent and is not, because the text inside it does not scale with the boxes.

`lv.size()` reports the *display*, not whatever you are putting children into. The two are the same for a screen with no padding, which is why subtracting from `S.h` works above, but for a padded or nested parent use `parent.bounds()` instead — it returns that parent's actual content area, after padding and borders, and it is the honest number when the container's own size came from a percentage. `vitals.jsx` sizes its arc that way, because "40% of the tab" and "what fits inside the 40% column" differ by the padding and border between them.

Two things that stay in pixels no matter what:

- **Fonts do not scale.** The sizes are fixed bitmaps compiled into the firmware, so text is the same height on a 172px panel and a 320px one. Anything sized to fit text is therefore a pixel constant, and a percentage there will clip on a small panel or float in space on a large one.
- **The firmware's corner button is 34px in the bottom-right** of every screen (see [Apps and getting back](#apps-and-getting-back)). A control placed under it is unreachable, so leave ~40px clear there — the wifi app sizes its keyboard `S.w - CORNER` for exactly this reason.

`selftest.js` deliberately keeps fixed sizes throughout: its geometry is test fixtures with expected values, not a layout.

### What a picker has selected

`lv.roller` and `lv.dropdown` share these rules. Once a picker is at rest, `.value()` is the row it shows. Nothing here [raises a `"change"`](#who-raises-change).

**With a `value`, the value decides.** `options` and `value` in the same call work as you would expect: `lv.roller(p, { options: ["a", "b", "c"], value: 2 })` selects `"c"`, whatever order they are written in, and so does a `.set()` with both. A value past the end selects the last option and a negative one the first, in every mode and through `.value(n)` too.

**With new `options` alone, the option that was selected stays selected.** It is found by its text, so a list of networks or files can be refreshed without losing the user's place in it:

| The option that was selected is | Selected afterwards |
|---|---|
| on the same row of the new list | that row, even if the same text is on others too |
| on another row | that row, or the first of them if there are several |
| not in the new list | the row number that was selected, or the last row if the list is now shorter |

An empty list is the exception. It has one row, with nothing in it, and `.value()` is `0`. The next options start at the first one, so an app that empties a list while it loads another has to pass the `value` to go back to. A picker that is made with options starts at the first one as well. Pass a `value` with the options whenever the row matters more than the text.

**`infinite` is remembered.** It may be set at any time, with options or without, and stays until it is set again. Changing it keeps the selection. `visibleRows` is likewise independent of the options.

Options and a mode that are the same as before change nothing when no `value` comes with them, so such a refresh does not disturb a roller that is being turned or still moving. A roller that is being turned when they do change goes back to its selected row.

On firmware older than these rules, `options` without a `value` select the first one and turn `infinite` off unless it is in the same call, `infinite` alone does nothing, and an infinite roller takes a `value` past the end for a row further round. Passing `value` and `infinite` with every change of `options` works on both.

A dropdown's options may be set while the user has its list open, by a timer or a `fetch()` for instance. The list stays open, shows the new options, and is resized and placed to fit them. It also stays where the user scrolled it, unless a `value` in the same call selects another row, in which case it scrolls to that. A finger that is on the list at that moment picks whatever row is under it when it lifts, and nothing if the new list does not reach that far. What [closes the list](#what-else-closes-it) is something else.

### A dropdown's list

A dropdown near the top of the screen, where its list has the most room, and a label that shows what was picked:

```js
const TIMES = ["5 min", "15 min", "30 min", "1 hour"];
const pick = lv.dropdown(lv.screen(), { align: "top-mid", y: 4, w: 140, options: TIMES, value: 1 });
const shown = lv.label(lv.screen(), { align: "bottom-mid", y: -8, text: TIMES[1] });
pick.on("change", w => shown.set({ text: TIMES[w.value()] }));
```

The same with [the component runtime](ui-runtime.md):

```jsx
const TIMES = ["5 min", "15 min", "30 min", "1 hour"];

function Picker() {
  const [row, setRow] = useState(1);
  return (
    <>
      <dropdown align="top-mid" y={4} w={140} options={TIMES} value={row} onChange={e => setRow(e.value)} />
      <label align="bottom-mid" y={-8} text={TIMES[row]} />
    </>
  );
}

render(<Picker />);
```

Only the closed button is the dropdown itself. What opens over the screen is a list that LVGL makes. A finger opens and closes it, and so can [a script](#from-a-script). There is no prop for that, nor for the side it opens on. The numbers in this section are for this board, as measured in [the host build](host-test.md).

#### Where it opens and how large it is

**Below the dropdown if all of it fits there, and otherwise on the side with more room**, above or below, cut to the height of that room. It then scrolls under a finger. What counts is where the dropdown is on the screen at that moment, not the size of what it is in. A row takes 32 pixels, and `n` options need `32 * n + 14`. So on this screen, 172 high, a dropdown at the top or the bottom has the most room, and one in the middle the least:

| The dropdown is at the | Most of the list there is room for, 172 high | Rows in view | On a display 320 high | Rows in view |
|---|---|---|---|---|
| top | 136 | 4 | 260 | 8 |
| middle | 68 | 2 | 142 | 4 |
| bottom | 135 | 4 | 260 | 8 |

260 is the most a list is given, however high the display. The list opens with the selected row at its top, or as near to that as the end of the list allows.

**It is as wide as the dropdown or as its longest option, whichever is more**, and starts at the dropdown's left edge, or as far left of that as it has to for all of it to be on the screen. A `w` makes a list wider, never narrower than its options, but none is wider than the screen, less the screen's `pad`. An option longer than that is cut off at the right, and a finger scrolls the list sideways to read the rest. The list opens with the start of its options in view.

It is placed when it opens, and again when it is given [other options](#what-a-picker-has-selected) while open. It ends no lower than the screen does: one that comes down to its last row of pixels can cover the dropdown's by one. Moving the dropdown in between, or scrolling a container it is in, leaves the list where it was. Scrolling the screen itself moves the two together, since the list is the screen's child. A list may reach into the `pad` at the bottom of the screen, and a drag on it can then scroll the screen by as much; that is undone when the list closes.

#### What it looks like

The list is a widget of its own, in the theme's dark gray with light text. No prop of the dropdown changes how it looks: `font`, `color`, `bg`, `radius`, `border`, `borderColor` and `pad` are for the closed button only, and `w` reaches the list only as its least width. Nor do those of the container it is in. It takes its font from the screen, so `lv.screen().set({ font: 20 })` makes its rows larger and easier to hit, along with the text of every widget that has no `font` of its own or from its container. A row is then 34 pixels high for 16, 38 for 20, 46 for 28 and 60 for 40.

#### Whose child it is

The list is a child of the screen, wherever the dropdown is. So the dropdown's container does not cut it off, and has no more children for it: `.index()` in there counts the dropdown alone. The screen does have one more, hidden while the list is closed. It is made along with the dropdown, wherever that is, so the widget that is made on the screen next has an `.index()` one higher than you might expect, and it moves to the end of the screen's children when it opens, which takes that one off again.

Being last, an open list is over everything the screen had by then, and takes the touches there. A widget made on the screen while it is open goes on top of it. [The firmware's corner button](#apps-and-getting-back) is always on top, and a tap on it leaves the app, so the part of a list that is under it cannot be used. Under the component runtime the list stays on top, whatever [a render adds](ui-runtime.md#how-the-reconciler-works-and-where-it-stops).

**Deleting the dropdown takes the list along, open or not**, and so does deleting or emptying anything it is in, or starting another script.

#### What else closes it

**No list stays open when nothing of its dropdown can be seen any more.** What a script does to the dropdown, or to anything it is in, closes the list as well:

| What a script does | When the list closes |
|---|---|
| hides the dropdown or something it is in | in the same call |
| shows another tab, or moves a widget among its siblings with `.index(n)` so that the dropdown is on no tab that shows or is pushed out of view | in the same call |
| moves the dropdown out of view, or makes what it is in too small to show any of it, or something above it pushes it out | before the next frame, or the one after that |
| [disables](#disabled) the dropdown | in the same call |

It closes without a `"cancel"`, as with everything a script does, and it stays closed when the dropdown comes back. A dropdown that is still partly in view keeps its list, and so does one with another widget drawn over it, and one that left the view because the screen itself was scrolled, which takes the list along.

On firmware older than this only the last of these closes it. The list of a dropdown that gets hidden or is on another tab stays on the screen there, and a row of it can still be picked.

#### From a script

`.open()` opens the list and `.close()` closes it. Both return the dropdown, and `.isOpen()` says whether its list is open, whoever opened it. A button that opens a picker:

```js
const pick = lv.dropdown(lv.screen(), { align: "top-mid", y: 4, options: ["5 min", "10 min", "20 min"] });
const change = lv.button(lv.screen(), { align: "bottom-mid", text: "Change" });
change.on("click", () => pick.open());
```

- **The list is the same one**, in the same place and with the same rows as after a tap, and a person uses it like any other: picking a row, tapping the dropdown or touching the screen beside it closes it, and is heard as in the table below.
- **Neither raises anything.** There is no `"ready"` for a list that a script opens, and no `"cancel"` for one that a script closes. A `"cancel"` can therefore come without a `"ready"` before it.
- **`.open()` does nothing where a person could not open the list**: on a dropdown that is disabled, or of which nothing can be seen, because it is hidden, on another tab or out of view. Nothing opens later either, when that is over. Nor does it do anything to a list that is open already, which stays where it is scrolled. Ask `.isOpen()` where it matters.
- **One list is open at a time**, so opening one closes another, without a `"cancel"`.
- **A finger that is on the dropdown or its list [is let go of](#touch-and-scrolling)** when one of them changes something. So a list that closes under a finger has no row picked when that lifts, and one that the dropdown's own `"press"` handler opens is not closed again by the same tap.
- **Both can be called from any handler**, the dropdown's own included. One that opens the list again in `"cancel"` keeps it open through a pick and a touch beside it, though a tap on another dropdown still closes it and opens that one.
- **What has the focus loses it** to a dropdown that is opened, as when it is tapped.

On any other kind of widget they throw a `TypeError`, and on firmware older than this there are no such methods: `if (pick.open) pick.open()` works on both.

#### What a finger does

| The finger | What the dropdown raises, in order | `.value()` in the handlers |
|---|---|---|
| taps the closed dropdown, which opens the list as it lifts | `"press"`, `"ready"`, `"release"`, `"click"` | the selected row |
| is on the list, or scrolls it | nothing | |
| lifts from a row, or beside it at the same height, which closes the list | `"cancel"`, `"change"` | the new row in both, also when it was the selected one already |
| slides off the list and lifts above or below it, which leaves the list open | nothing | the selected row |
| taps the dropdown again, which closes the list as it lifts | `"press"`, `"cancel"`, `"release"`, `"click"` | the selected row |
| comes down on anything else but a keyboard, which closes the list at once | `"cancel"` | the selected row |

There is a `"pressing"` after each `"press"` too, as on [any widget](#events). A finger that comes down on the list, or beside it, is not a press of the dropdown, so the dropdown raises no `"release"` for it. While the list is open `.value()` is the row that is selected, not the one under the finger, until that is picked. Nothing a script does raises any of these, [opening and closing the list](#from-a-script) and giving it [new options](#what-a-picker-has-selected) included.

**A touch beside the list is not used up by closing it.** The widget there gets it as well, so a tap meant only to dismiss the list presses the button it lands on. A tap on a second dropdown closes the first and opens the second: `"cancel"` on the one as the finger comes down, then `"ready"`, `"release"` and `"click"` on the other as it lifts. No two are open at a time.

**A row is picked where the finger lifts, not where it came down.** On a list with room for all its options, a finger that slides to another row picks that one, though the one it came down on stays marked, and one that slides off the side of the list still picks the row at that height. One that lifts above or below the list picks nothing, so sliding back onto the dropdown is a way to leave everything as it is, and the list stays open for another try. Where the list or the screen scrolls, a finger that has scrolled picks nothing either.

On firmware older than these rules, a finger that lifts well above the list or anywhere below it picks the last row, a long option goes off the right of the screen, and dragging it into view scrolls the whole screen, which stays there after the list has closed.

### Which tab is shown

**A tabview stays on its tab until a person or a script picks another.** A new size of the tabview or of anything it is in, down to none at all, `hidden`, a new font or padding, and tabs that are added do not change it. Deleting tab pages follows [a rule of its own](#widget-methods).

`value` is the index of the tab, counted from 0. It is a whole number held to the tabs there are: a negative one is the first and one past the end is the last. A tabview is made before its tabs, so one past the end is also remembered: `lv.tabview(p, { value: 2 })` shows the third tab as soon as `.addTab()` has made it. That ends when a person changes the tab, a script sets another `value`, or a tab page is deleted.

On firmware older than this, `value` does nothing on a tabview, `.value()` is `undefined`, a tabview that is made wider can end up on an earlier tab, and one whose pages get a width of zero can reset the board.

### Touch and scrolling

A widget is made with these, and each of the props can be changed and changed back at any time:

| Widget | `clickable` | `scroll` | `flex` |
|---|---|---|---|
| obj, chart, textarea, keyboard, dropdown, led, and the page `.addTab()` returns | `true` | `true` | `"none"` |
| list, tabview | `true` | `true` | `"column"` |
| button, slider, switch, arc, bar, checkbox, roller | `true` | `false` | `"none"` |
| the row `.add()` returns | `true` | `false` | `"row"` |
| label | `false` | `true` | `"none"` |
| spinner, box | `false` | `false` | `"none"` |

A widget that is not clickable raises no `"press"`, `"pressing"`, `"longpress"`, `"release"` or `"click"`, and a touch goes to whatever is under it. So a tap on the caption of a button is the button's, and a label needs `clickable: true` to be tapped itself. A plain `lv.obj` over other widgets takes their touches unless it is given `clickable: false`, and an `lv.box` does not. That is about the one widget: what is inside it can still be touched, while hiding a widget covers everything in it. The tab buttons and pages of a tabview and the open list of a dropdown are widgets of their own to LVGL, so `clickable: false` does not stop a new touch on those.

**Taking touch away ends the press in progress.** When a widget under a finger gets `clickable: false`, `hidden: true` or `disabled: true`, when something it is in is hidden, or when an arc loses its knob, the press is over there and then. The widget raises nothing more for it but [the `"release"`](#one-release-for-each-press) when the finger lifts, neither a `"pressing"` nor a `"click"` nor a `"change"`, its value stays what it was, and the finger is ignored by everything until it is lifted and put down again. It makes no difference whether the prop comes from a handler of the widget, from another widget's, from a timer or from a render, or whether it is put back at once: `w.set({ clickable: false }).set({ clickable: true })` is how to let go of a finger. Other handlers of the event that is being handled still run. A row that is picked in a dropdown is the one case with something left to hear: its `"cancel"` comes first, after the finger has lifted, and the `"change"` that belongs to the pick follows even if the `"cancel"` handler took touch away.

A finger on a dropdown's open list counts as one on the dropdown, and one on a tab button, or swiping the pages, as one on the tabview. A swipe that ends this way goes back to the page it started from. `scroll: false` does the same to a finger that is scrolling that very widget, and so does `disabled: true` if the finger came down on something in it: it stops where it is, or at the edge if it was pulled past it, and what the finger was put down on raises nothing more but its `"release"`.

A `disabled` widget takes no touches either, but [keeps them from what is behind it](#disabled).

On firmware older than these rules, `scroll: true` does nothing once scrolling is off, `flex: "none"` is ignored, turning `oneLine` off loses the field's `h`, and only an arc's drag ends when it stops being clickable, while every other widget goes on hearing the finger until it lifts.

### The filled part and the knob

A slider, a bar, an arc, a spinner and a switch are drawn in up to three parts, and have a prop for the color of each:

| Widget | Track | Filled part | Knob |
|---|---|---|---|
| slider | `bg` | `indicatorColor` | `knobColor` |
| bar | `bg` | `indicatorColor` | has none |
| arc | `trackColor` | `indicatorColor` | `knobColor` |
| spinner | `trackColor` | `indicatorColor`, the part that goes round | has none |
| switch | `bg`, seen while it is off | `indicatorColor`, seen while it is on | `knobColor` |

```js
const ring = lv.arc(lv.screen(), { w: 150, h: 150, align: "center", knob: false, angles: [0, 360], rotation: 270,
                                   range: [0, 1500], value: 1500, arcWidth: 8, indicatorColor: "#E53935" });
lv.label(ring, { text: "25:00", font: 40, align: "center" });
ring.set({ indicatorColor: "#43A047" });   // the break is green
```

None of these has text of its own, so `color` does nothing to them but pass to labels inside. A color is written as it is for `bg`, and a value that is no color, `false` for one, is ignored. Each color can be set at any time, whether or not the part shows at the moment: a switch that is off keeps its `indicatorColor` for when it is on, and an arc without a knob its `knobColor` for when it has one again.

**`"theme"` takes back what a script has set**, and the part looks as it does on a widget that was never given the prop. It works for `indicatorColor`, `knobColor`, `trackColor`, `arcWidth`, `bg`, `opacity`, `gap` and `textAlign`, and for no other prop: `color: "theme"` is black.

On firmware older than these props they are ignored like any other unknown key, and the parts keep the theme's look.

### An LED's value and brightness

`value` is whether the lamp is lit and `brightness` is how bright it is while it is, and neither changes the other. So the two give the same lamp in one `.set()` or in two, in either order:

| `value` | `brightness` | The lamp | `.value()` |
|---|---|---|---|
| not given yet | not given yet | on, at 255 | `true` |
| `true` | `n` | on, at `n` | `true` |
| `false` | `n` | off, whatever `n` is, and `n` is kept for when it is turned on | `false` |
| `true` | `0` | on, but drawn like one that is off | `true` |

A lamp that is off is drawn black, with no glow around it, so on a black background it cannot be seen. A `border` does not help, since LVGL darkens that along with the rest of the LED; a lighter `lv.obj` behind it does. For a lamp that should glow faintly instead of going out, leave it on and change its `brightness`. No script can read the brightness back.

On firmware older than this rule the two are one setting: turning an LED on puts its brightness at 255, off is a dim lamp at 80, no `brightness` goes below that, and `.value()` is whether the brightness is above it.

### An arc as a dial

A dial with its value in the middle, which saves the value when the finger lifts:

```js
const dial = lv.arc(lv.screen(), { w: 150, h: 150, align: "center", pad: 5, range: [0, 100], value: 40 });
const shown = lv.label(dial, { text: "40", font: 28, align: "center" });
dial.on("change", w => shown.set({ text: String(w.value()) }));
dial.on("click", w => fs.write("/level.txt", String(w.value())));
```

The same with [the component runtime](ui-runtime.md):

```jsx
function Dial() {
  const [level, setLevel] = useState(40);
  return (
    <arc w={150} h={150} align="center" pad={5} range={[0, 100]} value={level}
         onChange={e => setLevel(e.value)} onClick={e => fs.write("/level.txt", String(e.target.value()))}>
      <label font={28} align="center" text={String(level)} />
    </arc>
  );
}

render(<Dial />);
```

Give a dial `w` and `h` that are the same. Without a `value` it starts at 0, or at the end of its `range` that is nearer to 0 if that is not in it, as a slider does. (On older firmware an arc without a `value` can read back -32768, and is then drawn half full.) The rest of this section says why the box is square, and what else a finger does. The numbers in it are for this board, as measured in [the host build](host-test.md).

#### Where a finger turns it

A finger does not have to find the knob, or even the ring. It can come down anywhere on the arc's box, corners included, or up to 13 pixels outside it, except in the middle:

| `w` and `h`, with no `pad` | Turns nothing within this many pixels of the center |
|---|---|
| 160 | 51 |
| 130 | 40 |
| 100 | 26 |
| 80 | 16 |
| 60 | 6 |
| 50 and less | 1 |

Those are for a line of 12 pixels. A wider one makes that circle smaller: on an arc of 130 it is 49 with an `arcWidth` of 0, 46 with 4, 25 with 20, 5 with 30, and 1 from 32 on.

A touch in the middle is still the arc's: it raises `"press"` and `"click"` and changes nothing, also on a label there, which takes no touches of its own. If it slides out of the middle without lifting, it starts to turn the dial. The 13 pixels around the box are taken from a widget that was made before the arc, and not from one that was made after it.

Once the finger is turning the dial, only its direction from the center counts. It may go through the middle, or off the widget, and farther out it has more room for each value.

**The dial turns towards the finger, and does not jump to it.** It does so at 720 degrees a second at most, for as long as the finger is down, moving or not. So a tap of a tenth of a second on the far side turns it by some 70 degrees at most, and a finger that rests there brings it all the way. It stops when the finger lifts, wherever it has got to. A script that sets the value in the meantime moves the knob, and the finger then turns it back.

#### What a script hears

`"press"` and a first `"pressing"`, then a `"change"` for each new value on the way, each just before the `"pressing"` of the same moment, and a `"click"` when the finger lifts. A drag longer than 400 ms raises `"longpress"` on the way. `.value()` is where the knob is, at any moment, which can be behind the finger.

**A drag of a dial ends in a `"click"`**, however long it was and wherever the finger lifts, unless something [takes touch away](#touch-and-scrolling) first. An arc does not scroll by itself, and a drag that starts on it, in the middle too, does not scroll the page it is on or swipe a tabview. So `"click"` is the place to save a value that `"change"` reports many times. A touch in the middle raises it as well, with the value unchanged. An arc with `knob: false` lets all of this through to what is under it.

#### Angles and values

Angles are whole degrees, clockwise, from 0 at the right: 90 is the bottom, 180 the left and 270 the top. The ring goes clockwise from the first of `angles` to the second, and `[135, 45]` is what an arc starts with: 270 degrees, with a gap of 90 at the bottom. `rotation` is added to both. It may be negative or more than 360, by any number of turns.

`[0, 360]` is a full circle, and `rotation` says where it begins, so `angles: [0, 360], rotation: 270` begins at the top. Two angles that are the same, or are once 360 is taken off the second (`[90, 450]`), make a ring of no length: only the knob is drawn, and it cannot be turned. An angle above 720 or below -360 is brought back between them by whole turns, so one that a script keeps adding to goes on pointing round. That is done for each of the two by itself, so a full circle that starts farther round can become a ring of no length as well: `[400, 760]` is `[40, 40]`, and `[-400, -40]` is `[-40, -40]`. Use angles from 0 to 360 for a full circle, and turn it with `rotation`.

Values go clockwise as well, from the first of `range` at the start of the ring to the second at its end. With the larger one first, `[100, 0]`, they go down clockwise, and the filled part is the one from the knob to the end.

**A finger in the gap changes nothing**, except within about 16 pixels of an end, which counts as that end.

**A dial that is dragged past its end waits there**, however far round the finger goes, and follows it again once it has come back over that end. So one drag never goes from the largest value to the smallest or back, on a full circle either, where the two are at the same place. Lifting the finger and putting it down again does, since a new touch turns the dial to where it is. Three things decide what counts as past the end:

- A finger that comes down on the knob, or within about 16 pixels of it, has hold of it. With the knob at an end that makes no difference between one side of it and the other, so a full circle that begins at the top and is at its largest value stays there under a finger that is just past the top. Farther from the knob the finger is where it is.
- A finger that comes down in the gap, and not on the knob, turns the dial from whichever side it comes out on.
- A finger that goes across the middle, nearer to that than to the ring, or that gets more than a quarter of the way round between two looks at it, has not gone past an end, and the dial turns to where it is.

For something that has no ends, a compass or a clock hand, a dial that stops is wrong. `"pressing"` [tells where the finger is](#events), so a script can count the turns itself: leave the arc without a knob, and set its `value` from the angle of the finger on an `lv.obj` under it.

**A range may have as few values as you like**, `[0, 5]` for a rating or `[0, 1]` for a switch. The knob goes from value to value and is never between two, and a finger has to get half of the way to the next one. It takes [the time to turn that far](#where-a-finger-turns-it) for each of them, some 40 ms with `[0, 5]`, so a quick tap on the far side gets the dial only part of the way. For steps, let each value be one: with `range: [0, 12]`, `w.value() * 5` is a number of minutes in steps of five.

On firmware older than these rules, a finger past the end of a dial turns it all the way to the other one, through the values between them. And a dial of few values does not leave either end: `[0, 12]` on the default angles stays at 0 or 12 while a finger drags it, and so does `[0, 16]` on a full circle. A `range` at least 20 wide works there.

A finger cannot set more than one value for each degree. With `[0, 1000]` on the default angles it reaches both ends and about a quarter of what is between them.

#### The size of the ring and the knob

The ring is 12 pixels wide and the knob 23 across, whatever the size of the arc, until `arcWidth` says otherwise. The ring touches the edges of the box, and the knob, which is centered on the ring, reaches 5 pixels past them. The parent cuts that off where it ends itself, as the screen does. `pad: 5` keeps the knob inside the box, by making the ring that much smaller on each side.

**What is left in the middle for a label** is a circle of `w`, less twice the `arcWidth` and less twice the `pad`. With a knob it is 10 less, to be clear of that. For an arc of 130 without a `pad`:

| `arcWidth` | The knob | Inside the ring | Clear of the knob |
|---|---|---|---|
| 4 | 15 | 122 | 112 |
| not given, which is 12 | 23 | 106 | 96 |
| 20 | 31 | 90 | 80 |
| 30 | 41 | 70 | 60 |

A line of text is not a circle, so its corners are what has to fit: one of `a` by `b` pixels needs a circle of `Math.hypot(a, b)`. `.bounds()` of the label gives `a` and `b`. `.bounds()` of the arc is its box less the `pad`, and not the inside of the ring.

The knob is 11 pixels larger than the line is wide, or 10 for an odd width, and reaches as far past the box for any `arcWidth`. A line of 0 is not drawn, with only a small knob left if there is one. One that is at least half as wide as the ring fills it to a disc, and the knob goes on growing with the number. The 12 comes from the theme, which works it out from `LV_DPI_DEF`, so it is another number on [another board](#default-sizes), and a layout that depends on the width should give one.

The ring is a circle as wide as the shorter of `w` and `h`, at the top left of the box. If those differ, a child with `align: "center"` is not in the middle of it.

No prop sets the size of the knob apart from the ring's, or the color of the ring behind [the filled part](#the-filled-part-and-the-knob). `bg`, `border`, `borderColor` and `radius` are for the square box, and `color` and `font` for labels inside the arc that have none of their own.

A small dial has little room for each value. This panel has about 10 pixels to the millimeter, and on the default angles the 101 values of `[0, 100]` are 2.8 pixels of the ring apart at 130, 2.1 at 100, 1.6 at 80 and 1.1 at 60.

### An arc's knob

An `lv.arc` is a dial: it has a knob, and a drag along it sets its value and raises `"change"`. With `knob: false` it is an indicator, which shows its value and takes no touch. `knob` can be set either way at any time, in the maker or later, as often as you like, so one arc can be a dial while an app is idle and a progress ring while it runs. An arc whose knob was taken off and put back looks and behaves like one that always had it. The value, range, angles, rotation, width and colors are not affected either way.

An arc can be touched when it has a knob and `clickable` is not `false`:

| `knob` | `clickable` | The arc |
|---|---|---|
| `true`, or never set | `true`, or never set | has a knob, and can be dragged |
| `true`, or never set | `false` | has a knob, and cannot be touched |
| `false` | either | has no knob, and cannot be touched |

The two are kept apart, so the order they are set in does not matter, in one call or in several: `clickable: false` still holds after the knob has gone and come back, and `clickable: true` does not make an indicator touchable. A touch on an arc that takes none goes to whatever is under it, so to make an indicator that can be tapped, put it on a clickable `lv.obj`.

If the arc stops being touchable while a finger is dragging it, the drag ends there, [as on any widget](#touch-and-scrolling). Turning the knob back on in the meantime does not resume it.

On firmware older than these rules, `knob: true` does nothing once the knob is gone, and `clickable: true` sent after `knob: false` makes the arc draggable without a knob.

### Events

`w.on(event, fn)` calls `fn` each time `event` is raised on `w`. These are all the events there are, and any other name throws a `TypeError`:

| Event | Raised by | When |
|---|---|---|
| `"press"` | any clickable widget | a finger comes down on it |
| `"pressing"` | any clickable widget | right after `"press"`, and then again each time the firmware reads the touch panel until the finger lifts, whether or not it moved, has left the widget or is scrolling something |
| `"longpress"` | any clickable widget | once, when the finger has been down for 400 ms and has scrolled nothing. It is still down, and need not have stayed still or on the widget |
| `"release"` | any clickable widget | once for each `"press"`, when that finger lifts, [however the press went on](#one-release-for-each-press) |
| `"click"` | any clickable widget | the finger lifts and has scrolled nothing. It need not lift on the widget, and it may have been a long press or a drag along a slider. A roller that was turned raises none |
| `"change"` | slider, switch, arc, chart, tabview, textarea, keyboard, checkbox, roller, dropdown, spinner | a person did what counts as a change for that kind of widget, which [Who raises change](#who-raises-change) lists. A value that it changed is already the new one |
| `"ready"` | textarea, keyboard, dropdown | the tick key of a keyboard is let go: on the keyboard, then on the textarea it types into. Enter in a textarea with `oneLine`: on the textarea only, as the key goes down and again each time it repeats. A dropdown: a tap has opened its list |
| `"cancel"` | textarea, keyboard, dropdown | the key of a keyboard that shows a keyboard or a cross is let go: on the keyboard, then on the textarea. A dropdown: a pick or a touch has closed its list |

Clickable is [a prop](#touch-and-scrolling), and which kinds start with it differs. The bar and the pages of a tabview cover it, so a finger only reaches the tabview itself where a `pad` leaves room.

**What the handler is given.** `fn(widget, x, y)` while an input device is dispatching, with the current touch point in screen coordinates; otherwise just `fn(widget)`. `x, y` is where the finger is, which need not be on this widget: a textarea's `"change"` comes with the place of the key that typed.

**Every event is a person's doing.** Nothing a script does raises one, and that includes opening and closing a dropdown's list and giving it new options.

**A widget acts on a touch before its handlers hear of it.** So a `"change"`, `"ready"` or `"cancel"` comes before the `"press"`, `"pressing"`, `"release"` or `"click"` that the same moment raises on that widget. A tap on a slider is `"press"`, `"change"`, `"release"`, `"click"`, and one on a chart is `"change"`, `"press"`, `"release"`, `"click"`, each with its `"pressing"` right after the `"press"`.

**A long press still ends in a `"click"`.** A long-press gesture that must not also count as a tap has to claim the click itself, or [end the press](#touch-and-scrolling). [Tapping or holding](#tapping-or-holding) shows how.

**`"ready"` and `"cancel"` leave the keyboard and the text as they are.** Neither hides the one nor changes the other, so what the keys mean is up to the handler.

**A dropdown's `"cancel"` is not the opposite of a pick.** It says that a person has closed the list, whoever opened it, and comes once each time. There is none when [a script closes it](#from-a-script), or [what a script does](#what-else-closes-it) has it closed, or the dropdown is deleted. The list also closes when a row is picked, and then `"cancel"` comes first, with `.value()` already the new row, and `"change"` after it. The other ways to close it are a second tap on the dropdown and a touch on anything but the list or a keyboard. On older firmware such a touch raises a `"cancel"` even if the list is closed already, or never opened.

**The screen does not hold on to a finger, and every other widget does.** One that comes down on `lv.screen()` itself and slides onto a widget, without scrolling the screen, raises `"pressing"` and `"longpress"` there, without a `"press"` before them or a `"release"` or `"click"` after. The screen, which had the `"press"`, gets the `"release"` when the finger lifts.

An event is raised on one widget, and what that is inside of does not hear it.

**A label, a spinner and a box hear nothing without `clickable: true`**, since they are made without it, so `lv.label(scr, { text: "Next" }).on("click", next)` never calls `next`. [`tools/check-js-api.mjs`](../tools/check-js-api.mjs) warns about such a handler, in a call of `.on()` and in an attribute like `onClick={…}`, for the five events of a touch and for a spinner's `"change"`. It does so only where the file shows that nothing makes the widget clickable: every props object it is given is written out, with no `clickable` but a literal `false`, and the widget is not handed to a function, kept under another name or, in JSX, given a `ref`. A line that means it opts out with a `// check-js-api: handler without clickable on purpose` comment.

A widget may have several handlers for one event, which run in the order they were added, and there is no way to take one off. One that is added while the event is being handled waits for the next. Any handler may delete its own widget or anything that contains it: [`.delete()`](#widget-methods) says what happens then. A name the widget never raises is accepted, and its handler never runs.

### One release for each press

**After a `"press"` comes one `"release"`, when the finger lifts.** It comes whether or not the finger is still on the widget, has moved, was held for long or is scrolling something. If there is a `"click"` it follows right after, so `"release"` is where to end what `"press"` began, and `"click"` stays the one that means a tap.

It also comes when the script itself [ended the press](#touch-and-scrolling), by hiding the widget for instance. It still waits for the finger to lift, so nothing a script does raises it, its handler never runs inside a `.set()` or any other call, and by then the widget may be hidden or take no touches.

The handler gets `x, y`, the last place that finger was. (One exception: when the panel reports a lift and a new touch between two passes of the firmware's loop, and the new touch lands on a widget with no handlers, the first press's `"release"` waits for the second lift and carries its place.) If it ends the press or deletes the widget, the `"click"` that would have followed does not come.

There is no `"release"` when the widget is deleted before the finger lifts, or another script is started, since its handlers go with it. The new script hears nothing of a finger that was down when it was started, wherever that is and whatever it does, until it is lifted and put down again. (On older firmware it hears a `"click"` on `lv.screen()` if the finger was on the screen itself.) And there is none without a `"press"` before it, so a finger that came down on `lv.screen()` and [slid onto a widget](#events) raises none there.

On firmware older than this event, `.on("release", fn)` throws a `TypeError`.

### Tapping or holding

`"longpress"` comes 400 ms after the `"press"`, or a few milliseconds later, since the touch panel is only read every so often. That is LVGL's default, which the firmware leaves alone and no prop changes. It comes once and does not repeat, and the `"click"` still follows when the finger lifts. So a widget that does one thing when it is tapped and another when it is held keeps a flag, which the hold sets and the click looks at:

```js
const row = lv.button(lv.screen(), { align: "center", w: 200, h: 48, text: "Tap or hold" });
let held = false;
row.on("press", () => { held = false; });
row.on("longpress", () => { held = true; console.log("held"); });
row.on("click", () => { if (!held) console.log("tapped"); });
```

The flag is cleared by the next `"press"` and not by the `"click"`, because a `"click"` does not always come: a long press that goes on to scroll something has none.

**For another length of time, use a timer.** 400 ms is short for something that cannot be undone. A [one-shot timer](#timers) that starts with the press and stops with the release is a hold of any length:

```js
const erase = lv.button(lv.screen(), { align: "center", w: 200, h: 48, text: "Hold to erase" });
const hold = lv.timer(1500, () => erase.set({ text: "Erased" }), { once: true });
hold.stop();        // nothing is held yet
let x0 = 0, y0 = 0;
erase.on("press", (w, x, y) => { x0 = x; y0 = y; hold.restart(); });
erase.on("pressing", (w, x, y) => { if (Math.hypot(x - x0, y - y0) > 30) hold.stop(); });
erase.on("release", () => hold.stop());
```

The `"pressing"` handler gives up when the finger moves away. Without it a finger that slides off the button or scrolls a list goes on holding, as the timer knows nothing of where the finger is. A widget that is deleted under the finger [raises no `"release"`](#one-release-for-each-press), so what deletes it stops the timer as well. [In JSX](ui-runtime.md#tapping-or-holding) both patterns are a small component.

### Who raises change

**`"change"` means that a person changed something, and nothing a script does raises it.** That holds for every widget and for every way of setting it: `.value(v)`, any prop in `.set()` or in the maker, `options` or a `range` that move the value, and the other methods. So a handler can write the value back, to correct it or because it came from shared state, without being called again. A script that changes a value and wants its handler's work done calls that function itself.

What a person does raises it with the value already set:

| Widget | `"change"` is raised | `.value()` in the handler |
|---|---|---|
| slider, arc | for each new value under the finger: many times during a drag, once for a tap on a slider, and not at all for a touch that leaves the value where it was | the number |
| switch, checkbox | once each time it is switched | `true` or `false` |
| roller | once when the finger lifts, even if it ends on the same row. Not with a single option | the row |
| dropdown | once when a row is picked, even the one that was selected. Not when the list opens, or closes without a pick | the row |
| textarea | once for each key that alters the text. Not for a key that does not: one refused by `maxLength`, enter with `oneLine`, backspace with nothing before the cursor, an arrow | the text |
| keyboard | once for each key pressed, whether it types or not | `undefined` |
| tabview | once when a tap or a swipe shows another tab | the tab |
| chart | once when a finger comes down on it | `undefined` |
| spinner | never, unless `clickable: true` lets it be dragged like an arc | `undefined` |
| bar, led, and the rest | never | |

A key that is held down repeats, and each repeat counts.

On firmware older than this rule, setting a textarea's text raises `"change"` as well, and so does a resize that makes a tabview change its tab.

### Widget methods

- `.set(props)` — apply props, returns the widget (chainable)
- `.on(event, fn)` — calls `fn(widget, x, y)` each time a person does what `event` names; returns the widget. [Events](#events) lists the names and when each is raised. A name that is not one of them, or an `fn` that is not a function, throws a `TypeError`
- `.value()` / `.value(n)` — get/set for slider, bar, arc, switch, checkbox, led, textarea, the two pickers (where it is the selected index, so a script indexes its own `options` array rather than parsing a string back) and tabview (the [active tab's index](#which-tab-is-shown)). Setting it, here or with `.set({ value })`, [raises no `"change"`](#who-raises-change)
- `.add(text)` / `.add()` — lists only; returns the row's button handle, whose text `.set({ text })` changes. Without a text the row is empty, for [columns](#a-row-with-columns)
- `.addTab(name)` — tabviews only; returns the tab's content container
- `.push(n)` — charts only; appends to the series, shifting left when full. A number outside the `range` is drawn at its edge, one [too large for 32 bits](#how-wide-a-range-can-be) too. 2147483647 itself is LVGL's mark for no value, and leaves a gap
- `.target(textarea)` — keyboards only; types into that field from now on. `null` detaches the keyboard, so its keys type nowhere. Anything else throws a `TypeError`, `undefined` and a missing argument included. Deleting the field detaches the keyboard by itself, and a handler of either one may delete the other as well as its own
- `.open()` / `.close()` / `.isOpen()` — dropdowns only; open and close the list, and say whether it is open. The first two return the widget and [raise no event](#from-a-script)
- `.clean()` — deletes all children (their callbacks are released via the DELETE hooks). Throws a `TypeError` on a textarea, a roller and a tabview, which LVGL builds out of children they cannot do without. The other fifteen kinds, list rows and tab pages allow it
- `.delete()` — deletes this one widget and its subtree, leaving its siblings alone. Any handler may delete its own widget, or anything that contains it, on the spot, with this or with `.clean()`: the rest of the handler still runs, the widget's other handlers do not, and every handle to what was deleted throws from then on. Deleting a tab page takes its tab out of the bar as well. The page that is shown stays, and if it is the one deleted, the next takes its place, or the one before when there is none after. No `"change"` is raised, and a tabview with no tabs left takes new ones. Firmware older than this rule leaves the tab in the bar, where it and those after it each show the page of the next. Throws on the screen itself
- `.index()` / `.index(n)` — read or set this widget's position among its parent's children. Moving an existing widget is how a reordered list keeps the widgets it already had. A negative `n` counts from the end. With `count` children, any `n >= count` or `n < -count` does nothing. Two moves mean more than the order of drawing and layout: a button's or a row's `text` goes to the first label inside it, so a label of yours moved ahead of the caption takes over the next `.set({ text })`, and a tab page moved among its tabview's pages is shown by the tab whose place it took, since the tabs stay where they are (and that is the tab that goes if the page is deleted)
- `.bounds()` — `{ x, y, w, h }` of the content area in screen coordinates; combine with the `x, y` from a pointer event to place children under a finger

Every method sits on one shared prototype, so the ones marked "lists only" and the like exist on every handle and refuse at the point of the call: `lv.label(p, {}).push(3)` throws `push() only works on lv.chart widgets`. [`tools/check-js-api.mjs`](../tools/check-js-api.mjs) catches that on the PC where it can see what the receiver is — a `const` bound straight to a maker call, and chains through `.set()` and `.on()`. A widget from `.add()` or `.addTab()`, a function parameter or anything the check sees reassigned is left to the board, so the failure above is still reachable; the check narrows the gap rather than closing it. A line that means to call the wrong method (the misuse section of [`app/selftest.js`](../app/selftest.js)) opts out with a `// check-js-api: wrong kind on purpose` comment.

### Timers

`lv.timer(ms, fn, options?)` calls `fn`, with no arguments, every `ms` milliseconds until it is stopped. `{ once: true }` makes a one-shot, which calls it once. Any true value will do for `once`, and without it, or with a false one, the timer repeats. It is the only option there is. Options that are not an object (`null` and `true` included) throw a `TypeError`, since ignoring them would leave a timer that repeats; `undefined` is the same as leaving them out.

The time is a whole number of milliseconds, with the fraction dropped. Under 10, which includes 0, a negative number and `NaN`, it is 10, and over 2^31 - 1 (24.8 days) it is that. It is the least that passes, not an exact one: timers run between frames, so one that comes due during slow work is late, and a late one runs once rather than catching up.

The handle has two methods, which work on both kinds and return nothing:

| Method | On a timer that is waiting | On one that was stopped, or a one-shot that has fired |
|---|---|---|
| `.stop()` | it does not fire | does nothing |
| `.restart()` | the whole period starts over from now | the timer starts again, with the same period, function and kind |

So a handle can be used for as long as the script keeps it. A timer may stop or restart itself, stop or restart another, and make new ones from inside its own `fn`, and there the last of `.stop()` and `.restart()` counts. A one-shot whose `fn` throws has fired like any other. A script need not keep the handle: a timer nobody holds still fires. When the app is [left](#when-the-app-is-left), its timers go without firing, a one-shot that is waiting included. Both `lv.timer()` and a `.restart()` that has to start a timer again throw a `RangeError` when there is [no memory for it](#how-many-widgets-fit).

#### Timers and the screen

Timers cannot keep the screen from being drawn or a touch from being read, whatever they do: not a chain of one-shots that each make the next one first, not timers that stop and start one another, and not any number of them that are always due. Between two looks at the display, which comes with the touch panel behind the timers, these rules hold:

- **No timer is called twice.** One that is made, or started again after it had ended, waits until the display has had its turn, even if its time is up before.
- **The callbacks have 100 ms together.** Once those are over no other one begins, so the screen waits for 100 ms and the callback that was running then. The ones that were due and had no turn come next, ahead of any that had one. So with more work than there is time for, every timer is late, and none is left out.

What a callback takes is up to you. One that works for 4 seconds is within [its time](#a-call-has-5-seconds), and the screen stands still for as long, every time. The same goes for an event handler, and for the promise queue, which is run until it is empty: `await` in a loop does not let the screen be drawn, and a timer does. Timers that are due together are called with the newest first, and promise work that one of them leaves may run before the next.

A timer that is stopped in a callback gives [its memory](#how-many-widgets-fit) back when the callbacks are through, so a loop that makes and stops thousands of them in one call can get a `RangeError`.

#### Doing something once a person stops changing it

A slider raises `change` for every step of a drag, and a file should not be written that often. One timer that every change puts off (a debounce) saves once, 600 ms after the last of them:

```js
let level = 80, unsaved = false;
const save = () => { if (unsaved) unsaved = !fs.write("/settings.json", JSON.stringify({ level })); };

const soon = lv.timer(600, save, { once: true });
soon.stop();        // nothing to save yet
sys.onExit(save);   // what is still waiting when the app is left

lv.slider(lv.screen(), { align: "center", w: "80%", range: [0, 100], value: level }).on("change", w => {
  level = w.value();
  unsaved = true;
  soon.restart();
});
```

The timer goes with the app, so a change made less than 600 ms before the app is left would be lost without [`sys.onExit()`](#when-the-app-is-left). `unsaved` is what keeps that from writing a file that is already right, and it stays true when `fs.write()` returns `false`, so the exit tries once more. A reset or a power cut still loses what has not been written, which is every change since the last pause of 600 ms, so keep the time short. [In JSX](ui-runtime.md#saving-once-a-person-stops-changing-it) an effect's cleanup does the same.

#### Long work, a piece at a time

While your code runs, nothing is drawn and no touch is read, and a call that takes [more than 5 seconds](#a-call-has-5-seconds) ends the app. So work that takes longer than a moment goes into a timer that does a piece of it each time, and stops by the clock rather than after so many items, since the board may be busier than when you measured:

```js
function inPieces(items, each, done) {
  let i = 0;
  const t = lv.timer(10, () => {
    const until = sys.uptime() + 20;
    while (i < items.length && sys.uptime() < until) each(items[i++]);
    if (i === items.length) { t.stop(); done(); }
  });
  return t;   // .stop() gives up on the rest
}
```

An `await` in a loop is no such pause unless something outside your script settles it. `await null`, or an `async` function that has nothing to wait for, goes on within the same turn of the promise queue, before anything is drawn. A promise that a timer resolves is one: `await new Promise(go => lv.timer(10, go, { once: true }))`.

## fs — files

Paths are absolute. An unprefixed path uses the SD card, falling back to the flash partition when no card is fitted; a `flash:` prefix always means flash. Everything here blocks the UI task and a file over 256 KB cannot be read, so this is for config, logs, and cached data rather than large media.

`fs.available()` tells you whether any storage is mounted, so a script can degrade instead of throwing. Which filesystem a path is on is settled by what was mounted when the board started, not by whether the file is there.

### What each call gives back

Everything but `list`, `read` and `size` returns a boolean, and `false` comes without a reason.

| Call | When it works | Nothing at that path | The directory it would be in is missing | When it does not |
|---|---|---|---|---|
| `fs.read(path)` | the text, `""` for an empty file | `null` | `null` | `null` for a directory, or if [not all of the file could be read](#a-read-that-comes-up-short). A `RangeError` for a file over 256 KB |
| `fs.size(path)` | the bytes in the file | `null` | `null` | `null` for a directory, or for a file that cannot be opened |
| `fs.write(path, text)` | `true`. Replaces what was there | makes the file | `false` | `false` if the path is a directory, or if [not all of it was stored](#what-a-write-promises) |
| `fs.append(path, text)` | `true` | makes the file | `false` | `false` if the path is a directory, or if [not all of it was stored](#what-a-write-promises) |
| `fs.rename(from, to)` | `true`. The file has the new name, in another directory if that says so | `false` | `false`, for either path | `false` if there is something at `to` already, if `from` is a directory, or if one path is on the card and the other in flash |
| `fs.remove(path)` | `true`, for a file or an empty directory | `false` | `false` | `false` for a directory with something in it |
| `fs.mkdir(path)` | `true`, also if the directory is there already | makes the directory | `false`: it makes one level and not the ones above | `false` if the path is a file |
| `fs.exists(path)` | `true` for a file or a directory | `false` | `false` | `true` for a file that [cannot be opened](#a-read-that-comes-up-short), and if an error keeps the card from telling |
| `fs.isDir(path)` | `true` | `false` | `false` | `false` for a file |
| `fs.list(dir)` | an array of bare names, directories included, in no particular order | `null` | `null` | `null` for a file |

- **Three mistakes throw a `TypeError`, in every call but `available()`:** a path that is not absolute (`"notes.txt"`, `"flash:notes.txt"`), one on storage that is not mounted, and one that [the filesystem would cut](#which-names-a-path-can-have). `write()`, `append()` and `rename()` with no second argument throw one too.
- **Putting something at a name that [another one is in the way of](#two-names-that-the-filesystem-takes-for-one)** throws a `TypeError` too, in `write()`, `append()`, `mkdir()` and `rename()`.
- **A path with a slash at its end is that of a folder.** `list()`, `isDir()`, `exists()`, `mkdir()` and `remove()` take `/focus/` for `/focus`. Where there is a file, or for a call that reads or writes one, nothing is at such a path and nothing can be put there: `fs.write("/focus/log/", text)` is `false`, and leaves the file `/focus/log` alone.
- **Names that end in `.upload-new` or `.upload-over` are the firmware's.** It gives them to [an upload that is not done](build-and-deploy.md#when-an-upload-is-cut-off), and removes or renames whatever has one when the board starts. So `write()`, `append()`, `rename()` and `mkdir()` throw a `TypeError` rather than put a file or a directory there, wherever it is, whether the letters are upper or lower case. A file that has such a name can be read, removed and renamed to another.
- **`text` is written as `String()` makes it**, so an object has to go through `JSON.stringify()`, and an `undefined` that is passed is written as the word. The file is UTF-8, and so is what `read()` expects.
- **Make the directory before the first write.** `fs.mkdir("/focus")` once, when the app starts, is enough, and does no harm when it is there. For `/focus/logs`, make `/focus` first.
- **`fs.rename()` replaces nothing**, so `fs.remove(to)` comes first if the old file may go. A file that is renamed to the name it has stays as it is, which is `true`. From the card to flash and back a file only goes with `fs.read()` and `fs.write()`.
- **There is no call for the date of a file, for reading part of one, or for copying or shortening one.** The only way to make a file smaller is to write it again.

### Which names a path can have

**A path with a control character in it throws a `TypeError`**, and so does one of more than 1024 bytes. That is anything below U+0020: a tab, a line break, a NUL. The filesystem would end the path there, or cut it, and say nothing. So `fs.write("/notes/a\tb", text)` would have written over `/notes/a`, and `fs.remove("/notes/\tb")` would have been about the folder. Nothing is looked at or changed before the error. The bytes are those of UTF-8, and `flash:` does not count. A path comes to have such a character when part of it was typed or read from somewhere, so take them out there: `name.replace(/[\x00-\x1f]/g, "")`. On the PC, [`tools/check-js-api.mjs`](../tools/check-js-api.mjs) fails on a string literal with one in the path of an `fs` call, of `sys.launch()` or of `sys.pin()`, such as `"/logs\today"`, where the `\t` is a tab, or `"/logs\12.txt"`, where the `\12` is a line break. It does not follow a path that is in a variable. A line that means it opts out with a `// check-js-api: control character on purpose` comment.

What the filesystem itself refuses throws nothing. The call returns what it returns for a path with nothing at it, and `write()`, `append()`, `mkdir()` and `rename()` return `false`:

- **A name has at most 255 characters**, where one beyond U+FFFF, such as most emoji, counts as two. It makes no difference how many bytes that is. Dots and spaces at the end of a name count, although they are not kept.
- **No name has one of `" * : < > ? |` or U+007F in it**, or half of a surrogate pair. Nor is there one that is only dots and spaces, so `.` and `..` lead nowhere.

And what it takes in its own way:

- **Upper and lower case are the same**, `É` and `é` or `Ж` and `ж` too, and a name keeps the case it was first written with. `ẞ` and `ß` are two names.
- **A `\` is a `/`**, several of them are one, and dots and spaces at the end of a name are dropped. So `/D//F.` is `/d/f`. A slash at the end of a path says that [a folder is meant](#what-each-call-gives-back).
- **`fs.list()` gives a short name for one of more than 255 bytes**, such as `EEEEEE~2` for 128 times `é`. The file can be reached by either.

`sys.launch()` and `sys.pin()` refuse a control character in the same way.

### Two names that the filesystem takes for one

The filesystem keeps a second, short name for every file and folder, and finds it by either. Two names with the same short name cannot be in one folder, and there are two ways to come by them:

- **A short name has no accents.** So `café.txt` and `cafe.txt` have the same, and so do `über.js` and `uber.js`, `é` and `è`, `ø` and `o`, or `ı` and `i`. This goes for a name of up to 8 characters, or up to 8, a dot and up to 3 more, with no space, no second dot and none of `+ , ; = [ ]` in it. In any other, such as `café-list.txt` or `café.html`, an accent makes a different file. So it does for `ñ`, and for a letter that is no ASCII letter with something added: `æ`, `ß`, Greek and Cyrillic. `š`, `ő` and others that Western European languages do without are two files as well.
- **A longer name gets one that is made up**, with a `~` and a number: `CAFE-L~1.TXT` for `cafe-list.txt`, `TASKS~1.JSO` for `tasks.json`. Nothing but the long name leads to such a file, unless it has more than 255 bytes and `fs.list()` gives the short one.

**A call is about the file that was named, or about none.** With `cafe.txt` in the folder there is nothing at `café.txt`: `exists()` is `false`, `read()` is `null`, and `remove()` removes nothing. Nor can there be, so `write()`, `append()` and `mkdir()` throw a `TypeError` that says so, and `rename()` does for its second path. `cafe.txt` stays as it is. What is below a folder that is called something else is not there either, and a `write()` to it is `false`. To give a file an accent, or take it away, rename it: `fs.rename("/cafe.txt", "/café.txt")` works.

An app that makes a name out of what a person typed should catch that error, or make names that cannot meet it: more than 8 characters in front of the dot, as in `` `note-${name}-list.txt` ``, or an extension of more than 3, such as `.json`. That does not help against somebody who types a `~1`, which only ever ends in the error and never in another file.

**A card that a PC wrote to can hold both.** A PC gives `café.txt` a short name with the accent, or one with a number. So it is not in the way of `cafe.txt`: an app that asks for that finds nothing, and can write it. With both on the card, their order in the folder decides, since the filesystem takes the first file that has the name by either of its two:

- **`café.txt` first**: each is what it is called, for every call.
- **`cafe.txt` first**: `café.txt` is not there for an app, although `fs.list()` has it, and a `write()` to it throws the `TypeError`. Nothing happens to the file, and it is there again once `cafe.txt` is removed or has another name.
- **`café.txt` first, but written by the board**, which gave it the short name of `cafe.txt`: then it is `cafe.txt` that is not there.

A new file goes where there is room in the folder, which can be before the old ones. So an app that writes `cafe.txt` beside a PC's `café.txt` can put that out of its own reach. And the layer tells the first case from the last by what the filesystem says of a file: if both have the same size and the same time, to 2 seconds, or are two folders made at the same time, `cafe.txt` is taken for the one that is not there. All of this ends when one of them is renamed on the PC.

**This costs a look through the folders.** For every part of a path that has the form of a short name, `/apps` and `it.js` but not `tasks.json`, the folder is read up to that entry, or to its end if there is none. A name of more than 8 characters, or with an extension of more than 3, costs no read of its folder. In milliseconds, for a file three folders down, `/a/b/c/n001.txt`, without that look and with it:

| | Card, 5 files | Card, 200 files | Flash, 5 files | Flash, 200 files |
|---|---|---|---|---|
| `fs.exists()`, the first file | 1.6 → 4.9 | 1.6 → 4.9 | 2.3 → 7.1 | 2.3 → 7.1 |
| `fs.exists()`, the last file | 1.6 → 5.1 | 5.2 → 15.6 | 2.3 → 7.3 | 3.4 → 12.8 |
| `fs.exists()`, no such file | 1.6 → 6.3 | 5.2 → 20.3 | 2.2 → 9.1 | 3.4 → 15.7 |
| `fs.exists()`, a last name that is no short one | 1.8 → 3.9 | 5.3 → 7.3 | 2.4 → 5.3 | 3.5 → 6.4 |

The other calls take about as much longer as `exists()` does, `rename()` for each of its paths. For a file in the root of the card or the flash it is well under a millisecond while there are few. An app with a handful of files does not feel it, and one that keeps hundreds in a folder is better off with longer names.

The filesystem goes to each of those folders from the root, so the look grows with the square of the depth. On a card, `fs.exists()` takes 26 ms for a path through 10 folders with such names, 440 ms through 50 and 1.7 s through 100, and 5 and 19 ms through 10 and 50 with longer names. The time is looked at before each part, so a path that would take longer than [a call has](#a-call-has-5-seconds) ends the app, as anything else that takes so long does.

### A read that comes up short

A card with an error can give the first part of a file and then no more. `fs.read()` returns `null` then, as it does for a file that cannot be opened, and never that part: half of a list is a list too, and an app would go on with it, and save it, as if it were all. `fs.size()` is no help there, since it is `null` too for a file that cannot be opened.

**`fs.exists(path)` is how to ask whether there is a file, readable or not.** It looks the name up without opening anything, and is `false` only if the filesystem says that there is nothing. If it cannot say, because the card gives an error while it is asked, the answer is `true`. So an app that writes defaults when it finds no file should ask that first, and save nothing when the read gave `null` and `exists()` is `true`, as [`tasks.jsx`](../app/src/tasks.jsx) does. A folder of that name is `true` as well, and nothing can be saved there either.

What no call can show is damage that the card does not report. If the folder itself reads as something else, without an error, the file is not in it, and `fs.exists()` is `false`.

### What a write promises

**`fs.write()` is not atomic.** What a reset or a power cut in the middle of it leaves depends on the size, and is never the front of the new text with the end of the old one behind it:

- **When the old text and the new one both fit into the first sector of the file** (4096 bytes in flash, 512 on a card), the new one goes over the old one. The file then has the old text, or the new one, or the new one with spaces behind it if it is the shorter, or cut to the old length if it is the longer. `JSON.parse()` does not mind the spaces. If the power goes in the very moment in which that sector is written, about 40 ms in flash, the text can also be damaged: cut short with characters behind it that make no sense, or with wrong characters in it.
- **Otherwise** the file is emptied first and then filled, so it is left empty or cut short.

An upload over serial [does it another way](build-and-deploy.md#when-an-upload-is-cut-off). `fs.append()` leaves what was there alone, and what it adds can be cut short. But the sector that the file ends in is written again with it, so in flash the same moment can damage up to 4095 bytes before it.

**`true` means that the filesystem took all of the text and closed the file without an error**, or, for a small `fs.write()`, that the file held just this text already, and then nothing is written. `false` can come from a full card or one that is no longer there, and then a part of the text may be in the file: after `fs.write()` what was there before may be gone, and after `fs.append()` it is still there, with whatever did fit behind it. So writing once more is right after `fs.write()`, and can leave half a line in front of the new one after `fs.append()`.

**Flash is much slower than a card, and nothing is drawn and no touch is read while a call runs.** These are medians on this board, in milliseconds, for a file with a short name in a folder of few:

| | Card | Flash | Sectors in flash |
|---|---|---|---|
| `fs.write()`, old and new text in the first sector | 7 | 78 | 2 |
| `fs.write()` of the text that is there already, in the first sector | 3 | 3 | 0 |
| `fs.write()` of 100 bytes to a new file | 17 | 214 | 5 |
| `fs.write()` of 5,000 bytes over 5,000 | 24 | 332 | 8 |
| `fs.write()` of 64 KB over 64 KB | 57 | 840 | 22 |
| `fs.append()` of 60 bytes | 8 | 76 | 2 |
| `fs.append()` of 60 bytes past the end of a sector | 9 | 200 | 5 |
| `fs.rename()` | 9 | 49 | 1 |
| `fs.remove()` of a small file | 11 | 132 | 3 |

A name that is longer than a short one [saves the read of its folder](#two-names-that-the-filesystem-takes-for-one), which is in these. The time in flash is that of its sectors. Whatever changes in one, all 4096 bytes are erased and written again, which takes 30 to 45 ms. The filesystem changes the sector with the text, the one with the directory entry and, when a file gets longer by a sector, shorter by one, or is new, both copies of its table of sectors. After every 16 sectors one takes twice as long, because wear levelling moves another. So in an app that may run without a card:

- **Keep state in one small file and write all of it with `fs.write()`.** Up to 4096 bytes that costs what an `fs.append()` does, and a file that is appended to grows, costs more each time it enters a new sector, and has to be emptied some day. `fs.append()` is for a log.
- **Leave the file there.** Removing it and making it again takes 350 ms in place of 80. There is no need to compare a text of that size with what is in the file first, since `fs.write()` does.
- **Do not write while something moves.** [Wait until a person has stopped changing the value](#doing-something-once-a-person-stops-changing-it), and write what is still waiting [when the app is left](#when-the-app-is-left). The handlers have 2 seconds for that, which is enough in flash for some twenty small writes, or for two files of 64 KB.

For a file that must survive a power cut, such as settings, keep two and write them one after the other. One of them is whole at any moment, and half an object does not parse. What this does not cover is a cut in the moment in which flash writes the sector with the names of the files, which can cost all the files of that directory:

```js
const FILES = ["/settings.bak", "/settings.json"];

const save = state => FILES.every(path => fs.write(path, JSON.stringify(state)));

function load() {
  for (const path of FILES) {
    try { const state = JSON.parse(fs.read(path)); if (state) return state; } catch (e) {}
  }
  return null;    // neither is there, or neither is whole
}
```

Use that for a text that [stays in the first sector](#what-a-write-promises), as settings do. A longer one is emptied first, so on a full filesystem one save can spoil the second copy and the next one the first.

### A file that is replaced as a whole

An `fs.write()` of more than a sector, or over more than a sector, empties the file before it fills it. So when the card is full, or gives an error, it can say `false` with the old text gone. A file that must not be lost that way is written beside the old one first, and then put in its place:

```js
// The text of a file that replaceFile() writes, or null.
function readWhole(path) {
  const beside = path + ".new";
  if (!fs.exists(path)) fs.rename(beside, path);   // a save that got as far as that
  const text = fs.read(path);
  if (text !== null) fs.remove(beside);            // one that did not
  return text;
}

// Puts the text beside the file first, and then in place of it. False leaves the old text, or
// the new one beside it for readWhole() to find.
function replaceFile(path, text) {
  const beside = path + ".new";
  // With no file at the path, the one beside it is the only copy there is.
  if (!fs.exists(path) && fs.exists(beside) && !fs.rename(beside, path)) return false;
  if (!fs.write(beside, text)) {
    fs.remove(beside);
    return false;
  }
  fs.remove(path);                                 // rename() replaces nothing
  return fs.rename(beside, path);
}
```

Read with `readWhole()` and save with `replaceFile()`, and after either has done its work there is one file. [`tasks.jsx`](../app/src/tasks.jsx) keeps its list like that. What an interruption leaves:

| What goes wrong | What is there then | What `readWhole()` gives at the next start |
|---|---|---|
| The new text cannot be written | the old file | the old text |
| The power goes while it is written | the old file, and a part of the new one beside it | the old text, and the part is removed |
| The old file cannot be removed, or the power goes before it is | the old file, and the whole new one beside it | the old text, and the new one is removed |
| The rename fails, or the power goes before it | only the whole new file, beside the path | the new text, which gets its name |
| The power goes while the first text of all is written | only a part of it, beside the path | that part |

- **For the last row the text has to show whether it is whole**, as JSON does when it is an object or an array: a part of one does not parse.
- **A `null` from `readWhole()` can mean that there is a text and it could not be read**, or not be given its name. So look with `fs.exists()` [before you save anything over it](#a-read-that-comes-up-short), for the path and for the one beside it.
- **The filesystem needs room for both texts at once.**
- **It costs more than a plain write**, since a file is made and another removed each time. For 100 bytes that is about 0.4 seconds in flash in place of 80 ms, and 30 to 60 ms on a card in place of 6 to 9. For 5,000 bytes, which a plain write empties the file for as well, it is 390 to 470 ms in flash in place of 330 to 360, and about 35 on a card in place of 22. That is also why the app keeps the text it saved last and does not save the same one again, and why it [saves once a person stops changing the list](#doing-something-once-a-person-stops-changing-it) and not for each tap.

### A log that stays small

A file that only ever grows with `fs.append()` ends badly: from 256 KB on `fs.read()` throws, and long before that reading it at the start is what the app spends its time on. Two files keep it bounded. Lines go to one until it is full. Then it becomes the old one, in place of the one before, and a new one is begun:

```js
const LOG = "/log.txt", OLD = "/log.old.txt", MAX = 16 * 1024;

function log(line) {
  if (fs.size(LOG) >= MAX) {
    fs.remove(OLD);
    if (!fs.rename(LOG, OLD)) return false;
  }
  return fs.append(LOG, line + "\n");
}

const history = () => [OLD, LOG].flatMap(path => (fs.read(path) || "").split("\n").filter(line => line));
```

Once there has been as much, the last 16 KB are always there, and never more than twice that and a line for each file. Nothing is read or copied to get there. `MAX` can be larger as long as it stays a line below the 256 KB that `fs.read()` takes.

A power cut can leave half a line at the end, which the next one then continues, so whatever reads the lines has to put up with one that makes no sense. One while the files change places can cost the older lines. And `history()` throws for a file that an app let grow over 256 KB in the past, so such an app looks at `fs.size()` first and removes it.

## fetch — HTTP

`fetch(url)` returns a `Promise` resolving to `{ status, ok, body }`, where `body` is the raw text. It rejects on transport failure, or if there is no memory for the answer, and throws immediately if there is no connection or another request is already in flight (one at a time). "One at a time" spans app switches: an abandoned request keeps the radio until it times out, so the first `fetch()` of a freshly launched app can throw "the previous fetch is still finishing" and is worth retrying a second later. A URL of more than 511 bytes, or with a control character (below U+0020) in it, throws a `TypeError` that says so, and nothing is requested: the request would be for something else, or have another header in it after a line break. Everything else in a URL is sent as it is, so a space or an `é` in it has to go through `encodeURIComponent()`. HTTPS works, without certificate validation. Bodies are capped at 128 KB.

That is all there is: `fetch()` takes only the URL, every request is a `GET`, and headers can be neither sent nor read.

The request runs on a worker task, so a slow response never freezes rendering or touch, and your callback still arrives on the normal task like every other callback.

```js
async function refresh() {
  try {
    const res = await fetch("https://api.example.com/thing");
    if (res.ok) label.set({ text: JSON.parse(res.body).value });
  } catch (e) {
    label.set({ text: "offline" });
  }
}
```

Without the `try`, a failed request is [a rejection that nothing handles](#an-error-that-nothing-catches): serial has `Error: request failed`, and the label stays as it was.

## wifi

**The board joins the saved network at every boot, whatever app runs.** The firmware does that and not the script, and keeps the board joined from then on. So an app that never mentions the network still runs on a connected board: the radio draws power, [`sys.battery()`](#sys) is `null` most of the time, and the board [asks for the time](#what-time-it-is) every 3 hours. No script can keep it from joining, short of `wifi.forget()`, which also forgets the password. What does depend on the app is the [Wi-Fi button](#apps-and-getting-back), which is offered only to one that has asked about the network.

- `wifi.status()` → `{ connected, ssid, ip, rssi, saved, error, attempts }`. `error` says why the board is not connected, once an attempt to join has failed, and `attempts` counts those since it last was, or since it was given a network. Deliberately never returns the password.
- `wifi.save(ssid, password)` stores the credentials in NVS and connects. They survive reboots and reflashes, and the board rejoins on its own afterwards, including after a router restart. Returns `true` once both are stored, or `false` if NVS could not store them. Then the board joins nothing new, and the network that was saved before stays saved (with the new password, if NVS fails once more as the old one is put back). An `ssid` of more than 32 bytes or a `password` of more than 64 throws a `TypeError` that names the limit, because the radio takes no longer ones. The bytes are those of UTF-8.
- `wifi.connect()` retries with what's stored; `wifi.forget()` clears it, leaves the network and returns `true`. Nothing is tried after that, so `error` in `wifi.status()` is empty and `attempts` is 0. It returns `false` if NVS could not clear it: the board would join that network again at the next boot, so it stays on it now as well.
- `wifi.scan(fn)` — starts an async scan and returns `true`; `fn(nets)` is called once with `[{ ssid, rssi, open }, ...]` or `null` if the scan failed. Returns `false` (and never calls `fn`) if a scan is already running. The UI keeps rendering during the scan.

Credentials are write-only by design: a script can set them but no API hands them back, so a script from a card can't read your network password off the device.

## sys

- `sys.heap()` → `{ internal, psram, internalLargest, psramLargest, internalMin, psramMin }`, in bytes, for the two memories of the chip: the 8 MB of PSRAM, where a script and all it makes live, and the internal RAM that Wi-Fi and the display need. `internal` and `psram` are what is free now. The two `Largest` are the longest piece in one, which is what a single string or buffer has to fit into: far below the free total means that the memory is in fragments. The two `Min` are the least that was ever free since the board started, whichever app that was, so they only fall; they show how close it came to running out. All of them count everything on the board, so they move with Wi-Fi, with a request that is under way and with garbage the engine has not collected, and none of them is a way to [look for a leak](#looking-for-a-leak). A call goes over every piece of memory there is to find the two `Largest`: it took 0.2 ms in a small app and 4 ms with 6,000 buffers of about 1 KB, so once a second is nothing, and a loop is no place for it
- `sys.gc()` → collects the script's garbage, and returns `{ bytes, objects, blocks }` of what is left: [what they count](#looking-for-a-leak). It may be called anywhere, a handler or a timer included, and frees nothing that anything still refers to. Everything stands still while it runs, which was 5 ms for an app with next to nothing in it and 130 ms for one with 10,000 objects more, so keep it out of what runs often. An app does not need this call to have room: [the engine collects by itself](#when-the-engine-collects)
- `sys.battery()` → volts, or `null` when the ADC is unavailable (GPIO12 is ADC2, which the WiFi driver arbitrates; also `null`-prone while the radio is busy). On this board the radio is on in every app, whether that app uses it or not, and with a network saved the board also [joins it at every boot](#wifi). So an app that never mentions the network has to expect `null` as well
- `sys.uptime()` → milliseconds since boot, as a whole number that only goes up. It does not wrap: it is a 64-bit count underneath, exact as a JavaScript number for longer than any board will last. This is the clock to measure with, because nothing sets it while the app runs. Store when something ends and work out what is left each time, rather than counting timer ticks, since a late tick then costs a late repaint and not lost time: `const endAt = sys.uptime() + length`, then `endAt - sys.uptime()`. It restarts from zero at every reboot, so a value saved to storage means nothing to the next boot
- `sys.time()` → milliseconds since 1970, the same as `Date.now()`, or `null` while the board does not know the time: [what time it is](#what-time-it-is)
- `sys.timezone(tz)` → sets the zone that `Date` takes for local time, stores it in NVS and returns `true`, or `false` with nothing changed if it could not be stored. `null` clears it. With no argument, reads it: the string, or `null` for none, which is UTC. [Local time](#local-time) says what `tz` looks like
- `sys.utcOffset(tz, ms)` → how many minutes the zone `tz` is ahead of UTC at the moment `ms`, summer time included: `120` for Berlin in July, `-300` for New York in January. It is for [another place's time](#another-places-time), and changes and stores nothing. `tz` is a string as for `sys.timezone()`, or `null` for UTC, and `ms` a number as `sys.time()` gives it; anything else throws a `TypeError`, a `null` for `ms` among it. The sign is the other way round from `Date`'s `getTimezoneOffset()`
- `sys.fps()` → panel flushes over the last 1 s window (host-measured)
- `sys.backlight()` → the level in force, 0–100: the last one set, after clamping and truncating, so `sys.backlight(sys.backlight())` changes nothing. The firmware remembers it, because the hardware cannot be asked. **Every script starts at the board's own level, which is 80 on this one** (`cfg.backlight` in the board sketch), however it was started and whatever the last script set: a launch, a reload of the same script, the corner button, a long-press of BOOT, a push over serial, or a fallback after a script that failed. So an app that dims the panel has nothing to put back when it is left, and an app that wants another level sets it when it starts
- `sys.backlight(pct)` → sets the level by PWM, clamped 0–100. `0` is the dimmest level and not off: this board never drives the backlight below 12/255, about 5%, so that the picture stays faintly there. That is still easy to take for a crashed board in a lit room. `pct` must genuinely be a number, and everything else throws a `TypeError` rather than being converted, including `null`, `undefined`, `NaN`, booleans, objects and strings (`sys.backlight("80")` throws; convert it yourself). That is stricter than the rest of the API on purpose. JavaScript sends `null`, `false` and `""` to `0`, and a script that dimmed the panel that far by accident would get no error and no clue, as `sys.backlight(cfg.brightness)` would against a config with `"brightness": null`. An `undefined` that is passed throws too: only a call with no argument at all reads. Asking for `0` deliberately works, it just has to be `0`. `Infinity` clamps to 100, and a fraction truncates, so `62.7` is 62.
- `sys.info()` → `{ model, rev, cores, mhz, flashMB, psramMB, lvgl, quickjs, lvglFree, commit, built }`. `lvglFree` is the free bytes of [the memory that all widgets share](#how-many-widgets-fit), as of this call. Counting them goes over every widget there is, so read it now and then rather than in a loop. `commit` is the git commit that the firmware was built from, as in `"6c47126"`, with `-dirty` after it if its source had changes that are in no commit. `built` is when that was, in UTC: `"2026-12-30T21:06:05Z"`. Both are for a person or a bug report, and both are `null` in a firmware that was [not built with `flash.ps1`](build-and-deploy.md#which-build-a-board-runs), so ask for the function itself to see whether this firmware has it: `typeof sys.gc === "function"`
- `sys.launch(path)` → asks the firmware to run a different script. It returns immediately and your app keeps running until the current call finishes; the switch happens after that. It cannot be synchronous, because tearing down the VM mid-call would free the function that is executing. Paths are limited to 127 bytes and a longer one throws a `RangeError` that names the limit, rather than being truncated into a request for some other file. One with [a control character](#which-names-a-path-can-have) in it throws a `TypeError`, for the same reason.
- `sys.onExit(fn)` → calls `fn` when the app is left, so that it can write what it has not written yet. Returns a function that takes `fn` back. [When the app is left](#when-the-app-is-left) has the rules
- `sys.pin(path)` → makes that script the one the board boots into, instead of the launcher. Stored in NVS, so it survives reboots and reflashes. Returns `true` on success, or `false` with the pin as it was for a path of more than 127 bytes or if NVS could not store it; throws on a relative path, and on one with [a control character](#which-names-a-path-can-have) in it. It does not switch apps: pair it with `sys.launch(path)` if you want both. Any existing pin is replaced without warning, and the path is not checked for existence or against the launcher, so pinning is as permissive as the caller.
- `sys.unpin()` → clears the pin; the launcher is the boot script again. Returns `true`, or `false` with the pin as it was if NVS could not clear it.
- `sys.pinned()` → the pinned path, or `null`. The path is whatever was pinned, which may name a script that has since been deleted.

### Looking for a leak

Free memory cannot tell a leak from garbage. QuickJS frees most things the moment nothing refers to them, but things that refer to each other, as a timer's handle and the function that stops it do, wait for a collection, and [the engine makes one only now and then](#when-the-engine-collects). So `sys.heap().psram` falls and rises by tens of kilobytes in an app that leaks nothing, and by megabytes in one that goes through large texts. Compare two calls of `sys.gc()` instead, with the thing that you suspect done many times in between:

```js
function leakCheck(change, rounds = 20) {
  let n = 0, before;
  const t = lv.timer(50, () => {
    if (n < 2) before = sys.gc();   // again after the first round, which also makes what stays for good
    if (n++ <= rounds) { change(); return; }
    t.stop();
    const after = sys.gc();
    const left = Object.keys(after).map(k => `${after[k] - before[k]} ${k}`);
    console.log(`after ${rounds} rounds: ${left.join(", ")}`);
  });
}

leakCheck(() => { showDetails(); showHome(); });
```

An app that keeps nothing prints `after 20 rounds: 0 bytes, 0 objects, 0 blocks`, or a few that do not grow with `rounds`. A leak grows with it: 40 objects after 20 rounds are two for each. The rounds are 50 ms apart so that promises, the renders of the [component runtime](ui-runtime.md) and other timers get their turn, and `change` has to end where it began. Keep anything else that the app does by itself still meanwhile, a poll or a clock for instance.

What the three do and do not count:

| | Counts | Leaves out |
|---|---|---|
| `objects` | Every object, array, function and handle there is, the engine's own included | Strings and numbers |
| `bytes` | What those take, with their strings and the app's code, as the engine works it out | What is inside a `Map`, a `Set` or a promise, unless it is an object, and a string that only a variable of the running function holds |
| `blocks` | Every piece of memory that the engine holds, with nothing left out | How large they are |

All three are the script's own. A widget is LVGL's, so one that is never deleted shows only through the handlers it was given. Read `sys.info().lvglFree` before and after for those: it falls by what the widgets left behind take. What Wi-Fi, a request or a file has open is in none of them, and that is what `sys.heap()` is for.

### When the engine collects

The engine looks whether to collect each time a script makes an object, an array or a function, and does so in either of two cases:

- The small pieces of memory in use, up to 512 bytes each, have grown by half since the last collection.
- Half of the PSRAM that was free after the last collection is used up, by whatever it was. Texts, buffers and long arrays count here.

So once garbage has half of the room, the next object that is made gets it back. Pieces of one size, each dropped with an object of its own, do not run out of memory as long as one of them needs less than half of what the app leaves free, and fits there in one piece. What can still fail is a single text or buffer that needs more than half of the room while garbage has the rest, or one that a script makes after it dropped much and before it made any object. That throws `InternalError: out of memory` as ever, and the engine collects as it makes the error, so a script that catches it can try again.

### What time it is

`sys.time()` says, in milliseconds since 1970, and is `null` for as long as the board does not know. Nothing keeps the time while the board is off, so it does not know when the power comes. It asks a time server once it has joined a network, and from the answer on `Date` is right as well:

```js
const clock = lv.label(lv.screen(), { align: "center", font: 40, text: "--:--" });
const two = n => String(n).padStart(2, "0");

function show() {
  const ms = sys.time();
  if (ms === null) return;      // nobody knows yet
  const now = new Date(ms);
  clock.set({ text: `${two(now.getHours())}:${two(now.getMinutes())}` });
}
show();
lv.timer(1000, show);
```

- **An app has nothing to do for it.** The firmware joins the saved network when the board starts, whatever app that is, and asks the server then: no `fetch()` is needed, and none makes it faster. The answer comes a few seconds after the board has joined. There is no event for it, so look again now and then, as above.
- **It may never come**, on a board without a network or on one that lets nothing out to a time server, so an app needs something to show for `null`. `sys.time()` does not count as [asking about the network](#apps-and-getting-back), and brings up no Wi-Fi button. An app that is no use without the time calls `wifi.status()` too, which does.
- **`Date` does not say whether it is right.** Before the answer it counts from 1 January 1970, 00:00, starting when the board got its power, and then it jumps by decades in the middle of a running app. So take the time from `sys.time()` where it matters, and store no date while that is `null`. A record that is written anyway can have a number instead, to keep the order.
- **To measure how long something takes, or when it is due, use [`sys.uptime()`](#sys)**, always. Nothing sets that one, while two readings of `Date` can be 56 years apart or, after a later answer has put the clock right, a little less than nothing. The firmware's own timers do not go by `Date` either.
- **It lasts until the power goes.** Another app has it from the start, and so has one that starts after a reset by the USB port or a crash, or once the network is gone. The board asks again every 3 hours while it is connected, because its clock drifts, and each time it joins.

The server is `time.google.com`, or [what the board sketch says](portability.md#the-time-server), which can also be none. A script cannot change it. The board asks once within 5 seconds of joining, again after 15 seconds and then ever less often until there is an answer, and every 3 hours after one. The question has nothing about the board or the app in it, though the server sees the address it comes from, as any server does. The answer is not authenticated, so do not rest anything on it that somebody on the same network must not be able to change. On firmware older than this there is no `sys.time`, and `Date` always counts from 1970: `sys.time ? sys.time() : null` works on both.

#### Local time

Local time is UTC until somebody sets a zone, so `getHours()` is `getUTCHours()`. The zone belongs to the board and not to the app: one call is enough, every app has it from then on, and it survives reboots and reflashes. The network does not tell, so a person has to be asked.

```js
sys.timezone("CET-1CEST,M3.5.0,M10.5.0/3");   // most of Europe
sys.timezone("EST5EDT,M3.2.0,M11.1.0");       // New York
sys.timezone("IST-5:30");                     // India, which has no summer time
sys.timezone(null);                           // none, so UTC
```

**It is a setting, and not a way to read another zone's time.** Every change is written to flash, which wears out, and one to a longer string than before also loses a few dozen bytes of memory until the next reset. An app that switches back and forth once a second does both all day: use [`sys.utcOffset()`](#another-places-time) for that. Setting the zone that is already set writes nothing.

It takes effect at once, in `getHours()` and the other local methods, in `toString()`, and in `new Date(2026, 0, 15, 9)`. `Date.now()`, `sys.time()` and `toISOString()` have no zone and stay as they are. A `Date` made from local fields can be an hour off within a few hours of a change to or from summer time, because the engine takes the offset of a slightly different moment. The other direction, from a moment to its local time, is right to the minute.

The string is a POSIX time zone, since the board has no list of cities and `"Europe/Berlin"` throws a `TypeError`. It is a name of 3 to 10 letters, and what to **add to local time to get UTC**, so places east of Greenwich have a minus. With summer time, the name of that follows, its own offset if it is not one hour ahead, and when it starts and ends: `M3.5.0` is month 3, week 5 (the last), day 0 (Sunday), at 02:00 or the time after a `/`, which may be before that day (`/-1` is 23:00 on the day before) or up to 167 hours into it. A name with digits in it goes between `<` and `>`, as in `"<+0545>-5:45"`. Both dates are needed with a second name, and other forms of them (`J60`) are refused, as is anything longer than 63 characters. There is no `Intl`.

#### Another place's time

`Date` knows one local time, the board's. For a second city, ask how far its zone is from UTC at that moment, move the time by that much, and read the result with the UTC methods:

```js
const NEW_YORK = "EST5EDT,M3.2.0,M11.1.0";
const there = lv.label(lv.screen(), { align: "center", font: 28, text: "--:--" });
const two = n => String(n).padStart(2, "0");

lv.timer(1000, () => {
  const ms = sys.time();
  if (ms === null) return;
  const d = new Date(ms + sys.utcOffset(NEW_YORK, ms) * 60000);
  there.set({ text: `${two(d.getUTCHours())}:${two(d.getUTCMinutes())}` });
});
```

Such a `Date` is only for reading the hour, the day and so on from: the moment that it stands for is another one, so do not store it or compare it with anything. Ask again for each time that is shown, since the answer changes with summer time. Firmware that has `sys.timezone` may still lack this one, so look for `sys.utcOffset` itself.

## Apps and getting back

The board boots `/app.js`, the launcher, which lists `/apps/*.js`. Any script can hand over with `sys.launch("/apps/other.js")`.

You never have to provide a way back. The firmware draws a button on LVGL's top layer, above whatever your app draws and outside the widget tree it can delete, and a long-press of BOOT does the same thing in hardware. It sits in the bottom-right corner, so leave that corner clear if you're placing something full-width along the bottom.

That corner holds at most one control, and the firmware picks it:

- **home** — back to the launcher, on a board with no pin
- **back** — to the pinned app, when a pin is set and you are somewhere else. It goes to the pin rather than to wherever you came from, so on a pinned board an app you opened *from* the launcher offers a back arrow that lands on the pinned app instead of returning you to the launcher
- **Wi-Fi** — to `/apps/wifi.js`, when your app has asked about the network and cannot get one
- nothing at all, when you are already where the button would take you

You never opt into the Wi-Fi one: calling `fetch()` or `wifi.status()` is what tells the firmware your app cares about the network, and an app that never mentions the network never shows it. That is about the button only: the board [joins the saved network](#wifi) for every app. It appears when nothing is set up, when the saved password is being rejected, and when the saved network has been missing for about a minute — the three cases where someone has to go and fix something.

It stays hidden for failures that retrying can still resolve: a dropped link, a router mid-reboot, the first few attempts at anything. Those are yours to report, and "offline" is the honest thing to say — you can tell them apart with `wifi.status().error` and `.attempts`, which counts up to 255 and holds there.

## An error that nothing catches

An error in an event handler, a timer or any other callback is printed over serial with its message and its stack, and the app goes on. So is a promise that is rejected and that nothing handles, which is what becomes of a `throw` in an `async` function that is called without `await` or `.catch()`:

```
[js] ERROR: a promise was rejected and nothing handled it: Error: no such file
    at load (/apps/notes.js:12:25)
```

- **It is said at the end of the pass of the main loop in which the promise was rejected**, once all promise work that was ready has run. So a handler may come a few `await`s later, or from another timer of the same pass, and nothing is said. One that comes in a later pass still gets the error, but the line is out by then and is not taken back. Attach the handler before you wait for anything that takes time.
- **`.then(fn)` and `.finally(fn)` handle nothing.** They return a promise that is rejected in turn, and that one is reported. `await` inside `try`, a `.catch()`, and `Promise.allSettled()` do handle it, and so does `Promise.race()` for the ones that lose.
- **At most five are said with their reason each time**, and then how many more there were: `[js] rejected promises that nothing handled and that are not listed: 35`. That number can be too low if the app handles promises of an earlier pass in the same pass. It is too high only if a reason's `toString()` handles a promise that was counted, by one for each.
- **The reason is turned into text as `String()` does**, so its `toString()` runs, and has [the time of a call](#a-call-has-5-seconds) together with those of the others. What has no text, such as `Object.create(null)`, is `(unprintable)`, as in [`console.log()`](#console). A reason that is no `Error` has no stack, and neither has the one that `fetch()` gives, so nothing then says where it was.
- **When the app is left**, what is still waiting is said after the [exit handlers](#when-the-app-is-left), and so is what those reject. No promise work runs any more by then, so a handler that would have come after an `await` does not count.

Firmware older than this prints nothing for a rejected promise.

## A call has 5 seconds

One task runs your script and does everything else as well: drawing, touch, the corner button, BOOT and the serial port. So each call into the script has 5 seconds, and a script that is still running after them is ended. Otherwise a `while (true)` would leave a board that only flashing it again, or taking the card out, can bring back.

**A call** is the evaluation of the file, one event handler, one timer callback, one answer from `wifi.scan()`, or one turn of the promise queue, each with everything it calls. The queue runs until it is empty and nothing is drawn before, so all promise work that is ready counts together, along with all that it leads to: a chain that always adds one more step is ended after 5 seconds, however short the steps are. Each has its own 5 seconds, so an app may be busy for as long as it likes in shorter calls. The apps in this repo stay far below it: the slowest call in one takes about 0.7 seconds, and starting one 0.25 to 0.35. If one of yours comes near it, the screen has stood still for seconds, and the work belongs in [pieces](#long-work-a-piece-at-a-time).

What happens then:

- **The call ends with an error that script cannot catch**, `finally` included. Serial has `[js] ERROR: InternalError: interrupted` with the place it was at, followed by `[js] ERROR: the script did not return for 5000 ms and was ended`. The first is missing when the time ran out between two promises. When a promise took the error for its own, it comes as [a rejection that nothing handled](#an-error-that-nothing-catches), when the app is replaced. If it ran out while a native function was at work, the first can be `RangeError: Maximum call stack size exceeded` instead, from the next function the script calls: a script can catch that one, but it can call nothing more.
- **The app is over.** It was cut off in the middle of something, and would most likely hang again, so no handler, timer or promise of it runs any more, and a `sys.launch()` it had asked for is dropped. Its [exit handlers](#when-the-app-is-left) do run, with 2 seconds of their own, unless it was the evaluation that hung. They find the state the call left behind, as they do after a handler that threw.
- **The launcher comes up**, with a red bar at the top for 10 seconds that names the app. If the script that hung is the launcher, it is the screen built into the firmware. Neither goes back to the app by itself. If somebody asked for another app meanwhile, with the corner button for instance, that one comes instead.
- **A pin stays**, and a board pinned to an app that hangs lands on the launcher after every boot, with the back arrow in the corner to try the app once more. A long-press on its row there [releases the pin](#reaching-a-pinned-board-and-what-the-launcher-does-there).

A line typed over serial has 5 seconds too, but only the line is stopped and the app goes on. The error is then `the line did not return for 5000 ms and was stopped`.

**The time is looked at after every 10,000 calls or turns of a loop**, and after as many steps of a regular expression, which is some 25 ms of a plain loop. It is also looked at before a native function that can take long begins: `console.log()`, every `fs` call with a path, whatever is done to a widget, `lv.timer()`, everything in `wifi`, `fetch()`, and every `sys` call but those that only read or work out a number, such as `sys.uptime()`. For the engine's own, such as `JSON.parse()`, it is looked at whenever one needs a larger piece of memory. A native function that has begun is finished, so a call can take 5 seconds and one of those, and a quarter of a second more if it throws an error at the end of them, for the text of that. What is left are loops over a native function that is slow and is none of these, such as `indexOf()` in a very long text, which can go on until their 10,000 are full.

**A native function that does not come back for 30 seconds, and that nothing can end, restarts the board.** In practice that is arithmetic with enormous numbers, such as `3n ** 600000n`. One that takes long only because there is much to do is no such case: an `fs.write()` to flash takes some 9 seconds for each megabyte, and does not restart the board however long the text is. After a restart like that the board treats the script as [one that crashed it](runtime-architecture.md#a-native-function-that-hangs): a pinned app and the launcher are left out for that one boot.

A call that comes back by itself after more than 5 seconds is not held against the app, unless the time was looked at before it did.

**The text of an error is part of the call that threw it.** An error that nothing catches is printed with its text and its stack, and both can be functions of yours, a `toString()` or a getter. They have what is left of the 5 seconds, and at least a quarter of a second, so that an error thrown at the very end still says what it is. One whose text never comes is `(unprintable)`, and the script is ended as above. The quarter of a second also comes on top of the 2 seconds of the [exit handlers](#when-the-app-is-left), for one that throws at the end of them.

**Running out of memory is not a hang.** It throws, and a promise takes the error for itself: whatever waits for it never goes on, and the app stays as it is. Serial then has `[js] the script ran out of memory, and a promise or a catch has the error`, once for the call it happened in, and if nothing handles that promise, [the line about it](#an-error-that-nothing-catches) as well. A chain of promises in which each step returns the next one keeps every step, about 730 bytes each, so it can come to that before its 5 seconds are over.

A long-press of BOOT is noticed while a script is busy, also if the button is up again by the time the call returns. It does not cut the call short, which may be in the middle of a save. The launcher opens once it is over.

On firmware older than this nothing ends a script.

## When the app is left

`sys.onExit(fn)` registers a function to call when another script is about to take over, or the same one is about to start again. It is there for state that is in memory and belongs on the card, such as [a save that a timer is still putting off](#doing-something-once-a-person-stops-changing-it). An `fn` that is not a function throws a `TypeError`. Firmware older than this has no `sys.onExit`, so an app that has to run there too tests for it: `if (sys.onExit) sys.onExit(save);`.

| The app is left by | Handlers run |
|---|---|
| `sys.launch()`, from anywhere in the app | yes, once the code that called it has returned, along with every other handler and promise that was due in that pass |
| the corner button, whichever of home, back and Wi-Fi it is | yes |
| a long-press of BOOT | yes |
| `home` or `reload` over serial | yes |
| a push over serial (`app-end`), of this app or of another | yes, after the new file has been written. Not if it could not be |
| any of these with a path that turns out not to exist | yes. The launcher starts instead |
| the firmware, because [a call took more than 5 seconds](#a-call-has-5-seconds) | yes, unless it was the first evaluation |
| the script throwing, or being ended, while it is first evaluated | no: the handlers it had registered are dropped. No person has touched anything by then, and a script that throws before it has read its settings must not write its defaults over them. A `sys.launch()` it made is dropped as well |
| a reset, a crash of the firmware, flashing, or the power going | no, and nothing can. A change that must survive those has to be written when it is made |

An ordinary error in a handler or a timer, or a promise that is rejected, does not end an app, and `pin`, `unpin`, `sys.pin()` and `sys.unpin()` do not leave it, so none of those runs anything.

- **Several can be registered**, and each is called once, without arguments, the newest first. So what was set up last is wound up first, and the [component runtime](ui-runtime.md#leaving-the-app), which registers its own before the app starts, comes after all of the app's. The same function registered twice is called twice.
- **The function that `sys.onExit()` returns takes that one registration back.** Calling it again, or once the handler has run, does nothing. A handler may use it on one that has yet to run.
- **Everything is still there while they run.** Every `lv`, `fs` and `sys` call works, and the widgets and their values can be read. Nothing is drawn any more. What a handler makes is taken down with the rest: a widget is deleted and a timer never fires.
- **Only what is done by the time the handler returns counts.** There is no later turn of the loop for this script, so a promise that is returned is not waited for, an `async` function runs as far as its first `await`, and a `.then()` is not called. A `fetch()` can be started, but the answer reaches nobody, the request may be cut off by a reset like any other, and it keeps the next app from [fetching](#fetch--http) until it has finished. So write a file.
- **It cannot be used to stay.** Which script comes next has been decided. A `sys.launch()` in a handler does nothing but print a line over serial, and there is nothing to return that would keep the app.
- **A handler that throws is reported over serial** like any callback, and the others still run. So is [a promise that is rejected](#an-error-that-nothing-catches) in one.
- **All of them together have 2 seconds**, in which the screen stands still. Script that is running after that is ended with an error it cannot catch, the handlers that were left are not called, and a line over serial says so. That is what keeps a handler that never returns from making the app impossible to leave. The time is [looked at after every 10,000 calls or turns of a loop](#a-call-has-5-seconds) and between two handlers. A handler that spends it in native calls, such as a few dozen `fs.write()` to a slow card, has 5 seconds instead, so that a save can be finished, and then the handlers after it are not called.
- **One that is registered by a handler** runs next, in what is left of the time.

## Pinning one app

A pin does two separate things, and it is worth reading them as two, because only the first is a lock of any kind:

1. **It changes what boots.** The board runs that script instead of the launcher.
2. **It changes what the firmware draws over a running app.** While the pinned app is what's running, the corner is empty, so nothing on screen refers to a launcher that is not part of the product. That corner is yours again, and a pinned app should provide whatever navigation it needs itself.

What a pin is *not* is a restriction on which apps can run. The launcher is still there, still reachable, and still switches apps. So "appliance" describes the boot path and the clean corner, not a kiosk that has been locked down: there is no mode in this firmware where only one script can execute.

The two things the firmware still draws over a pinned app are the ones a pinned board would otherwise have no answer for. If your pinned app wants a network it cannot get (none configured, a rejected password, a network that has gone away) the Wi-Fi button appears; tapping it opens the setup app, and from there the corner shows a back arrow to your app. Both are gone again as soon as the pinned app is what's running and has a network.

### Reaching a pinned board, and what the launcher does there

A long-press of BOOT (≥ 700 ms) always opens the launcher, whatever is pinned. It is the only route in on a pinned board, since the corner draws nothing, and it is deliberately not advertised on screen: discovering it means reading this page, the board's README, or the source.

Once you are in the launcher, both gestures on an app row stay live, and they do different things:

| Gesture on a row | Effect | Pin afterwards |
|---|---|---|
| Tap | runs that app now | unchanged |
| Long-press an unpinned row | **repins to that app**, silently replacing the previous pin | the row you held |
| Long-press the highlighted row | releases the pin | none |

Two consequences of that middle row are easy to meet by accident. Repinning is a plain overwrite with no confirmation: the old pin is discarded, the highlight and the `pinned:` label move, and nothing asks. And a tap does not repin, so an app you open this way is running on a board whose pin points elsewhere, which is the one case where the corner shows a back arrow that does not go back: it goes to the pinned app, per [the corner rules above](#apps-and-getting-back). Getting to the launcher from there is another BOOT long-press.

Over serial, `pin [path]` and `unpin` do the same thing, with one difference worth knowing: both want a path from the root, but `pin` refuses to pin the launcher itself, while `sys.pin()` from a script does not check. Pinning `/app.js` would leave every app showing a back arrow to the launcher rather than a home icon, which works but reads oddly.

A pin that names a missing or broken script costs you the appliance behaviour, not the board: the load fails, and the firmware falls back to the launcher exactly as it does for any other app. So does one that [hangs](#a-call-has-5-seconds), at the start or later, and one that [crashes the board](runtime-architecture.md#a-script-that-crashes-the-board), on the boot that follows. The pin is kept in every case, and the next restart tries the app again. A pin that no `/apps` row accounts for still gets a row of its own there, marked `(missing)` when the file is genuinely gone, because a pin you cannot see is a pin you cannot release without a serial cable.

A multi-screen app can rebuild the screen from inside a click handler. That deletes the button whose handler is running, which is safe:

```js
button.on("click", () => { lv.screen().clean(); showOtherScreen(); });
```

## console

- `console.log(...args)` / `console.error(...args)` → USB serial, space-separated.

Each argument is printed as `String()` makes it, so an object is `[object Object]` unless it has a `toString()` of its own, and a `Symbol` is `Symbol(name)`. What has no text, such as `Object.create(null)`, or whose `toString()` throws, is `(unprintable)`, and the other arguments are printed beside it. What it threw is dropped: a line for the person at the serial port does not stop an app. All arguments are turned into text before anything is printed. So a line that a `toString()` prints itself comes first, and a call in which [the time runs out](#a-call-has-5-seconds) prints nothing and ends like any other.

**An argument is printed up to the first NUL in it**, and the arguments behind it follow as usual: `console.log("a\0b", "c")` prints `a c`. Everything else is sent as it is, so a text with a line break in it is two lines to whatever reads the port. `JSON.stringify(text)` shows all of it on one.

## Ownership and GC rules (why scripts can't crash the firmware)

This is the correctness core of the binding layer; the invariants, in script-author terms:

- Every callback you pass to `.on()` or `lv.timer()` is retained by the C side (`JS_DupValue`) and released exactly once. Event callbacks are released by an `LV_EVENT_DELETE` hook on their widget, timer callbacks along with the timer's handle, once the timer is no longer running and the script has let go of the handle. A one-shot whose handle nobody kept lets go of its callback as soon as that has run.
- A script that makes too much, or puts widgets too deep inside one another, gets a `RangeError` [before LVGL has too little memory or stack left to draw](#how-many-widgets-fit).
- A callback that throws is reported over serial (message + stack) and the app keeps running, and so is [a promise that is rejected and that nothing handles](#an-error-that-nothing-catches); exceptions never unwind into C.
- A callback may destroy what invoked it. Stopping your own timer (`const t = lv.timer(200, () => t.stop())`) and deleting the widget you are handling, or a container that holds it, are both safe: the binding layer sees to it that the callback outlives the call.
- Widget handles are weak: LVGL owns the widget tree, JS holds bare pointers. A handle kept across a `.clean()` of its container refers to a deleted widget, and using it throws `TypeError: widget has been deleted` rather than corrupting anything. Reloads are not a concern either way, since teardown destroys every handle along with the context.
- `lv.screen()` returns a new handle on every call, and nothing else makes a second handle for a widget. So `lv.screen() === lv.screen()` is `false`, and a `Map` that has one as a key does not find it by another. They all stand for the one screen, and its `.index()` is -1, which no other widget's is. Any other widget has a single handle, the one its maker, `.add()` or `.addTab()` returned: the methods that return the widget return that one, and a handler is given the handle that `.on()` was called on.
- Arguments are read and converted in full before a call does anything, because a getter, a `toString()` or a `valueOf()` on what you pass is your own code running inside the call. If it throws, or a value cannot be converted at all (a `Symbol`, or a `BigInt` where a number is wanted), the call throws the same error and has changed nothing: `.set()` leaves the widget as it was and `lv.<widget>(parent, props)` makes none. If it deletes the widget the call is for, the call throws `widget has been deleted`. [`console.log()`](#console) is the exception, and prints `(unprintable)` for an argument it cannot convert. The same holds for an object that a call makes for you, such as what `sys.heap()` returns: if a setter that you put on `Object.prototype` throws as it is filled, the call throws that.
- Teardown order on reload is fixed: exit handlers → JS timers → `lv_obj_clean(screen)` (fires the DELETE hooks) → screen-level bindings → context → runtime. The script's [exit handlers](#when-the-app-is-left) are where it saves what it has yet to save. For what the firmware owns it has nothing to do there: the widgets, the timers, the callbacks and the screen's own styles go in that teardown, and the [backlight level](#sys) is put back before the next script starts. What a script stored stays: files, the pin and the Wi-Fi credentials.
- The JS heap lives in PSRAM (measured: the engine costs ~80 KB of PSRAM and ~350 bytes of internal RAM at rest); internal RAM stays reserved for draw buffers and the radio.
