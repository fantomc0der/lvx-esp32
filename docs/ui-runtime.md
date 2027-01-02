# The component runtime

An optional way to write apps: describe the screen as a function of state, and let a reconciler work out which widgets to touch. It is JSX and a small set of React's hooks, implemented in [`app/lib/ui.js`](../app/lib/ui.js) — about 900 lines of plain JavaScript, not counting comments, over the same `lv` bindings a hand-written script uses.

Nothing in the firmware knows it exists. It is not a second API; it is a library that calls the first one. An app can use it, ignore it, or mix the two.

## Why this is here, given that the docs said it wasn't

[`design-rationale.md`](design-rationale.md) explains at length why this project is not an lvgljs port, and lists "no JSX, no React component model" among the costs. That list was about **lvgljs's implementation**, which puts the component model in C, underneath txiki.js, libuv and curl, and reaches the screen through a Linux framebuffer. None of that fits a FreeRTOS microcontroller, and none of it was ever going to.

The *idea* was always separable from that, and this is the idea on its own: no C, no flash, no npm, no dependency the board has to carry. The firmware is unchanged except for two widget methods (`.delete()` and `.index()`), together about thirty-five lines, both useful to imperative scripts too. An app that does not use the runtime does not pay for it, because the runtime only exists inside the apps that bundle it.

So the honest version of the old claim is narrower than it was, and still true where it counts: **the firmware has no JSX, no React and no virtual DOM.** The app layer now can.

## The five-minute version

```jsx
function Counter() {
  const [n, setN] = useState(0);
  return (
    <obj w="100%" h="100%" flex="column" flexAlign="center">
      <label font={40} color="#F0F4F8" text={String(n)} />
      <button w={90} h={40} onClick={() => setN(n + 1)}>Add one</button>
    </obj>
  );
}

render(<Counter />);
```

Build it, then push the result:

```powershell
node tools/build-app.mjs counter     # app/src/counter.jsx -> app/apps/counter.js
.\push.ps1 app\apps\counter.js
```

[`app/src/tasks.jsx`](../app/src/tasks.jsx) is the worked example, and deliberately covers what a counter does not: a keyed list that reorders on every toggle, storage as an effect, and a panel that replaces the screen from inside a click handler. For several screens sharing one piece of state, read [Focus](../examples/focus/README.md), one of the [examples](../examples/README.md) that are built with this layer but do not ship on the card.

## What it buys

**A screen you can read.** The layout is one expression rather than a sequence of `lv.*` calls plus the bookkeeping to update them. Compare [the pre-port `vitals`](../tools/fixtures/vitals-imperative.js), which keeps eight widget handles alive in module scope so a timer can write to them, against a component that just returns a different tree.

**Updates you don't have to write.** `.set()` calls, `.clean()`, which handle to keep, which to throw away: all of that becomes the reconciler's problem. It sends only the props that changed — a label whose colour, font and alignment are written on every render still costs exactly one `lv_label_set_text`.

**Reordering without rebuilding.** Give a list's children `key` props and a reshuffle moves the existing widgets (`lv_obj_move_to_index`) instead of deleting and rebuilding them. Rebuilding is what an imperative version does, because working out the minimal set of moves by hand is not worth it for one screen.

**No render inside a handler.** Rebuilding the screen from inside a click handler deletes the widget LVGL is dispatching to. The bindings make that safe, but [the pre-port `wifi`](../tools/fixtures/wifi-imperative.js) put it off by a tick, with `lv.timer(20, ...)`, in six places. Under the runtime, a state write never renders immediately. It marks the component dirty and returns; the render happens in a promise microtask, which the host drains from `loop()` *after* `lv_timer_handler()` has returned. There is nothing to defer, because nothing was ever going to run during dispatch.

## What it costs

About 28 KB of source bundled into every app that uses it, and a build step. Renders happen one frame later than an imperative `.set()` would, which is invisible at UI rates and is the price of the batching above. And there is now a generated file in the tree: `app/apps/*.js` built from `app/src/*.jsx`, committed because it is what the card holds.

A render also takes time where nothing comes of it: the component whose state was written runs again with everything below it, and each element it gives is compared with the last one. On the board, a component with 40 labels of four props each takes about 40 ms if none of them changes, 42 if one text does, 89 if all 40 do, and 164 to mount them the first time. One task does everything, so nothing is drawn and no touch is read meanwhile. State that changes often therefore belongs in a small component of its own, where a write renders only that one.

It is not free of the panel, either. Fonts do not scale, the corner button still occupies the bottom-right 40 pixels, and `lv.size()` is still how you find out how tall the display is. Everything in [binding-api.md's layout guidance](binding-api.md#writing-for-more-than-one-screen) applies unchanged; components change how a layout is expressed, not what a layout has to reckon with.

## Elements

Tag names are the `lv` maker names, so there is no second vocabulary and nothing to keep in sync: `<slider>` is `lv.slider()`, and every prop in [binding-api.md's props table](binding-api.md#props) works exactly as it does there. An attribute that is neither one of those, an event prop, `key`, `ref`, `children` nor, on an input, [`defaultValue`](#controlled-inputs) fails `tools/check-js-api.mjs`, and so does a prop that does nothing on that tag (`<label points={8} />`). It reads the `.jsx` itself, skips what a `{...spread}` carries and the props of your own components. A `<tab>` takes there what an `<obj>` does. A `<box scroll>` without `clickable`, and a box that is as large as what is in it with nothing in it but sizes in percent, get [a warning](binding-api.md#a-box-and-a-card), and so does [a handler on a widget that no finger reaches](#event-props).

| Tag | |
|---|---|
| `<obj>` `<button>` `<label>` `<slider>` `<switch>` `<arc>` `<list>` `<chart>` `<tabview>` `<textarea>` `<keyboard>` `<bar>` `<checkbox>` `<roller>` `<dropdown>` `<spinner>` `<led>` `<box>` | the eighteen makers |
| `<row>` | a list row. Only valid directly inside a `<list>`, because the widget comes from `list.add()` rather than from a maker. It holds a text, or [columns](#a-row-with-columns) |
| `<tab name="…">` | a tabview tab, and likewise only inside a `<tabview>`. Its children go into the content container `addTab()` returns |
| `<>…</>` | a fragment: several elements where one is expected, with no container widget |

A capitalised name is a component, per JSX's own rule: `<Header />` calls the function `Header` in scope with [the props](#passing-props-on) as its argument.

Text children set the `text` prop on the tags that have one (`<label>`, `<button>`, `<row>`, `<checkbox>`), so `<button>Scan</button>` and `<button text="Scan" />` are the same thing. A string anywhere else becomes a `<label>`, which is what makes `<obj>{message}</obj>` render.

One of those four tags has either text or child widgets, never both. Its children decide which, on every render, and it can go from any of these to any other:

| Children of `<label>`, `<button>`, `<row>`, `<checkbox>` | Its text | Widgets inside |
|---|---|---|
| none, or only `null`, `undefined` and booleans | empty | none |
| strings and numbers only, such as `Page {n}` | all of them, joined | none |
| at least one element, such as `<label>` or `<Icon />` | empty | every child in order, with each string or number as a `<label>` of its own |

- **A `text` prop wins, unless it is [no text](#what-counts-as-text).** Whatever the children are, they are not mounted while it is there. `text=""` is text and wins too.
- **A component counts as an element**, whatever it returns. A `<Caption />` that returns a string puts a `<label>` inside the button instead of setting the button's text, and that label is not centred the way the button's own text is. A fragment is a component too.
- **Child widgets that give way to text are removed like any others**: cleanups run, refs are cleared, and going back mounts them afresh with new state.
- **A button that has had text keeps the label LVGL gave it for that**, empty, after its other children. In a flex button it still takes up one gap. A row does not: its label goes when children take over, and they have the room.
- **A `<row>` with nothing in it is as high as one with a line of text**, for a row whose text is still to come.

### A row with columns

The children of a `<row>` are laid out from left to right. `<label>`s with a `w` in percent are columns, and are in line with those of the other rows, because every row of a list has the same width:

```jsx
const Entry = ({ at, what, took }) => (
  <row gap={0}>
    <label w="25%" text={at} fixedDigits />
    <label w="45%" h={16} text={what} longMode="dots" />
    <label w="30%" text={took} textAlign="right" fixedDigits />
  </row>
);

const Log = ({ entries }) => (
  <list w="100%" h="100%">
    {entries.map(e => <Entry key={e.id} {...e} />)}
  </list>
);
```

`gap={0}` goes with widths that add up to 100%, `textAlign="right"` is what puts the last column at the edge, and `fixedDigits` keeps digits under digits. [The binding reference](binding-api.md#a-row-with-columns) has the rest: what wraps, what takes a tap, and what an imperative `.set({ text })` on such a row does. Rows with a `key` move with their columns, and no widget is made again. Firmware older than this leaves the columns too little room.

On every other tag each string and each number is a `<label>` of its own, so `<obj>Page {n}</obj>` is two labels. Join them yourself (`{"Page " + n}`) to get one.

### What counts as text

**`null`, `undefined`, `true` and `false` are no text, in a prop as among children. Any other prop value shows as `String()` writes it.** So `text={error ? error.message : null}` and `text={error && error.message}` both show nothing until there is an error.

| Value | As a `text`, `placeholder` or `<tab name>` prop, or one entry of `options` | As a child |
|---|---|---|
| `undefined`, `null`, `false`, `true` | nothing | nothing |
| `""` | nothing, but as a `text` prop it wins over children | an empty piece of text |
| `0`, `-1.5`, `NaN` | `0`, `-1.5`, `NaN` | the same |
| a string | itself | itself |
| an array | its entries with commas between, as `String()` joins them: `["a", 1]` is `a,1`, and `[]` is `""` | each entry is a child of its own |
| an object | its `toString()`, which is `[object Object]` unless it has one | an error, unless it is an element |

- **A `text` or `placeholder` that becomes no text is cleared**, just as if the prop had been removed, and one that becomes text again is set. With `text`, the children count again in between.
- **An option that is no text is an empty row.** It is not left out, because `value` is a row number and the rows after it would move. `options={null}` is no `options` at all, and leaves the ones there are.
- **A `<tab>` whose name is no text has an empty one.** Going between two values that both come to that does not [make the tab again](#limits).
- **A textarea's `value` is not one of these props.** `null` and `undefined` there mean [no `value`](#controlled-inputs), so a new field is empty and the person's. Any other value is held as `String()` writes it, so `value={false}` holds the text `false`.

This is the runtime's rule and not the firmware's. A script that calls `lv` itself gets a `null` or `undefined` prop ignored, which leaves the text as it was (`Text` on a new label), and has `false`, or a `null` inside `options`, written out as the word.

**Three tags take no children.** `<roller>` and `<textarea>` take none at all, and `<tabview>` only `<tab>`s, because the firmware [refuses those widgets as a parent](binding-api.md#lv--widgets). Text counts, since it would become a `<label>`: a field's text is `<textarea value="…" />`. `tools/check-js-api.mjs` fails on an element written inside one of them, anywhere in a `{…}` included, and on text: either bare, or a `{…}` that is nothing but a string, a number or a template with no `${…}`. It does not report a variable, a call or any other expression that may turn out to be text, nor what a component renders there. On the board that render throws like [any other](#when-a-render-throws), with `[ui] <App> failed to render: TypeError: an lv.roller cannot have other widgets inside it`. A line that means it opts out with a `// check-js-api: wrong kind on purpose` comment.

Adding a tag is a firmware change, not a runtime one: a tag is only a name for an `lv` maker, so `<image>` cannot exist until `lv.image()` does. `tools/check-js-api.mjs` enforces exactly that, failing the build if the runtime lists a tag the C layer has no maker for.

### Event props

`onClick`, `onChange`, `onPress`, `onPressing`, `onLongPress`, `onRelease`, `onReady`, `onCancel` — the eight [`.on()` events](binding-api.md#events), which has when each is raised. The handler receives one object: `{ target, type, x, y }`, plus `value` on a change event, where `target` is the widget handle and `x`/`y` are the touch point in screen coordinates while an input device is dispatching.

`onChange` is called for what a person does and never for what the app does, so a render that writes `value` back does not call it, and neither does `ref.current.value(v)`. [Who raises change](binding-api.md#who-raises-change) has the rule and what each widget reports.

`onRelease` comes once for each `onPress`, when the finger lifts, even if a render has hidden or disabled the widget meanwhile. It does not come if a render took the widget away, so state that a press set and that outlives the widget needs clearing in an effect's cleanup too.

Passing a fresh arrow function on every render is free and expected. The runtime registers one trampoline per widget per event and swaps the function it reads, so there is never a second `.on()` and never a stale closure.

A `<label>`, a `<spinner>` and a `<box>` need `clickable` beside the handler, because they are made without it and [nothing is raised on them](binding-api.md#events) until they have it. `<label onClick={pick}>` gets a warning from `tools/check-js-api.mjs`, unless the element has a `{...spread}`, a `ref` or a `clickable` other than `false`.

Do not change an element once it has been rendered: make a new one. A handler written into its `props` is the one that is called if the next render gives it too, but any other prop written there is not seen as new, and a prop that the next render leaves out can then keep its value.

#### Tapping or holding

`onLongPress` comes once, [400 ms into the press](binding-api.md#tapping-or-holding), and `onClick` still follows when the finger lifts. A component that does one thing when it is tapped and another when it is held keeps a flag in a ref, as the rows of [the launcher](../app/src/app.jsx) do:

```jsx
function Row({ name, onOpen, onHold }) {
  const held = useRef(false);
  return <button w={200} h={48} text={name}
                 onPress={() => { held.current = false; }}
                 onLongPress={() => { held.current = true; onHold(); }}
                 onClick={() => { if (!held.current) onOpen(); }} />;
}
```

400 ms is short for something that cannot be undone, and no prop changes it. A one-shot timer from the press to the release is a hold of any length. The cleanup is for a button that is taken away under the finger, which gets no `onRelease`:

```jsx
function HoldButton({ ms, onHold, ...rest }) {
  const hold = useRef(null);
  const from = useRef(null);
  const stop = () => hold.current?.stop();
  useEffect(() => stop, []);
  return <button {...rest}
                 onPress={e => { from.current = e; hold.current = lv.timer(ms, onHold, { once: true }); }}
                 onPressing={e => { if (Math.hypot(e.x - from.current.x, e.y - from.current.y) > 30) stop(); }}
                 onRelease={stop} />;
}
```

`<HoldButton ms={1500} onHold={erase} w={200} h={48} text="Hold to erase" />` then calls `erase` after a second and a half, unless the finger lifts or moves away first.

### Controlled inputs

**An input that has a `value` prop goes back to it after every change a person makes; one that does not keeps what the person did.** That is React's rule, and it covers the eight inputs: `<slider>`, `<switch>`, `<arc>`, `<checkbox>`, `<roller>`, `<dropdown>`, `<textarea>` and `<tabview>`, whose value is the index of the tab it shows.

```jsx
<switch value={dim} onChange={e => setDim(e.value)} />                          // shows dim
<slider defaultValue={sys.backlight()} onChange={e => sys.backlight(e.value)} />   // starts at the level now, then is the person's
```

- **With `value`, store what `onChange` reports, or the change is undone.** That holds for a handler that declines it, stores what the state already was or throws, and for an input with no `onChange`, which is therefore read-only. A handler that stores something else shows that instead.
- **`defaultValue` is where an input without a `value` starts.** It is read when the widget is made and never again. With neither, the input starts where LVGL puts it. A `value` of `null` or `undefined` is no `value`.
- **When `value` goes away** between renders the input stays where it is and is free from then on. When it appears, it applies at once.
- **Store in the handler itself, or in an effect of the render it causes.** A value that is stored later, after an `await` or from a callback, arrives when the change has already been undone. The input then moves twice.

The change is undone as soon as the handler returns if it set no state, which is before LVGL draws, so a declined slider does not move at all. If it did set state, the render comes first and the input is put back after it, so a frame may show the finger's value before the rendered one.

Only a widget that shows something else than its prop is written to, and that matters for a `<textarea>`: writing its text sends the cursor to the end. Typing in the middle of a field whose handler stores the text leaves the cursor alone. A handler that changes the text, to upper case or to a shorter one, does move it to the end, and so does one that declines the key.

A slider or an arc raises `change` at every step of a drag, and one that is put back raises it again for as long as the finger is down, even at rest, because it is not where the finger is. An arc also turns [only a few degrees at a time](binding-api.md#an-arc-as-a-dial) from where it stands, so a handler that rounds to steps larger than that holds it in place: store the value as it comes and round what is made of it. A slider jumps to the finger and can be rounded.

A change that is stored costs a `.value()` call where there would be a write. One that is undone costs a `.value()` call and a write.

A new `range` or new `options` can move the value by themselves, so the runtime sends `value` along with either, on a `<bar>` too. It does so with a new `maxLength` or `oneLine` if the field does not show its `value`, which gives back what a limit cut and the line breaks that a field with both props drops, and after `<tab>`s came or went if the `<tabview>` is not on the tab that `value` names among those there are now. A `value` outside the range or past the last option shows as the nearest there is, while the prop goes on saying what it said.

### Options of a picker

The same rule decides what a `<roller>` or `<dropdown>` has selected when its `options` change. With a `value` prop it is that row, even if the prop is the same as before. The prop is a row number, so if the options are reordered, or something is inserted above the one selected, the app has to work out the new `value` in the same render.

Without one only the options are sent, and the firmware [keeps the option that is selected](binding-api.md#what-a-picker-has-selected), by its text.

### key and ref

`key` identifies a child across renders. Without one, children are matched by position, which is right for a fixed layout and wrong for a list that reorders, or for [a child that comes and goes](#children-that-come-and-go) ahead of others. With one, a child that moves takes its widget with it.

`ref` gives you the widget handle itself, for the things a tree cannot express: `chart.push(n)`, `keyboard.target(field)`, reading `textarea.value()`, measuring with `.bounds()`. Pass an object from `useRef(null)` and read `.current`, or pass a function to be called with the widget (and with `null` when it goes away). When one ref is handed from a widget to another in the same render, an object ref always ends on the widget that took it, while a function ref can be called with the new widget and then with `null`, depending on which of the two the diff reaches first. Prefer `useRef` for a ref that is shared or moved.

A dropdown's list is opened through a ref too, with [`.open()`](binding-api.md#from-a-script): `<button onClick={() => pick.current.open()}>Change</button>`. There is no `open` prop, because the list closes by itself: by a touch beside it, a pick, or anything that puts the dropdown out of sight, the last without an event. So a prop would soon say something else than the screen, and a controlled one would open the list again under the person who dismissed it. For the same reason keep no state of it, and ask `.isOpen()` when it matters.

A function ref is called as soon as its widget is made, before the widget has its children, where React first puts the whole tree in place. What needs the children belongs in an effect. What the function returns is ignored, so the cleanup that React 19 takes from a ref does nothing here. As in React, one that is written inline is a new function each time, so every render calls the last one with `null` and the new one with the widget.

```jsx
const chart = useRef(null);
useInterval(() => chart.current?.push(sys.heap().internal >> 10), 1000);
return <chart ref={chart} points={40} w="100%" h={80} />;
```

### Passing props on

**A component finds everything it was given in its props, `key` and `ref` included.** React keeps `key` to itself, and before version 19 `ref` too. The runtime does nothing else with a `ref` on a component, so it stays as it was unless the component puts it on a tag. There is no `forwardRef` and no need for one:

```jsx
const BigButton = props => <button h={48} font={20} {...props} />;

<BigButton ref={go} onClick={start}>Start</BigButton>   // go.current is the button
```

`{...spread}` works on tags and components as it does in React. Of two attributes with one name the later wins, what is written between the tags wins over `children` in a spread, and a `key` or a `ref` in one counts. Since `key` is among the props, spreading them onto two siblings of the same type gives both the same key, which is [reported](#children-that-come-and-go).

### Children that come and go

**A child that is `false`, `true`, `null` or `undefined` does not hold its place, as it would in React.** It is dropped before children are matched. (`0` and `""` are not: they [are text](#what-counts-as-text), and make a `<label>` that has a place.) So in `{error && <Banner />}<Form />` the form is the first child without an error and the second with one, and it is mounted again, with new state, whenever the banner comes or goes. Were the two of the same type, the one that comes would take over the widget and the state of the other. Children before the one that comes and goes are not affected. Give that one a `key` and those after it are not either, whether or not they have keys themselves, because children without one are matched by their position among each other:

```jsx
{error ? <Banner key="error" text={error} /> : null}
<Form />
```

The example says `error ? … : null` and not `error && …` because an `error` that is `""` or `0` would itself be the child, as text with a place and no key.

**An array does not hold a place either.** Its entries become siblings of whatever stands beside it, and so do those of `{children}` in a wrapper, where React gives an array one place and keys of its own. What comes after a list without keys is therefore matched against something else when the list changes length, and two lists side by side share one set of keys. A fragment or a component does hold one place, whatever it renders and even when that is nothing, and the keys inside it are its own. So `<>{rows}</>` keeps a list apart from its neighbours, for one more [level of nesting](#how-deep-a-tree-can-nest).

**A key has to be unique among siblings of one type.** One that is not is reported over serial, `[ui] <list> has more than one <row> with the key "7"`, with the tag or the component that they are the children of (`the root` for what `render()` or `.update()` was given). There is one such line for each type and key in a parent, however many share it, and again each time that parent is rendered, as React's development build repeats its warning. The siblings are all shown, and matched by position among those with that type and key. So each keeps its widget and its state while there are as many of them in the same order, as in React, but when one goes it is the state of the last that goes, and two that change places do not take theirs along. The same key on two different types is no clash.

Switching between screens is where this matters most:

```jsx
{screen === "home" && <Home />}
{screen === "setup" && <Setup />}
```

Only one of the two is ever there, so both have the same place, and the one that comes is matched against the one that goes. Different components are safe: the old one is unmounted and the new one starts afresh. Two bare `<obj>`s are not, and neither is one `<Page>` with different props. The second screen then goes on in the widgets and the state of the first, with whatever was typed into a field that has no `value`, and with a `color` or any other prop that [does not go back](#limits) if it sets none itself. Write a component for each screen, or give each a `key`.

## Hooks

`useState`, `useReducer`, `useEffect`, `useRef`, `useMemo`, `useCallback` behave as they do in React, with React's rules: call them unconditionally, in the same order, at the top of a component.

An effect that takes its own component down, through the `.update()` or `.unmount()` of the handle `render()` returned or through [another `render()` into the same parent](#one-tree-after-another), is the last of that component's effects to run, and the cleanup it returns is called as soon as it returns. A cleanup can take its component down in the same ways. When it was called because its effect is about to run again, it runs that once, and the effect it made way for does not run.

Two things differ from React, both because of what this board is:

- **`useState` bails out on an unchanged value.** Writing the same reading every second renders nothing at all, which is what a polling app does most of the time.
- **`useInterval(fn, ms)` replaces `setInterval`, which does not exist here.** It owns an `lv.timer`: stopped when the component goes away, restarted when `ms` changes, and always calling the newest `fn` rather than the one that happened to be current when the timer started. Pass `null` for `ms` to stop it.
- **There is no `useTimeout`**, because an effect with a [one-shot timer](binding-api.md#timers) is one: `useEffect(() => { const t = lv.timer(600, () => save(items), { once: true }); return () => t.stop(); }, [items])` saves once, 600 ms after `items` last changed. The cleanup stops the timer when `items` changes again and when the component goes away, so a save that is still waiting then is not made. [Saving once a person stops changing it](#saving-once-a-person-stops-changing-it) makes it.

```jsx
function Vitals() {
  const [heap, setHeap] = useState(0);
  useInterval(() => setHeap(sys.heap().psram), 1000);
  return <label text={(heap >> 10) + " KB free"} />;
}
```

There is no `useContext` (a [store](#state-that-several-screens-share) reaches any component without being passed down), no class components, no error boundaries, no portals, no Suspense, and no `React.memo`. A component that throws is reported over serial and the rest of the tree keeps running; [what a throw leaves behind](#when-a-render-throws) is spelled out below.

### State that several screens share

State that one component and its children use belongs in that component: `useState`, or `useReducer` when several handlers change the same few fields. `useReducer(reducer, initial, init)` is React's, and gives `[state, dispatch]`. `dispatch` is the same function in every render, so it can be passed down or kept by a timer. The reducer runs inside `dispatch()`, so one that throws does so there and leaves the state as it was. It is the reducer of the last render, so one that reads a prop sees the value of that render.

What several screens show, or what something that is no component has to reach, goes in a store: a value outside the tree, with a function to change it and a list of who wants to hear of it. That takes a few lines, which are here to copy and not in the runtime, because every app would carry them.

```jsx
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

const FULL = 1500;                    // seconds

function reduce(state, action) {
  if (action.type === "start") return { ...state, running: true };
  if (action.type === "stop") return { running: false, left: FULL };
  if (action.type === "tick") return state.left > 1 ? { ...state, left: state.left - 1 } : { running: false, left: FULL };
  return state;
}

const timer = createStore(reduce, { running: false, left: FULL });

function Setup() {
  return <button align="center" onClick={() => timer.dispatch({ type: "start" })}>Start</button>;
}

function Running() {
  const { left } = useStore(timer);
  return (
    <obj w="100%" h="100%" flex="column">
      <label>{left + " s left"}</label>
      <button onClick={() => timer.dispatch({ type: "stop" })}>Stop</button>
    </obj>
  );
}

function App() {
  const { running } = useStore(timer);
  useInterval(() => timer.dispatch({ type: "tick" }), running ? 1000 : null);
  return running ? <Running /> : <Setup />;
}
```

- **The state is replaced and never changed in place.** `useStore()` renders a component when the store holds another object than before, so a reducer returns a new one for a change and the same one for an action that changes nothing.
- **Every component that calls `useStore()` renders on every change of the store**, `App` above once a second. Keep what changes at different times in stores of their own, or call it further down.
- **What is no component uses the store itself**: a test calls `timer.get()` and `timer.dispatch()`, and with `globalThis.timer = timer` in the app so can the serial REPL, which [cannot see into a built app](#the-build-step) otherwise.
- **It lasts as long as the script.** [Leaving the app](#leaving-the-app) ends it, so what is to be there the next time goes to `fs`.

### Leaving the app

When the app is [left](binding-api.md#when-the-app-is-left), whether by `sys.launch()`, the corner button, BOOT or serial, the runtime unmounts every tree that is up: every effect's cleanup runs once, intervals stop and refs are cleared. React does not do this when a browser tab closes. Here going from one app to another is part of using the board, and a cleanup that stores something would otherwise work for a component that goes and not for an app that does.

- **The widgets are still there** while the cleanups run, so one can read a widget that it kept a handle to. A `ref` of the component itself still points at its widget, as in any unmount.
- **The app's own `sys.onExit()` handlers run first**, those registered in an effect included, with the trees up and the refs set.
- **Nothing renders any more.** State that a cleanup or a handler writes is not shown, because the render would come after the script has gone. A tree that a cleanup mounts with `render()` goes without its own cleanups.
- **The 2 seconds are for all of it.** A cleanup that is still running then is ended, and the ones after it do not run. One that throws is reported and stops nothing.
- **Not on a reset or a power cut**, nor for a script that throws or [hangs](binding-api.md#a-call-has-5-seconds) while it is first evaluated. One that hangs later is left like any other, and its cleanups run. Firmware without `sys.onExit()` runs no cleanups when the app is left.

### Saving once a person stops changing it

A slider reports every step of a drag, so the write waits until 600 ms after the last. A cleanup writes what is still waiting when the component goes, and so when the app is left:

```jsx
function Settings() {
  const [level, setLevel] = useState(80);
  const unsaved = useRef(null);   // what has yet to be written
  const save = () => {
    if (unsaved.current && fs.write("/settings.json", JSON.stringify(unsaved.current))) unsaved.current = null;
  };

  useEffect(() => {
    const t = lv.timer(600, save, { once: true });
    return () => t.stop();        // the next change puts it off
  }, [level]);
  useEffect(() => save, []);      // save is the cleanup here

  return <slider align="center" w="80%" range={[0, 100]} value={level}
                 onChange={e => { unsaved.current = { level: e.value }; setLevel(e.value); }} />;
}
```

What is to be written is kept in a ref, because a cleanup sees the state of the render it came from: the one with `[]` would write the level of the first. [`tasks.jsx`](../app/src/tasks.jsx) does it with one effect and no ref: for each change of its list the effect gives the same function to the timer and to [`sys.onExit()`](binding-api.md#when-the-app-is-left), and its cleanup takes both back.

## The build step

The board parses plain ES2023, so JSX has to be gone before a script is pushed. [`tools/build-app.mjs`](../tools/build-app.mjs) does the transform and the bundling, with no dependencies — CI here runs `node --check` and a couple of scripts, and adding an npm tree to keep that working was not worth it.

```powershell
node tools/build-app.mjs             # every app/src/*.jsx and examples/<name>/<name>.jsx
node tools/build-app.mjs tasks       # just one
node tools/build-app.mjs --check     # fail if a committed output is stale (CI runs this)
```

The output is one self-contained file: the app wrapped in a function, then the runtime, then the call. That ordering exists for line numbers. The runtime is about 175 lines even with its comments stripped and its short lines joined, and it cannot be one line, because the host refuses a serial line past 4 KB (`kJsvmMaxSerialLine` in `js_bindings.h`). Putting it first would push every line of the app down by that much, and a stack trace off the board would point nowhere useful. This way the offset is a constant three lines, and [`tools/jsx.mjs`](../tools/jsx.mjs) keeps every line in its place, so `/apps/tasks.js:118` is line 115 of `tasks.jsx`. What it guarantees is that its output has as many newlines as the source, and that each name, value and child is on the line where it starts in the source. A quoted attribute or a run of text that spans lines becomes one string, on the line of its first character that is kept. Columns are not kept, and neither is the line of the `)` that the transform adds to end a call. A frame past the app's last line is in the runtime.

Joining the runtime's lines puts a space where a line break was, so the build refuses an `app/lib/ui.js` that does not parse as it is written, with the engine's own error, and one in which a line break means something. That is one inside a template literal or a string, one after `return`, `break`, `continue`, `yield`, `async` or `using` (unless a `;` or a `}` comes next), one before a `++` or a `--` (unless a `;` or a brace comes before it), one that ends an old HTML-style comment (`<!--`, or `-->` at the start of a line), and one that ends a statement with no semicolon where the next line cannot carry it on. In a template literal, write `\n` instead. It also refuses the line breaks other than `\n` that JavaScript knows (a lone carriage return, U+2028 and U+2029), and a `/` after a `}` or after a variable or keyword called `yield`, `await` or `of` (also with a `++` or a `--` in between), where [the scanner](#what-the-transform-does-not-handle) cannot tell a division from a regular expression. An app's own lines are not joined, so in a `.jsx` only those other line breaks are refused, wherever they are, because the board does not read them as Node does. The upload drops a carriage return, which puts the code after a `// comment` into it. QuickJS takes the U+2028 or U+2029 that ends such a comment for a part of it, so `return // why` returns what is on the next line, and does not count one in a comment, a string or a template as a line. Write `\u2028` or `\r` in a string that needs one. `tools/check-js-api.mjs` refuses them in every script, a hand-written `.js` too.

Two consequences worth knowing. `app/apps/*.js` is generated and committed, so editing one directly is work you will lose. And a built app's top-level names live inside a function, so the serial REPL can no longer reach into an app's variables the way it can with a hand-written script.

### What the transform does not handle

Entity escapes (`&amp;`), namespaced attributes (`xlink:href`), and TypeScript. Comments work around attributes, around the `=` of one, in a closing tag, and inside any `{…}`, in both forms: braces among the children that hold only comments are no child, an attribute value or a spread that holds only comments is an error naming the line, and comments beside an expression change nothing. A bare comment among the children is text, as in any JSX.

The scanner tells a regular expression from a division, and an element from a comparison, by what comes before the `/` or the `<`, on the same line or an earlier one, and these it can get wrong. After a variable named `yield` or `await`, a `/` starts a regular expression and a `<` directly before a name starts an element: put the variable in parentheses, as in `(yield) / 2`. So it is with one named `of` that starts a line, when no semicolon ends the statement before it. After a `}`, both are operators on the same line and start a statement on a later one, whatever the `}` closes, and a line break inside a comment counts. After the last name in a list like `let a, b`, when it has no value, both are operators on a later line too: end the list with a semicolon. A `/` with no other after it on its line is never taken for a regular expression, since one cannot span lines. [`tools/test-jsx.mjs`](../tools/test-jsx.mjs) covers the cases that matter, including the ones that only look like JSX (`a < b`, `/<label>/`, a tag inside a string or a comment). The build's comment stripper and [`tools/check-js-api.mjs`](../tools/check-js-api.mjs) read JavaScript with the same scanner, so they have the same limits.

## How the reconciler works, and where it stops

Each element becomes an instance holding its widget. On re-render, an instance is reused when its type and `key` match, which means a `.set()` with the changed props; otherwise it is deleted and replaced. Children are matched by position when nothing carries a key, and by key when anything does, with those that have none, and those that share one, still matched by position among each other. [Children that come and go](#children-that-come-and-go) says what has a position.

Anything created, removed or replaced lands at the end of its parent's child list rather than where the tree says it belongs, so a structural change is followed by a pass that walks the container's widgets and assigns `.index()`. That is why **`render()` empties the parent it is given**: the ordering pass assumes every child under it came from this tree. The one that does not is [a dropdown's list](binding-api.md#a-dropdowns-list), which LVGL keeps on the screen. The pass moves it behind the widgets of the tree, so an open list stays over what a render adds.

### One tree after another

A parent holds one tree. A second `render()` into it first unmounts the tree of the first, as the handle's `.unmount()` would: every cleanup runs once, every ref is cleared, its intervals stop, and effects of it that have yet to run never do. The cleanups run while the old widgets are still there, then the parent is emptied, then the new tree is mounted. That goes for the screen too, whether or not `lv.screen()` is passed.

- **The old handle does nothing from then on.** Its `.update()` and `.unmount()` return without an error, also once the new tree is gone. After an `.unmount()` of its own a handle can still mount a tree again with `.update()`, and does nothing only while another tree has the parent. An `.update()` from an effect cleanup or a function ref that the `.unmount()` itself is calling does nothing either: make it once `.unmount()` has returned.
- **A tree is unmounted when its parent goes**, if that is taken down by the runtime: by a render or an `.update()` that leaves it out, an `.unmount()`, or a `render()` into something further up. A parent can be a widget of another tree, reached through a `ref`, and then the cleanups of the tree inside still find their widgets. Or it can be a container that the app made itself with `lv.obj()` somewhere inside, and then they run just after the widgets are gone, so one that reads a widget is reported. A cleanup that makes a widget can keep such a container from being noticed, when it runs after the container has gone and before the runtime looks, and LVGL gives the new widget the same address.
- **When the app deletes the parent, or empties it with `.clean()`, call `.unmount()` first.** Nothing tells the runtime about either. A tree whose parent was deleted is unmounted at the next `render()` or the next time any tree takes something down (if that is the tree itself, once the render or the `.update()` that did is over, which can report widgets that are gone), but not if LVGL has given the parent's address to a new widget by then, and in that case its intervals go on until the next reload. One whose parent was only emptied is unmounted by the next `render()` there.
- **A tree cannot be replaced while it is being rendered or taken down.** A `render()` into its parent throws when it is called from the body of one of its components, from a function ref, or from a cleanup that runs because its component is going. So does one onto the screen while any tree is in the middle of that. What comes of the throw is [the same as for any other](#when-a-render-throws): one from a ref or a cleanup is reported and stops nothing, and one from a component's body stops the render. Call `render()` from an effect or an event handler instead. A cleanup that runs because its effect is about to run again can also call it. A `render()` into any other widget further up is not caught. The tree it is called from then goes on until it is done or needs a widget that is gone, which throws, and after that it is unmounted, with its widgets gone already. Until then, what it makes can end up in the new tree, if LVGL has given the address of one of those widgets to a new one.
- **A component that goes while it renders ends there.** Its own body, a function ref or a cleanup can take it down in the middle of a render, by the handle's `.unmount()` or by an `.update()` that leaves it out. What it returned is then not mounted, and no effect that this render asked for in it runs. If a function ref does it when it is called with `null` to make way for another ref, that one never gets the widget.
- **An `.update()` or `.unmount()` from inside a render has the last word**, whether a body, a function ref, a cleanup or the `toString()` or `valueOf()` of a prop calls it, at any depth of the tree. The render it was called from writes nothing more of its own to that tree: once the inner call has returned, the screen shows what the inner one rendered, or nothing after an `.unmount()`, and what the outer one had begun to mount is taken down. Code of yours that was running goes on to its end, but what the body returns is dropped, and so are the effects it asks for and the `useInterval` callback it passes after the call. Effects that a component asked for before the call can still run, ahead of those of the inner render. If the inner `.update()` throws part way, the outer render ends there all the same, and [the next one starts from what is there](#when-a-render-throws). A prop that makes such a call as the firmware converts it is not written, and neither are the others that go to its widget with it. A function ref that goes to a widget of the inner render from one that the outer render was taking down, or had begun to mount, is called with `null` for that one first and with the new one last, and so is one that a `render()` into another parent takes from a tree that is being taken down.

The runtime keeps a tree until one of these ends it, whether or not the app kept the handle.

### When a render throws

The exception stops the render it happened in and is reported once, naming the component whose state change started that render. A throw from the first `render()` or from the handle's `.update()` goes to whoever called it instead, and a `render()` that throws while it mounts leaves its parent empty: a tree that was there before has been unmounted by then, and stays so.

What stays on screen is always a tree the next render can work from. A component that throws while re-rendering keeps the widgets it last rendered. One that throws while mounting leaves nothing: whatever it had already built is deleted, its refs are cleared and its effects never run. If it was replacing another child, that child is already gone (its cleanups run and its refs cleared, once), so the slot stays empty until the parent renders again and tries afresh. Siblings before the throw are up to date. Siblings after it wait for that next render too: the ones that were staying keep what they last showed, and the ones that were being added or replaced are missing until then. The effects of a component whose render did not finish wait for one that does. `useInterval` is the exception: a running timer takes the callback from every render, including one that throws, so that it always sees the current state.

An effect, a cleanup or a function ref that throws is reported on its own and stops nothing: the component stays mounted.

All of this holds for a render that runs out of stack, which throws `RangeError: Maximum call stack size exceeded`. The runtime makes sure of the stack that taking a tree down needs before it mounts or removes anything. A state write or an `.unmount()` that throws it has changed nothing and can be made again, and a `render()` has unmounted all of the tree it was to replace or none of it. What it cannot vouch for is an effect cleanup or a ref of yours that needs more than a few calls of its own.

### When state never settles

The host drains the promise queue until it is empty, so a component that sets state on every render would hold it there with the panel frozen. The runtime stops such a component. It counts in rounds: a round is all the work between two moments with nothing left to render, so an ordinary state write is one short round.

- **What is bounded.** In one round a component renders at most 50 times in a row for state it keeps setting itself, whether from its body, an effect, an effect cleanup or a function ref. It renders at most 100 times for state set by something else (a child, another component's effect, a promise), and each of those starts the 50 again. That is what lets a component that a runaway keeps writing to, and that sets state of its own in answer, outlast the runaway instead of being stopped for it. Renders passed down by a parent do not count, and one that an ancestor's own state write passes down starts the 50 again. So a prop that every level copies into state of its own, from an effect or while rendering, settles in a tree of any depth that fits. A component that mounts another copy of itself on every state write is stopped once 10 components have each been mounted by a state write of the last, whatever fragments, wrappers or lists the copies are mounted through. Only mounting counts for this, not rendering again, but it cannot tell a tree that would have ended by itself: one that opens level by level in a single round, each level mounted by an effect of the one above, stops after 10 as well. Open such a tree in one render, or a level per `lv.timer`. That limit is lower because it has to be reached before [the stack runs out](#how-deep-a-tree-can-nest), and it is for copies of up to three elements inside each other; taller ones, or one that starts far down a tree, can run out first, and then each attempt is reported as a throw. A tree takes at most 50 `render()` or `.update()` calls made from inside a render, a ref or an effect, and at most 10 can be going on inside each other.
- **What is reported.** One line per stopped component per round, naming it and whoever set its state: `[ui] runaway render: <Parent> stopped after 100 renders in a row, its state set by <Child>`. A `render()` or `.update()` past its limit throws an error that names the calling component instead.
- **What is left.** The stopped component keeps the widgets and effects of its last render. Its state keeps the last value written, which is therefore newer than what it shows, and the next write that changes it, or the next render of its parent, brings it up to date. Everything else that was queued renders normally, and every count starts again with the next round.

Calling a setter during render is fine as long as it settles, which is how state is derived from a prop: `if (last !== id) { setLast(id); setPage(0); }`. React allows the same for a component's own state, and after 25 such renders it throws, which unmounts the tree unless an error boundary catches it. (It treats setting another component's state during render as an error, and only warns, in development, about a `useEffect` that never settles.) Here all of those are allowed, one count covers them, and a stopped component stays on screen. React also throws away the output of a render that set its own state and runs the effects of the last one only; here each render reaches the widgets and its effects run, though all before the next frame is drawn.

Effects asked for by a `render()` or `.update()` call made inside a render or an effect run after that render or effect has finished, not before the call returns.

Three loops are out of reach. One that goes through a promise of the app's own (`useEffect(() => { Promise.resolve().then(() => setN(n + 1)); })`) leaves the runtime with nothing to do between renders, so each turn is a new round; the host still never gets past the queue. Repeat on `useInterval` instead. A loop inside a single call, such as `while (true)`, never comes back to the runtime at all. And a component that mounts two or more copies of itself on every state write doubles at each level, so it is stopped only when there are 1,024 of them, with a line for each, if the memory lasts that long.

### Limits

Five limits are real and worth reading before you hit them:

**A prop that goes away does not always go back.** On a tag, a prop that is `null` or `undefined` is the same as one that is left out, on the first render and on every later one, for every prop, `key`, `ref` and handlers included. When a prop that had a value is not there any more, these go back to what the widget was made with:

| Prop | Goes back to |
|---|---|
| `text`, `placeholder` | nothing. Without a `text` the children [count again](#elements) |
| `hidden`, `disabled`, `password`, `oneLine`, `infinite` | `false` |
| `knob` | `true` |
| `scroll`, `clickable` | what [the tag](binding-api.md#touch-and-scrolling) starts as |
| `flex` | what [the tag](binding-api.md#touch-and-scrolling) starts as. Where that is `"none"`, it is `"row"` if there is a `flexAlign`, which turns flex on by itself |
| `flexAlign` | `"start"`, and without a `flex` the flex it turned on goes off again |
| `maxLength` | `0`, for any number of characters |
| `brightness` | `255`. Whether the LED is lit does not change |
| `range` | `[0, 100]`. A `value` that the last one cut [comes back](#controlled-inputs); without one the widget keeps the value it has, held to the new range |
| `rotation`, `angles` | `0` and `[135, 45]` |
| `points`, `divs` | `10` and `[3, 5]`. Going back to fewer points drops the values that do not fit, as setting `points` does |
| `duration`, `sweep` | `1000` and `200` |
| `x`, `y` | `0`, each without moving the other |
| `align` | `"top-left"`, or `"bottom-mid"` for a `<keyboard>`, which is where each is without one. `x` and `y` stay, as offsets from there |
| `indicatorColor`, `knobColor`, `trackColor`, `arcWidth` | `"theme"`, which is [what the theme gives them](binding-api.md#the-filled-part-and-the-knob) |
| `bg`, `opacity`, `gap`, `textAlign` | `"theme"`, which is what the tag starts with. For the `bg` of a `<box>` that is [none](binding-api.md#a-box-and-a-card) |
| `longMode` | `"wrap"` |
| `fixedDigits` | `false`, which leaves [what the widget takes on](binding-api.md#a-number-that-changes) from the one it is in |

Every other prop stays as it was last given. For those, pass a value both ways: `color={active ? BLUE : GREY}`, not `color={active ? BLUE : null}`. They are:

- **`color`, `font`, `pad`, `radius`, `border`, `borderColor`.** What a widget starts with there comes from the theme, and for these `.set()` has nothing that takes a style back.
- **`w`, `h`, `visibleRows` and a tabview's `bar`.** What they start as depends on the kind of widget or on the display, and no value stands for it.
- **`value` and `options`.** They are what the widget holds and not how it is set up, and [an input keeps what it holds](#controlled-inputs).

**`false` is a value, except where a prop takes a word or a pair, or can go back to the theme.** For `flex`, `flexAlign`, `align`, `longMode`, `range`, `angles` and `divs`, and for every prop that goes back to `"theme"` in the table above, it is the same as `null`, so `flex={wrap && "row"}` and `opacity={dim && 0.5}` are safe to write when `wrap` and `dim` are booleans. With a number or a string there, `0`, `NaN` or `""` goes to the board instead: a `flex` or an `align` then keeps its last value, a pair is read as `[0, 0]`, a `flexAlign` turns flex on, a color is black, and an `opacity` of `0` hides the widget. So write `count > 0 && "row"`, not `count && "row"`. Any other prop that is a number takes `false` as 0, so `border={outlined && 2}` has no border when it is off, and `brightness={on && 200}` is dark and not back at 255. Any other color, a `font` or `options` of `false` is ignored, which leaves the last one.

**A new `<tab>` can only go last.** LVGL adds a tab at the end of the bar and cannot move it. So a `<tab>` that goes takes its page and its place in the bar, the others keep their widgets and, without a `value`, [the one that is shown stays](binding-api.md#widget-methods), and one that comes after all the others joins them. A `<tab>` that comes before one that stays, or two that change places, replace the whole `<tabview>`, which then shows its first tab, or the one its [`value`](#controlled-inputs) or `defaultValue` names. A `<tab>` with another `name` is another tab. Give tabs that come and go a `key`: without one they are matched by position, as any children are, so the tabs after a gap are made again. A `<tab>` that is rendered by a component of its own inside the `<tabview>` is not looked for there: when that component changes what it renders, a new tab goes last wherever the component stands.

**`seriesColor` is read once.** It is set when the chart's series is created, so changing it later does nothing. The runtime knows this and does not waste a `.set()` discovering it.

### How many widgets a tree can have

A tag is one widget, or a button or row and its label, and all of them share [the memory that is there for widgets](binding-api.md#how-many-widgets-fit). A tree with too many throws `RangeError: out of memory for widgets` from the tag that no longer fits: some 350 rows or 760 labels in all, on this board. That is [a throw while mounting](#when-a-render-throws) like any other. On a first render nothing stays on the screen. On a later one the rows that did fit stay, and keep the memory, until a render that has fewer of them. It gets slow long before that, so render a page of a long list and not all of it.

### How deep a tree can nest

**Keep a tree within 30 levels.** A level is an element inside another, whether it is a component, a widget or a fragment: `<App>` returning `<obj><Row /></obj>` with a `<label>` in `Row` is four. The apps in this repo use three to seven.

The bound is the C stack, which the JavaScript engine recurses on, and mounting or updating a tree recurses once per level. A tree that is too deep throws a `RangeError` and is handled like [any other throw](#when-a-render-throws). What was measured on the board, as the deepest tree that worked for each way of nesting (components, widgets, fragments, and components and widgets in turn), each with a label, a keyed list, a dropdown, a roller, a textarea and a component with hooks at the bottom:

| | Before | Now |
|---|---|---|
| `loopTask` stack, and the part scripts get | 32 KB, 20 KB | 48 KB, 37 KB |
| Calls a function can make to itself, in a file, a promise and a timer | 48, 49, 51 | 93, 95, 97 |
| Deepest first render | 11 | 32 |
| Deepest update from the top, with every element re-rendered | 10 to 12 | 32 to 33 |
| Deepest tree filled in one level per render | 10 to 14 | 33 to 35 |

Part of the gain is the runtime using fewer calls per level, which on the old stack took the shallowest of these from 10 to 14, and the rest is the stack. A render that a state write causes always starts from the promise queue, whatever handler or timer wrote the state, so it has the figures above. A `render()` or `.update()` that you call yourself starts as deep as you call it from. From an event handler that includes the LVGL frames that raised the event, which has not been measured, and each call of your own on the way costs a third to a half of a level.

[`app/depth-probe.js`](../app/depth-probe.js) does the measuring, and fails if any of the trees no longer gets to 30 ([how to run it](build-and-deploy.md#checking-the-component-runtime)). [`test_depth_levels`](host-test.md#what-is-covered) checks the same trees in CI, against the board's figure for plain calls, and prints how many of them are left. A board whose sketch gives the task another stack gets another depth, so run the probe on it.

Widgets alone have [a limit of their own](binding-api.md#how-many-widgets-fit), 49 inside one another, which a tree of this depth stays under.

## Testing without a board

The reconciler is pure bookkeeping over `lv` calls, so a fake `lv` proves the bookkeeping. [`tools/lv-mock.mjs`](../tools/lv-mock.mjs) is that fake, and it mirrors the C layer where the behaviour is load-bearing: a handle to a deleted widget throws the way `jsvm_arg_widget()` does, `lv.screen()` returns a new handle on every call, `.set()` ignores `undefined` and `null` and an `align` that is no name the board has, `.on()` throws for a name that is no event, a button or list row given `text` puts it in the first label inside it or grows one, a list's `add()` makes a row without a label and `add("")` one with an empty one, `lv.textWidth()` takes what the board takes and estimates the width, a label or checkbox given none shows LVGL's placeholder, a roller, a textarea and a tabview refuse a widget made inside them, a picker given new options keeps the option it has selected, `.value()` returns a number held to the range, a boolean or a string whatever was written, `.index(n)` ignores a position that is out of range, a deleted tab page takes its tab along, a `flexAlign` turns flex on unless the widget was told `"none"`, every value is converted before any prop is written, in the board's order whatever order they are written in, so one that cannot be leaves the widget as it was, every other argument is converted in the board's order and refused with its message, props that are no object are ignored, a tabview's `value` past its last tab waits for the tab, a field's text is cut to `maxLength`, and nothing done from code raises `change`.

```powershell
node tools/test-jsx.mjs     # the transform
node tools/test-ui.mjs      # the runtime, and the built tasks app end to end
node tools/test-lv-mock.mjs # the fake itself
node tools/test-build-app.mjs  # the build's limit on line length, and what it does to the runtime
```

The assertions that matter are about what the runtime *did not* do: a re-render that creates no widgets, a reorder that moves rather than rebuilds, a handler swapped without a second `.on()`. Counting calls is not enough — sending every prop every time is still one `.set()` — so the mock records what was in each one.

The same fake runs a whole app: evaluate its built file with `lv`, `sys`, `fs`, `wifi`, `fetch` and `console` from the mock in scope, as far as the app uses them, as `runVitals()` in [`tools/test-lv-mock.mjs`](../tools/test-lv-mock.mjs) does. All of them convert, refuse and return what the board does, with its messages. `makeLv()` returns the `lv` to pass in, plus what a test drives it with. A widget belongs to the `makeLv()` it came from, and another refuses it:

- **Screen size.** The panel is 320x172, and `makeLv({ size: { w: 480, h: 320 } })` runs the app on another.
- **Time.** `await advance(ms)` moves a virtual clock and fires each timer when its own period is up, with the 10 ms floor, in LVGL's order, and with promises (so renders) run in between. `wait(ms)` moves the clock with nothing firing, as a stall does. `tick()` fires every timer once and leaves the clock alone. Pass `makeSys({ uptime })`, with the `uptime` that `makeLv()` returned, and `sys.uptime()` follows the same clock; without it, the reading is frozen.
- **Touch.** `fire(widget, event, x, y)` raises an event, and throws for one that this kind of widget [never raises](binding-api.md#events). `"release"` needs a `"press"` on the same widget before it, and a `"click"` or another `"press"` raises the one that is still due first, as on the board. `change(widget, value)` is a person dragging or typing: it sets the value, then raises `change`. `goToTab(tabview, index)` is one tapping a tab or swiping to it, and `shownTab(tabview)` is the page that is shown.
- **Measurements.** There is no layout, so `.bounds()` is the whole panel unless a test says otherwise, with `setBounds(widget, rect)` or, for a component that measures as it mounts, `makeLv({ bounds: widget => rect })`.
- **Charts.** `chart.pushed` holds every value `.push(n)` was given.
- **Flex.** `flow(widget)` is the `flex` a widget lays its children out by, which a script cannot read.
- **LEDs.** `lamp(led)` is how brightly the board draws it, 0 to 255, which a script cannot read: its `brightness` while it is on, and 0 while it is off.
- **Backlight.** `sys.backlight()` reads what the app last set, and starts at the board's level. `sys.nextApp()`, which only the fake has, puts it back as a switch to another app does, so run the next app with the same `sys` after it.
- **Leaving.** `sys.nextApp()` first runs what the app gave `sys.onExit()`, in the board's order, and with it the effect cleanups. An exception in one reaches the test, after the others have run. The timers and widgets of the old app stay in its own `makeLv()`, so make a new one for the next. Neither the 2 second limit nor the [5 seconds for a call](binding-api.md#a-call-has-5-seconds) is there, since the fake clock stands still while script runs: a call that never returns hangs the test.
- **Storage.** `makeFs(files, dirs)` is an in-memory `fs` that, like the board's, will not write into a directory nobody made and returns `false` for removing a file that is not there. `fs.fail("write")` makes a call return what the board returns for a refusal, `fs.fail("read", { path, error })` makes it throw for one path, `fs.fail("open", { path })` is a file that is there and cannot be opened, and `fs.unmount()` is a board with no storage at all. A read over 256 KB throws, as on the board. A path has to be absolute, and a name is taken as the card takes it: upper and lower case are the same file, and a `:` or a `?` is in no name.
- **Network.** `makeWifi(nets)` is a radio that is on a network, joins at once what it is given, and stays off after `wifi.forget()`. `nets` is what a scan finds, or `null` for one that fails, and the callback runs when the test calls `wifi.deliver()`. `makeFetch(answer, wifi)` is a `fetch` on that radio: `answer(url)` returns the `{ status, body }` of the server, or `null` if there is none. The promise settles on a later tick, and a second call before that throws.
- **Console.** `makeConsole(print)` hands `print` each line as the board writes it.

**A promise that is rejected and that nothing handles** ends a test by itself: Node prints the error and exits with code 1, where the board [prints a line and goes on](binding-api.md#an-error-that-nothing-catches). So the fake does not count them.

The fake never runs out of [room for widgets](binding-api.md#how-many-widgets-fit) or of levels to nest them in. Both limits come from the board's memory and from what LVGL takes of it, which the fake has no model of, so an app that shows as much as it is given wants a try on the board with a long list.

To see what an app has built on a real panel, and what it does when it is touched, no person is needed either: [`tree` and `touch`](build-and-deploy.md#what-is-on-the-screen) over the serial port print every widget and move a finger. Leaving debug objects in an app's globals for the REPL to look at is only needed for state that is not on the screen, since a bundled app keeps its own variables to itself.

This does not replace [`app/selftest.js`](../app/selftest.js), which is still the only thing that tests the binding layer, and still needs the panel.

## When not to use it

A screen built once and never updated gains nothing from a reconciler, and pays 28 KB and a build step for it. [`app/selftest.js`](../app/selftest.js) is that shape, and stays imperative for a second reason: it is the test of the binding surface, so putting a layer between it and the bindings would weaken exactly what it checks.

Parts of an app can opt out too, and two do. The touch dot in the dashboard follows a finger, which through the reconciler would mean a render per pointer move to move one widget; it uses a `ref` and two `.set()` calls instead. The chart is fed with `chart.push(n)`, because appending a sample is not a change to the tree. Both sit inside components that are otherwise declarative, which is the intended way to use the escape hatch rather than an admission against it.

The imperative API is not deprecated, is not going anywhere, and remains what [`binding-api.md`](binding-api.md) documents. Every app shipped in `app/apps/` is now a port, but each one's pre-port original is frozen in [`tools/fixtures/`](../tools/fixtures/) — worth reading beside the `.jsx` if you want to judge the trade for yourself, since the parity test guarantees they are the same screen.

### What a port actually changed

Ported from imperative `lv` calls, checked by [`tools/test-parity.mjs`](../tools/test-parity.mjs):

| App | What the port removed |
|---|---|
| [`vitals.jsx`](../app/src/vitals.jsx) | eight module-scope widget handles a timer wrote through |
| [`weather.jsx`](../app/src/weather.jsx) | a hand-written `render(data, source)`, and a retry timer created and nulled in three places — now `useInterval(update, online ? null : RETRY_MS)` |
| [`app.jsx`](../app/src/app.jsx) | "rows are repainted, never rebuilt", a rule the keyed diff now keeps structurally |
| [`wifi.jsx`](../app/src/wifi.jsx) | `next()` (the `lv.timer(20)` deferral) in six places, `reset()`, and the `screenTimer` handle nulled in three |

One thing a port does *not* remove: the panel. Fonts still do not scale, the corner button still owns its 40 pixels, and every layout decision in [binding-api.md](binding-api.md#writing-for-more-than-one-screen) still applies.
