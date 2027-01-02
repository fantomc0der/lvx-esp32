// lv-mock.mjs — the `lv` binding surface, in Node, for testing app/lib/ui.js.
//
// The real test of anything on this board is app/selftest.js on the panel, and
// that is still true here. What this buys is the half CI can run: the runtime's
// reconciliation is pure bookkeeping over `lv` calls, so a fake `lv` that
// records those calls proves the bookkeeping without a board — that a re-render
// moved a row instead of rebuilding it, that a removed child was deleted
// exactly once, that an unchanged prop cost no .set().
//
// It mirrors the C layer's behaviour where that behaviour is load-bearing:
//
//   * A handle to a deleted widget throws, as a maker's parent too, the way jsvm_arg_widget() does with
//     lv_obj_is_valid(). A runtime bug that writes through a stale handle fails
//     here instead of corrupting the heap on the panel.
//   * lv.screen() is a new handle on every call, so two of them are not ===, and what it
//     was called on is what a method returns and a handler is given. Any other widget has
//     the one handle its maker returned.
//   * A method called on the wrong kind of widget or without an argument it needs, target()
//     given anything but a textarea or null, or a maker given a parent of a kind that takes
//     no widgets (MADE_OF_PARTS) or that is no widget of the same makeLv(), throws the TypeError the board does,
//     once it has converted what the board converts before that. kArguments in test_props has
//     the calls, and runs on both.
//   * A props argument that is no object is ignored, by .set() and by a maker. What is refused
//     is one for lv.textWidth() and the options of lv.timer().
//   * A text ends at a NUL.
//   * .set() ignores undefined and null, so "the prop was removed" and "the
//     prop was never there" are indistinguishable — the reason the runtime
//     carries a RESET table.
//   * `x`, `y` and `align` each keep the other two, in w.props, and a new widget that is not
//     given an `x` or a `y` has none there, which is 0 on the board. An `align` that is
//     none of the names the board has is ignored.
//   * `hidden` is ignored on the screen.
//   * A props object is read in full before anything is done with it, and every value in
//     it converted (READS), so a getter or a toString() that throws leaves a widget as it
//     was, or unmade, and one that deletes the widget makes .set() throw. A Symbol throws
//     where the board needs a number or a string. The board's order decides which of two
//     conversions runs first, not the order the app wrote them in. A prop that the board
//     does not ask for is in w.props if it is a plain value of the object's own, whatever its
//     name, and its getter is never run. A Proxy is asked for nothing but what the board asks
//     for, so w.props has no such prop of one.
//   * A button's or a list row's `text` goes into the first label inside it,
//     whoever made that, or a new one if there is none, so widget counts match. A row
//     that add() makes without a text has none.
//   * A label or checkbox given no text shows LVGL's placeholder.
//   * Nothing done from code raises `change`, on any widget. A value a person changed
//     is change() on the object makeLv() returns, and a tab they went to is goToTab().
//   * A tab's name stays with its place in the bar when a page is moved with .index(),
//     and goes when the page there is deleted. shownTab() is the page a tabview shows.
//   * A tabview's value is its active tab, held to the tabs there are. One past the last
//     is remembered until a person or a script picks another tab, or a tab is deleted.
//   * A textarea's text is cut to maxLength characters, whichever of the two came first.
//   * A chart's `points`, a roller's `visibleRows`, an `arcWidth`, a `gap` and an `opacity`
//     are held to what the board allows, in w.props, and an arc's `angles` are brought within
//     a turn or two of the circle there.
//   * The props that take "theme" have that in w.props once given it. What is no color, no
//     `opacity`, or none of the names of a `textAlign` or a `longMode` leaves the last one.
//     So does a `font` of a size that the board has not.
//   * .on() takes the names that the board takes, on any widget, and throws for another.
//     fire() throws as well for an event that this kind of widget never raises (RAISES).
//   * .index(n) counts a negative n from the end, and does nothing for one that is out
//     of range.
//   * New options for a roller or a dropdown keep the option that is selected, by its
//     text, or else the row, and a value is held to the rows there are. `infinite`
//     stays as it was last given, in w.props.
//   * A dropdown's list is open or closed, one at a time, and that is all there is of it.
//     open() does nothing for a dropdown that is disabled, hidden or on another tab, and
//     what makes an open one any of those closes its list, without an event. fire() of its
//     "ready" opens it and of its "cancel" closes it, for a person who does, and change()
//     closes it. A touch beside it does not, so a test fires that "cancel" itself. Nor does
//     anything but that count as out of sight, such as a dropdown that is scrolled away. On
//     the board the list is a child of the screen, so there an .index() on the screen can
//     be one higher for each dropdown that has not been opened yet.
//   * .value() returns what the board does, whatever was written: a whole number, held
//     to the range there is, a boolean or a string. Without a value it is 0, held the same
//     way. A range is held to the width the board allows, from its first end, and may go
//     down, on every kind that has one. A value, a pushed one, an end of a range, an
//     angle, a `brightness`, `points` and `visibleRows` past 32 bits are the nearest in them.
//   * An LED's value and brightness are separate, and brightness does not change
//     what .value() returns. What the two come to on the panel is lamp().
//   * A finger reaches a widget that is clickable and is not hidden, nor inside one that
//     is, and an arc needs its knob too. Most kinds are made clickable (MADE_WITHOUT has
//     the rest). fire() of a touch, change() and goToTab() throw for one it cannot reach.
//     A textarea is changed by a keyboard, which types into one however it is, unless it
//     is disabled. `disabled` does nothing for a kind that is not in CAN_BE_DISABLED.
//   * A `flexAlign` turns flex on, in a row, except for a widget that was told
//     `flex: "none"`. What a widget's children are laid out by is flow().
//   * Timers run by advance() come due, and take their turns, the way LVGL's do. A
//     timer that stops or restarts itself does so when its callback returns.
//
// There is no layout engine here, so .bounds() is only ever what a test says it
// is. What a size in percent comes to, in a parent as large as its content too, is
// for the board to say. Nor is there a font: to lv.textWidth() every character is 0.6 of
// the `font` wide, or of the screen's, with `fixedDigits` or without. A method works here
// without the widget it was taken from, which tests use to wrap one, and throws on the board. An exception in a callback reaches the test instead of being
// reported and swallowed the way the board does it.

import { types } from "node:util";
import { SYMBOLS } from "./font-glyphs.mjs";

// What the board returns from each call when storage refuses it. exists() is false only
// when storage says that nothing is there.
const REFUSED = { read: null, list: null, write: false, append: false,
                  exists: true, remove: false, mkdir: false, isDir: false,
                  size: null, rename: false };

// The calls that open a file that is there, and so fail when it cannot be opened.
const OPENS = ["read", "write", "append", "size", "rename"];

const MAX_READ = 256 * 1024;   // kMaxRead in bindings_fs.cpp

// What a call says that is given too few arguments, and what it takes: a path, a path that
// something is to be put at, or a text. They are converted in this order.
const FS_CALLS = {
  read: ["read(path) needs a path", "path"],
  write: ["write(path, text) needs a path and a text", "target", "text"],
  append: ["append(path, text) needs a path and a text", "target", "text"],
  size: ["size(path) needs a path", "path"],
  rename: ["rename(from, to) needs two paths", "path", "target"],
  exists: ["exists(path) needs a path", "path"],
  remove: ["remove(path) needs a path", "path"],
  mkdir: ["mkdir(path) needs a path", "target"],
  list: ["list(dir) needs a path", "path"],
  isDir: ["isDir(path) needs a path", "path"],
};

// kJsvmMaxPath in write_file.h, in bytes.
const MAX_PATH = 1024;
// jsvm_has_control_char() in write_file.cpp, and what is said of a path that has one.
const hasControlChar = text => /[\0-\x1f]/.test(text);
const CONTROL_CHAR_IN_PATH = "path has a control character in it, and the filesystem would end it there";

// What is said of a path whose name is free and whose short name is not: kJsvmNameTaken in
// fat_path.cpp.
const NAME_TAKEN = "another file or folder there has the same short name, and the filesystem cannot hold both";

// The upper half of code page 850, which is the one the board's FatFs has.
export const CODE_PAGE = "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜø£Ø×ƒáíóúñÑªº¿®¬½¼¡«»░▒▓│┤ÁÂÀ©╣║╗╝¢¥┐└┴┬├─┼ãÃ╚╔╩╦╠═╬¤ðÐÊËÈıÍÎÏ┘┌█▄¦Ì▀ÓßÔÒõÕµþÞÚÛÙýÝ¯´\xad±‗¾¶§÷¸°¨·¹³²■\xa0";

// In upper case as FatFs has it, where a letter stays one unit and none becomes ASCII. Node
// knows a few pairs that FatFs's older table lacks.
const upper = text => text.replace(/[^]/g, c => {
  const up = c.toUpperCase();
  return up.length > 1 || (up < "\x80" && c >= "\x80") ? c : up;
});

// The short name that FatFs finds a file by as well, with a dot only if there is an
// extension, or null for a name that it finds by nothing but all of it: Name::shorten() in
// fat_path.cpp. A letter with an accent has none in it, but for the Spanish one.
export function shortName(name) {
  if (!/^[^ .+,;=[\]]{1,8}(\.[^ .+,;=[\]]{1,3})?$/.test(name)) return null;
  if ([...name].some(c => c >= "\x80" && !CODE_PAGE.includes(c))) return null;
  return name.replace(/[^]/g, c => {
    const bare = { \u00f8: "O", \u00d8: "O" }[c] ?? c.normalize("NFD")[0], up = upper(c);
    return bare < "\x80" && up !== "\u00d1" ? bare.toUpperCase() : c === "\u0131" ? "I" : CODE_PAGE.includes(up) ? up : c;
  });
}

const NOT_ABSOLUTE = 'path must be absolute, e.g. "/apps/clock.js"';

// A memory-backed `fs`, enough for an app that keeps a little state. Same
// contract as bindings_fs.cpp: read() gives the text or null, write() gives a
// boolean, and available() is how a script finds out whether to bother. kModules in
// test_wifi.cpp has what each call converts, refuses and returns, and runs on both, as it
// does for the rest of the fakes here but `lv`. Writing
// does not create a missing directory, so it returns false there, and neither does
// mkdir() for the one above. remove() takes an empty directory as well as a file, and
// rename() takes a file only and replaces nothing.
// `dirs` maps a directory to the names in it, and the directories `files` needs are
// added.
//
// Names are FAT's: upper and lower case are the same, a name keeps the case it was made
// with, a `\` is a `/`, several of them are one, and a dot or a space at the end of a name
// is no part of it. So /D//F. is /d/f. There is no "." and no "..". A name has at most 255
// units of UTF-16, those dots included. What the board does and this does not: it lists a name
// of more than 255 bytes under a short one, such as "EEEEEE~2", and the short name that it
// makes for a long one, such as CAFE-L~1.TXT for cafe-list.txt, is taken too. Nor does
// this know what a PC wrote: every name has the short one that the board would give it, so an
// accent is always in the way here, and not on a card where a PC made the file. A path with a
// slash at its end is that of a folder, and never of a file.
//
// Two methods are the test's, not the board's:
//
//   fail(method, { path, error, part })   makes that call fail, for one path or, with
//     none given, for all of them. It returns what the board returns for a
//     refusal (REFUSED above) and does nothing, or throws `error` if there is
//     one. The latest matching fail() wins. Returns a function that undoes it.
//     fail("open") is a file that is there and cannot be opened: every call that opens
//     it fails, and exists() still says that it is there.
//     With `part`, a write() or append() that fails has stored so many characters of the
//     text first, as on a full card: write() has emptied the file by then. With `error` too
//     that is the power going in the middle of it.
//   unmount()   no card and no flash: available() is false and the rest throw.
export function makeFs(files = {}, dirs = {}) {
  let mounted = true;
  const failures = [];

  // The directory a path is in: "" for the card's root, "flash:" for the other.
  const parentOf = p => p.slice(0, p.lastIndexOf("/"));
  const isRoot = d => d === "" || d === "flash:";
  const nameOf = p => p.slice(p.lastIndexOf("/") + 1);

  // Lists a path in its directory, creating that and the ones above it.
  function enter(p) {
    const d = parentOf(p);
    if (isRoot(d)) return;
    if (!(d in dirs)) { dirs[d] = []; enter(d); }
    if (!dirs[d].includes(nameOf(p))) dirs[d].push(nameOf(p));
  }
  for (const p in files) enter(p);

  // Takes a path out of the listing of its directory.
  function leave(p) {
    const d = parentOf(p);
    if (d in dirs) dirs[d] = dirs[d].filter(n => n !== nameOf(p));
  }

  // The path that `files` and `dirs` have for one, or would have if there is nothing at it
  // yet, and "" for a name that no file can have.
  function place(path) {
    const [, root = "", rest] = /^(flash:)?([^]*)$/.exec(path);
    const names = rest.split(/[/\\]+/).filter(name => name !== "");
    const tooLong = names.some(name => name.length > 255);
    names.forEach((name, i) => { names[i] = name.replace(/[. ]+$/, ""); });
    if (tooLong || names.some(name => !name || /["*:<>?|\x7f]/.test(name) || !name.isWellFormed())) return "";
    const there = [...Object.keys(files), ...Object.keys(dirs)];
    if (!names.length) return `${root}/`;
    return names.reduce((at, name) => {
      const p = `${at}/${name}`;
      return there.find(q => upper(q) === upper(p)) ?? p;
    }, root);
  }

  // The file or folder that keeps the board from making one at p, or undefined.
  function inTheWayOf(p) {
    const short = shortName(nameOf(p));
    return short === null ? undefined : [...Object.keys(files), ...Object.keys(dirs)]
      .find(q => q !== p && parentOf(q) === parentOf(p) && shortName(nameOf(q)) === short);
  }

  const isDir = p => p in dirs || p === "/" || p === "flash:/";
  const onFlash = p => p.startsWith("flash:");
  const hasParent = p => p !== "" && (isRoot(parentOf(p)) || parentOf(p) in dirs);

  // PathArg::read() in the C, which looks at storage before it looks at the path.
  function argPath(v) {
    const p = `${v}`;
    if (!mounted) throw new TypeError("no filesystem mounted for that path");
    if (!/^(flash:)?\//.test(p)) throw new TypeError(NOT_ABSOLUTE);
    if (hasControlChar(p)) throw new TypeError(CONTROL_CHAR_IN_PATH);
    if (Buffer.byteLength(p.replace(/^flash:/, "")) > MAX_PATH) throw new TypeError("path is too long, and the filesystem would cut it");
    return p;
  }

  // jsvm_is_upload_name() in write_file.cpp.
  function notAnUpload(p) {
    if (/\.upload-(new|over)[/\\. ]*$/i.test(p))
      throw new TypeError("names ending in .upload-new and .upload-over are the firmware's, which removes such files when it starts");
    return p;
  }

  const TAKES = { path: argPath, target: v => notAnUpload(argPath(v)), text: v => `${v}` };

  function put(p, text) {
    if (inTheWayOf(p)) throw new TypeError(NAME_TAKEN);
    if (isDir(p) || (!(p in files) && !hasParent(p))) return false;
    files[p] = text;
    enter(p);
    return true;
  }

  const slashed = path => /[/\\]$/.test(path);
  const PUTS_FILE = ["write", "append"];

  const calls = {
    read: p => {
      if (!(p in files)) return null;
      if (Buffer.byteLength(files[p]) > MAX_READ)
        throw new RangeError(`file larger than the ${MAX_READ} byte read limit`);
      return files[p];
    },
    write: put,
    append: (p, text) => put(p, (files[p] || "") + text),
    size: p => p in files ? Buffer.byteLength(files[p]) : null,
    rename: (from, path) => {
      const to = place(path), other = inTheWayOf(to);
      if (slashed(path)) return false;
      if (other && !(other === from && from in files)) throw new TypeError(NAME_TAKEN);
      if (!(from in files) || onFlash(from) !== onFlash(path)) return false;
      const text = files[from];
      if (to !== from && (to in files || isDir(to) || !hasParent(to))) return false;
      delete files[from];
      leave(from);
      return put(place(path), text);   // in the case it is written in now
    },
    exists: p => p in files || isDir(p),
    remove: p => {
      if (p in files) delete files[p];
      else if (p in dirs && !dirs[p].length) delete dirs[p];
      else return false;
      leave(p);
      return true;
    },
    mkdir: p => {
      if (isDir(p)) return true;
      if (inTheWayOf(p)) throw new TypeError(NAME_TAKEN);
      if (p in files || !hasParent(p)) return false;
      dirs[p] = [];
      enter(p);
      return true;
    },
    isDir,
    // Bare names, and null for anything that is not a directory — the same
    // shape bindings_fs.cpp returns, because a script that checks for null is
    // relying on it.
    list: p => {
      if (p in dirs) return dirs[p].slice();
      return isDir(p) ? Object.keys({ ...files, ...dirs }).filter(q => parentOf(q) === parentOf(p)).map(nameOf) : null;
    },
  };

  const fs = {
    files,
    dirs,
    available: () => mounted,
    unmount: () => { mounted = false; },
    fail: (method, { path, error, part } = {}) => {
      if (!Object.hasOwn(REFUSED, method) && method !== "open") throw new Error(`fs.fail: no fs call named "${method}"`);
      if (part !== undefined && method !== "write" && method !== "append") throw new Error(`fs.fail: ${method}() stores no part of a text`);
      const f = { method, path, error, part };
      failures.push(f);
      return () => {
        const at = failures.indexOf(f);
        if (at >= 0) failures.splice(at, 1);
      };
    },
  };
  for (const method in calls) {
    const [needs, ...takes] = FS_CALLS[method];
    fs[method] = (...args) => {
      if (args.length < takes.length) throw new TypeError(needs);
      const [path, more] = takes.map((what, i) => TAKES[what](args[i]));
      let p = place(path);   // only now, since a conversion can have changed what is there
      if (slashed(path) && (p in files || PUTS_FILE.includes(method))) p = "";
      const fails = f => f.method === method || (f.method === "open" && OPENS.includes(method) && p in files);
      const f = failures.findLast(f => fails(f) && (f.path === undefined || place(f.path) === p));
      if (!f) return calls[method](p, more);
      if (f.part !== undefined) calls[method](p, more.slice(0, f.part));
      if (f.error) throw f.error;
      return REFUSED[method];
    };
  }
  return fs;
}

// Where the clock stands when an app starts, in both makeSys() and makeLv().
const BOOT_UPTIME = 125000;

// The longest period lv.timer() takes. Anything over it is held to it.
const MAX_TIMER_MS = 2 ** 31 - 1;
// kTimerShareMs in the C.
const TIMER_SHARE_MS = 100;

// The backlight level every app starts at: cfg.backlight in the board sketch.
export const START_BACKLIGHT = 80;

// The longest path that sys.launch() and sys.pin() keep, in bytes.
const MAX_APP_PATH = 127;

// The numbers in a time zone that jsvm_time_zone::read() takes, in time_zone.h, and that fits
// in the 63 bytes there are. `call` is what the error for any other is about.
function readTimeZone(call, tz) {
  if (typeof tz !== "string") throw new TypeError(`${call} needs a string, or null for UTC`);
  const name = "(?:[A-Za-z]{3,10}|<[A-Za-z0-9+-]{3,10}>)", time = "([+-]?)(\\d{1,3})(?::(\\d{1,3}))?(?::(\\d{1,3}))?";
  const rule = `,M(\\d{1,3})\\.(\\d{1,3})\\.(\\d{1,3})(?:/${time})?`;
  const parts = tz.length < 64 && new RegExp(`^${name}${time}(?:${name}(?:${time})?${rule}${rule})?$`).exec(tz);
  const refused = new TypeError(`${call} needs a POSIX time zone, e.g. "CET-1CEST,M3.5.0,M10.5.0/3"`);
  if (!parts) throw refused;
  let at = 1, valid = true;
  const number = (min, max, otherwise = 0) => {
    const text = parts[at++], n = text === undefined ? otherwise : +text;
    if (n < min || n > max) valid = false;
    return n;
  };
  const seconds = (maxHours, otherwise) => {
    const given = parts[at + 1] !== undefined, sign = parts[at++] === "-" ? -1 : 1;
    const all = number(0, maxHours) * 3600 + number(0, 59) * 60 + number(0, 59);
    return given ? sign * all : otherwise;
  };
  const change = () => ({ month: number(1, 12, 1), week: number(1, 5, 1), day: number(0, 6), seconds: seconds(167, 7200) });
  const hasSummer = parts[9] !== undefined;
  const standard = -seconds(24), summer = -seconds(24, -(standard + 3600));
  const zone = { standard, summer, hasSummer, start: change(), end: change() };
  if (!valid) throw refused;
  return zone;
}

// jsvm_time_zone::offset_at(), in minutes.
function utcOffset({ standard, summer, hasSummer, start, end }, ms) {
  if (!hasSummer) return standard / 60;
  const year = new Date(ms).getUTCFullYear();
  const change = (r, before) => {
    const midnight = new Date(0);
    midnight.setUTCFullYear(year, r.month - 1, 1);
    midnight.setUTCDate(1 + (r.day - midnight.getUTCDay() + 7) % 7 + (r.week - 1) * 7);
    if (midnight.getUTCMonth() !== r.month - 1) midnight.setUTCDate(midnight.getUTCDate() - 7);
    return midnight.getTime() + (r.seconds - before) * 1000;
  };
  const from = change(start, standard), to = change(end, summer);
  return (from < to ? ms >= from && ms < to : ms >= from || ms < to) ? summer / 60 : standard / 60;
}

// `sys` and `wifi`, fixed so two runs are comparable. The readings are frozen
// rather than live: a parity test between two versions of an app needs both to
// see the same numbers, or every label differs for reasons that have nothing to
// do with the port. An app that keeps time needs the clock its timers run on:
// makeSys({ uptime: env.uptime }), where env is what makeLv() returned.
//
// The backlight is live, since an app may read back what it set. nextApp() stands
// for the switch to another app: it runs what this one gave sys.onExit(), the newest
// first, and puts the level back. Run the next app with the same `sys` after it, and an
// `lv` of its own, since the timers and widgets of this one stay in the old. As in any
// callback here, an exception reaches the test, once the other handlers have run. The
// board also stops handlers that take too long, which nothing here does.
//
// What is pinned is so in the next app too, and launch() goes nowhere.
//
// time() is null, as on a board that no time server has answered yet. clockSet(ms) is the
// answer, ms since 1970, and time() goes on from there with `uptime`. `Date` is Node's own
// throughout, so an app that is to be tested takes the time from sys.time(), and local time
// is the zone of the machine whatever timezone() was given.
export function makeSys(over = {}) {
  let level = START_BACKLIGHT;
  let leaving = false;
  let ahead = null, zone = null, pin = null;
  const exits = [];
  const sys = {
    heap: () => ({ internal: 210 * 1024, psram: 7900 * 1024, internalLargest: 120 * 1024,
                   psramLargest: 7600 * 1024, internalMin: 180 * 1024, psramMin: 7500 * 1024 }),
    gc: () => ({ bytes: 160000, objects: 1500, blocks: 3000 }),
    fps: () => 27,
    uptime: () => BOOT_UPTIME,
    time: () => ahead === null ? null : sys.uptime() + ahead,
    clockSet: ms => { ahead = ms - sys.uptime(); },
    timezone: (...args) => {
      if (!args.length) return zone;
      if (args[0] !== null) readTimeZone("timezone(tz)", args[0]);
      zone = args[0];
      return true;
    },
    utcOffset: (tz, ms) => {
      const read = readTimeZone("utcOffset(tz, ms)", tz === null ? "UTC0" : tz);
      if (typeof ms !== "number" || !(Math.abs(ms) <= 8.64e15))
        throw new TypeError("utcOffset(tz, ms) needs a time in milliseconds since 1970");
      return utcOffset(read, ms);
    },
    battery: () => 4.02,
    backlight: (...args) => {
      if (!args.length) return level;
      const pct = args[0];
      if (typeof pct !== "number")
        throw new TypeError("backlight(pct) needs a number" + (typeof pct === "string" ? ", so convert the string first" : ""));
      if (Number.isNaN(pct)) throw new TypeError("backlight(pct) needs a number, not NaN");
      level = Math.trunc(Math.min(100, Math.max(0, pct)));
    },
    onExit: fn => {
      if (typeof fn !== "function") throw new TypeError("onExit(fn) needs a function");
      const entry = { fn };
      exits.push(entry);
      return () => {
        const at = exits.indexOf(entry);
        if (at >= 0) exits.splice(at, 1);
      };
    },
    nextApp: () => {
      const errors = [];
      leaving = true;
      while (exits.length) {
        try { exits.pop().fn(); } catch (e) { errors.push(e); }
      }
      leaving = false;
      level = START_BACKLIGHT;
      if (errors.length) throw errors[0];
    },
    info: () => ({ model: "ESP32-S3", rev: 0, cores: 2, mhz: 240, flashMB: 16,
                   psramMB: 8, lvgl: "9.5", quickjs: "0.17.0", lvglFree: 300000,
                   commit: "abc1234", built: "2026-01-01T00:00:00Z" }),
    launch: () => {},
    pin: (...args) => {
      if (!args.length) throw new TypeError("pin(path) needs a script path");
      const path = `${args[0]}`;
      if (!/^(flash:)?\//.test(path)) throw new TypeError(NOT_ABSOLUTE);
      if (hasControlChar(path)) throw new TypeError(CONTROL_CHAR_IN_PATH);
      if (Buffer.byteLength(path) > MAX_APP_PATH) return false;
      pin = path;
      return true;
    },
    unpin: () => { pin = null; return true; },
    pinned: () => pin,
    ...over,
  };
  // What `over` has for it is given the path as the board takes it, and not at all in an exit
  // handler, which cannot send the board elsewhere. The board returns nothing either way.
  const { launch } = sys;
  sys.launch = (...args) => {
    if (!args.length) throw new TypeError("launch(name) needs a script path");
    const path = `${args[0]}`;
    if (hasControlChar(path)) throw new TypeError(CONTROL_CHAR_IN_PATH);
    const bytes = Buffer.byteLength(path);
    if (bytes > MAX_APP_PATH) throw new RangeError(`launch(name) takes a path of at most ${MAX_APP_PATH} bytes, and this one has ${bytes}`);
    if (!leaving) launch(path);
  };
  return sys;
}

// The longest ssid and password that wifi.save() takes, in bytes.
const MAX_SSID = 32, MAX_PASSWORD = 64;

// A radio that is on the network "home" and joins at once what it is given. `nets` is what a
// scan finds, or null for a scan that fails.
//
// The answer to a scan comes on a later tick, which is what an app has to cope with, and
// deliver() is how a test runs that tick. There is one scan at a time. One that the callback
// starts is answered by the next deliver().
export function makeWifi(nets = [{ ssid: "home", rssi: -52, open: false },
                                 { ssid: "guest", rssi: -71, open: true }]) {
  let ssid = "home", wanted = true, waiting = null;   // without a name it is on no network
  return {
    status: () => ({ connected: ssid !== "", ssid, ip: ssid && "10.0.0.4", rssi: ssid ? -52 : 0,
                     saved: wanted, error: "", attempts: 0 }),
    save: (...args) => {
      if (!args.length) throw new TypeError("save(ssid, password) needs an ssid");
      const [name, password] = [`${args[0]}`, args[1] === undefined ? "" : `${args[1]}`];
      for (const [what, text, most] of [["an ssid", name, MAX_SSID], ["a password", password, MAX_PASSWORD]])
        if (Buffer.byteLength(text) > most)
          throw new TypeError(`save(ssid, password) takes ${what} of at most ${most} bytes, and this one has ${Buffer.byteLength(text)}`);
      ssid = cString(name);
      wanted = true;
      return true;
    },
    connect: () => ssid !== "",
    forget: () => {
      ssid = "";
      wanted = false;
      return true;
    },
    scan: (...args) => {
      if (typeof args[0] !== "function") throw new TypeError("scan(fn) needs a function");
      if (waiting) return false;
      waiting = args[0];
      return true;
    },
    deliver: () => {
      const fn = waiting;
      waiting = null;
      if (fn) fn(nets && nets.map(({ ssid, rssi, open }) => ({ ssid, rssi, open })));
    },
  };
}

// The longest url that fetch() takes, and the longest answer, in bytes.
const MAX_URL = 511, MAX_BODY = 128 * 1024;

// A `fetch` over a `wifi` of makeWifi(). answer(url) is the server: it returns the
// { status, body } of the answer, or null if there is none. The promise settles on a later
// tick, and another call before that throws, as does one without a network. Neither is a
// promise that is rejected, so a .catch() hears of neither.
export function makeFetch(answer, wifi = makeWifi()) {
  let busy = false;
  const refuse = why => { throw Object.assign(new Error(why), { name: "InternalError" }); };   // the engine's, which Node has not
  return (...args) => {
    if (!args.length) throw new TypeError("fetch(url) needs a url");
    const url = `${args[0]}`, bytes = Buffer.byteLength(url);
    if (hasControlChar(url)) throw new TypeError("fetch(url) takes no url with a control character in it");
    if (bytes > MAX_URL) throw new TypeError(`fetch(url) takes a url of at most ${MAX_URL} bytes, and this one has ${bytes}`);
    if (busy) refuse("a fetch is already in flight");
    if (!wifi.status().connected) refuse("not connected to wifi");
    busy = true;
    return new Promise((resolve, reject) => setImmediate(() => {
      busy = false;
      const fail = (message, status) => reject(Object.assign(new Error(), { message, status }));
      if (!/^https?:/.test(url)) return fail("bad url", -1000);
      const { status, body = "" } = answer(url) ?? { status: -1 };
      if (status <= 0) return fail("request failed", status);
      if (Buffer.byteLength(body) > MAX_BODY) return fail("response too large", -1001);
      resolve({ status, ok: status >= 200 && status < 300, body });
    }));
  };
}

// A `console` that gives print() each line as the board writes it: every argument as a text,
// so undefined is "undefined", and "(unprintable)" for one that cannot be converted. What it
// throws is not passed on.
export function makeConsole(print) {
  const words = v => {
    if (typeof v === "symbol") return `Symbol(${cString(v.description ?? "")})`;
    try { return cString(v); } catch { return "(unprintable)"; }
  };
  const log = (...args) => { print(args.map(words).join(" ")); };
  return { log, error: log };
}

function dumpTree(node, indent) {
  let out = "";
  for (const k of node.kids) {
    if (k.synthetic) continue;
    const bits = [];
    if (k.props.text !== undefined) bits.push(JSON.stringify(k.props.text));
    if (k.props.name !== undefined) bits.push("name=" + JSON.stringify(k.props.name));
    out += `${indent}${k.tag}${bits.length ? " " + bits.join(" ") : ""}\n`;
    out += dumpTree(k, indent + "  ");
  }
  return out;
}

// What LVGL puts in a new widget (LV_WIDGETS_HAS_DEFAULT_VALUE in lv_conf.h).
const PLACEHOLDER = { label: "Text", checkbox: "Check box" };

// How many options LVGL puts in a new picker, "Option 1" and so on.
const PLACEHOLDER_ROWS = { roller: 5, dropdown: 3 };

// The rows an `options` prop comes to once it is converted.
function rowsOf(options) {
  return (typeof options === "string" ? options : options.join("\n")).split("\n");
}

// The props that the board asks a props object for, each with the PropReader method that
// reads it, in the order of read_props() in the C, which is the order they are read in here:
// those of every kind under "" first, and then the ones of its tag.
export const READS = {
  "": { w: "size", h: "size", align: "word", x: "number", y: "number", text: "text",
        bg: "theme_fill", color: "color", font: "number", fixedDigits: "flag", range: "pair", value: "value",
        pad: "held_number", radius: "held_number", scroll: "flag", hidden: "flag", flex: "word",
        flexAlign: "flex_align", border: "held_number", borderColor: "color", clickable: "flag",
        textAlign: "theme_word", gap: "theme_number", opacity: "theme_fraction" },
  label: { longMode: "word" },
  button: { disabled: "flag" },
  row: { disabled: "flag" },
  checkbox: { disabled: "flag" },
  slider: { disabled: "flag", indicatorColor: "theme_color", knobColor: "theme_color" },
  switch: { disabled: "flag", indicatorColor: "theme_color", knobColor: "theme_color" },
  bar: { indicatorColor: "theme_color" },
  arc: { disabled: "flag", rotation: "number", angles: "pair", knob: "flag", arcWidth: "theme_number",
         trackColor: "theme_color", indicatorColor: "theme_color", knobColor: "theme_color" },
  chart: { points: "held_number", divs: "pair" },
  tabview: { bar: "number" },
  roller: { disabled: "flag", options: "options", infinite: "flag", visibleRows: "held_number" },
  dropdown: { disabled: "flag", options: "options" },
  led: { brightness: "held_number" },
  spinner: { arcWidth: "theme_number", trackColor: "theme_color", indicatorColor: "theme_color",
             duration: "number", sweep: "number" },
  textarea: { disabled: "flag", placeholder: "text", password: "flag", oneLine: "flag", maxLength: "number" },
};

// What a maker asks for once those are read, and .set() does not: js_lv_make() in the C.
const MAKER_READS = { chart: { seriesColor: "color" } };

// The methods that never run script and never throw: an object is true, or no color.
export const PLAIN = ["flag", "color", "theme_color", "theme_fill"];

// A text as JS_ToCString() gives it to C, which takes a NUL for its end.
const cString = v => `${v}`.split("\0", 1)[0];

// A value as the board converts it, before it looks at the widget. What cannot run script is
// returned as it was given, so that w.props has what the app wrote, but for a pair: the board
// reads entries 0 and 1 of anything, and a number, a boolean or a Symbol has none, which is 0.
// Those of a `flexAlign` that is no string are read as well, and not converted. Options
// without a length are no list, and undefined: as good as not given.
function convert(tag, how, v) {
  if (how === "value")
    how = tag === "textarea" ? "text" : [...RANGED, "roller", "dropdown", "tabview"].includes(tag) ? "number" : null;
  let to = v;
  if (PLAIN.includes(how)) return v;
  if (how === "options" && typeof v === "string") return cString(v);
  if (how === "text" || how === "word" || how === "theme_word") to = cString(v);
  else if (how === "pair") return [+v[0], +v[1]];
  else if (how === "flex_align") return typeof v === "string" ? v : [v[0], v[1]];
  else if (how === "options") {
    const { length } = v;
    if (length === undefined) return undefined;
    to = Array.from({ length }, (_, i) => cString(v[i]));
  } else if (how) to = +v;
  return Object(v) === v || typeof to === "string" && typeof v === "string" ? to : v;
}

// The widgets LVGL builds out of children, kMadeOfParts[] in the C: clean() refuses
// them, and so does a maker as a parent.
export const MADE_OF_PARTS = ["roller", "tabview", "textarea"];

// kMaxChartPoints in the C.
const MAX_CHART_POINTS = 1024;

// kMaxVisibleRows in the C.
const MAX_VISIBLE_ROWS = 1000;

// kMaxArcWidth in the C.
const MAX_ARC_WIDTH = 100;

// kMaxGap in the C.
const MAX_GAP = 1000;

// kMaxEdge in the C, for `border` and, both ways, for `pad`.
const MAX_EDGE = 1000;

// The colors that go back to the theme's. Of the others, `color` and so on, w.props has what
// the app gave, color or not.
const THEME_COLORS = ["bg", "indicatorColor", "knobColor", "trackColor"];

// The names in kTextAligns[], with "theme", and in kLongModes[] in the C.
export const WORDS = { textAlign: ["theme", "left", "center", "right"],
                       longMode: ["wrap", "dots", "scroll", "circular", "clip"] };

// The kinds that read_props() reads `disabled` for.
export const CAN_BE_DISABLED = ["button", "row", "slider", "switch", "arc", "checkbox", "roller",
                                "dropdown", "textarea"];

// The widgets whose value is a number within a `range`.
const RANGED = ["slider", "bar", "arc"];

// kMaxRangeSpan in the C.
const MAX_RANGE_SPAN = 4000000;

// A number as to_nearest_int32() converts it, which is what the board does with a value, an
// entry of a pair, a `brightness`, `points` and `visibleRows`. The rest keep their low 32 bits, as `| 0` does.
const nearest32 = v => Math.trunc(Math.max(-(2 ** 31), Math.min(+v, 2 ** 31 - 1))) || 0;

// An angle, as within_turns() in the C has it.
const withinTurns = a => a > 720 ? a % 360 + 360 : a < -360 ? a % 360 || 0 : a;

// What a value comes to on a widget, as widget_set_value() converts it.
function valueOf(tag, v, range) {
  if (tag === "switch" || tag === "checkbox" || tag === "led") return !!v;
  if (tag === "textarea") return String(v);
  if (!RANGED.includes(tag)) return undefined;
  const [from, to] = range ?? [0, 100], a = nearest32(from);
  const b = a + Math.max(-MAX_RANGE_SPAN, Math.min(nearest32(to) - a, MAX_RANGE_SPAN));
  return Math.max(Math.min(a, b), Math.min(nearest32(v ?? 0), Math.max(a, b)));
}

// The kinds LVGL makes without a flag that a prop turns on, as test_props in the host
// build finds them. Every other kind is made scrollable and clickable.
export const MADE_WITHOUT = {
  scroll: ["button", "row", "slider", "bar", "switch", "arc", "spinner", "checkbox", "roller", "box"],
  clickable: ["label", "spinner", "box"],
};

// The kinds LVGL makes with a flex layout, found the same way.
export const MADE_FLEX = { list: "column", tabview: "column", row: "row" };

// The kinds LVGL makes with an align other than "top-left". The runtime's table is held to
// this one, and to LVGL by test_props.
export const MADE_ALIGN = { keyboard: "bottom-mid" };

// The names in kAligns[] in the C.
export const ALIGNS = ["center", "top-left", "top-mid", "top-right", "bottom-left", "bottom-mid",
                       "bottom-right", "left-mid", "right-mid"];

// The sizes in font_by_size() in the C.
const FONTS = [14, 16, 20, 28, 40];

const FLOWS = ["none", "row", "column", "row-wrap", "column-wrap"];

// Every event there is, kEvents[] in the C, with the kinds that raise it, or null for any that
// can be touched. test_ownership in the host build finds out which do, for kHandled[].
export const RAISES = {
  click: null, press: null, pressing: null, longpress: null, release: null,
  change: ["slider", "switch", "arc", "chart", "tabview", "textarea", "keyboard", "checkbox", "roller",
           "dropdown", "spinner"],
  ready: ["textarea", "keyboard", "dropdown"],
  cancel: ["textarea", "keyboard", "dropdown"],
};

const UNKNOWN_EVENT = "unknown event (click/change/press/pressing/longpress/release/ready/cancel)";

// The events that a finger on the widget itself raises. "release" is not one, since it
// comes to the widget that was pressed even if no finger can reach that any more.
const TOUCHES = ["press", "pressing", "longpress", "click"];

// The widgets a person can change by touch, or by typing.
const TOUCHABLE = ["slider", "switch", "arc", "checkbox", "roller", "dropdown", "textarea"];

const die = () => { throw new TypeError("widget has been deleted"); };

// The props that an app wrote itself, in its order, for what is kept here. The board never asks
// for them, which a Proxy would notice, so one of those has none to tell.
const keysOf = p => Object(p) !== p || types.isProxy(p) ? [] : Object.keys(p);

// `size` is the panel. `bounds` is asked for a widget's content area each time
// the app measures it, which is how a test answers a measurement made while the
// app is still mounting; any of x, y, w, h it leaves out is the whole panel's,
// and so is everything if it returns nothing. setBounds() overrides it for a
// widget the test already holds.
export function makeLv({ size = { w: 320, h: 172 }, bounds = () => null } = {}) {
  const stats = { created: 0, deleted: 0, sets: 0, moves: 0, handlers: 0 };
  // Every .set() after the widget was created, as {tag, keys}. Counting calls
  // is not enough to show the diff works: sending every prop every time is
  // still one call, and it is exactly the thing the diff exists to avoid.
  const patches = [];
  let nextId = 1;

  // Every handle of this board, to tell one from any other object, and from another board's.
  const handles = new WeakSet();

  // jsvm_arg_widget() in the C, for a widget that is an argument.
  function argWidget(v) {
    if (!handles.has(v)) throw new TypeError("LvWidget object expected");
    if (v.dead) die();
    return v;
  }

  // The C layer's PropReader: it asks for all of READS in that order, each once, and what
  // throws ends it. undefined and null mean "not given". One that p does not have is looked
  // for in what p inherits from. What is no object is not asked for anything.
  function readProps(tag, p, more) {
    if (Object(p) !== p) return [];
    const reads = { ...READS[""], ...READS[tag], ...more }, read = new Map();
    for (const [k, how] of Object.entries(reads)) {
      const v = p[k];
      if (v !== undefined && v !== null) read.set(k, convert(tag, how, v));
    }
    // w.props has them in the order the app wrote them, with what the board never asks for
    // where that can be had without running a getter, and then those that p inherits. All
    // of a Proxy's are in the board's order.
    const given = [];
    for (const k of new Set([...keysOf(p), ...read.keys()])) {
      const v = Object.hasOwn(reads, k) ? read.get(k) : Object.getOwnPropertyDescriptor(p, k)?.value;
      if (v !== undefined && v !== null) given.push([k, v]);
    }
    return given;
  }

  // `given` is what readProps() returns, or null for a widget that was given no props.
  function makeWidget(tag, parent, given) {
    if (tag !== "tab" && MADE_OF_PARTS.includes(parent?.tag))   // a tab is LVGL's own
      throw new TypeError(`an lv.${parent.tag} cannot have other widgets inside it`);
    const w = {
      id: nextId++,
      tag,
      parent,
      kids: [],
      props: { __proto__: null },   // so that an app's `__proto__` is a name like any other
      handlers: {},   // event -> [fn]
      dead: false,
      rect: null,     // setBounds()
      pushed: [],     // every value a chart was given, including any scrolled off
      rows: null,     // a picker's options, one string each
      active: 0,      // a tabview's active tab
      waiting: null,  // and the value it was given, if there is no such tab yet
      flow: MADE_FLEX[tag] ?? null,   // null is no flex, for one that was not told "none"
    };

    handles.add(w);

    const live = () => { if (w.dead) die(); return w; };

    const apply = given => {
      stats.sets++;
      const row = w.props.value;
      for (const [k, v] of given) {
        if (k === "hidden" && !w.parent) continue;   // the screen, which is always there
        if (k === "align" && !ALIGNS.includes(v)) continue;
        if (THEME_COLORS.includes(k) && !["string", "number"].includes(typeof v)) continue;
        if (Object.hasOwn(WORDS, k) && !WORDS[k].includes(v)) continue;
        if (k === "opacity" && v !== "theme" && Number.isNaN(+v)) continue;
        if (k === "font" && !FONTS.includes(v | 0)) continue;
        w.props[k] = v;
        if (k === "text" && (tag === "button" || tag === "row")) ensureLabel(w, v);
        if (k === "flexAlign") w.flow ??= "row";
      }
      if (FLOWS.includes(w.props.flex)) w.flow = w.props.flex;
      if (w.rows) pickRow(w, row, given);
      else if (tag === "tabview") {
        for (const [k, v] of given) if (k === "value") selectTab(w, v);
      } else if (tag === "textarea") {
        const max = w.props.maxLength | 0, text = w.props.value ?? "";
        const names = given.map(([k]) => k);
        if (names.includes("value") || (names.includes("maxLength") && max > 0 && [...text].length > max))
          w.props.value = fieldText(w, text);
      } else if (tag === "chart") {
        if (w.props.points !== undefined) w.props.points = Math.max(1, Math.min(nearest32(w.props.points), MAX_CHART_POINTS));
      } else if ("value" in w.props) w.props.value = valueOf(tag, w.props.value, w.props.range);
      const held = (k, max, convert = nearest32) => {
        if (k in w.props && w.props[k] !== "theme") w.props[k] = Math.max(0, Math.min(convert(w.props[k]), max));
      };
      if (tag === "arc" || tag === "spinner") held("arcWidth", MAX_ARC_WIDTH);
      held("gap", MAX_GAP);
      held("opacity", 1, Number);
      for (const [k, least] of [["border", 0], ["pad", -MAX_EDGE]])
        if (Object.hasOwn(w.props, k)) w.props[k] = Math.max(least, Math.min(nearest32(w.props[k]), MAX_EDGE));
      if (Object.hasOwn(w.props, "radius")) w.props.radius = Math.max(0, nearest32(w.props.radius));
      if (tag === "roller" && "visibleRows" in w.props)
        w.props.visibleRows = Math.max(1, Math.min(nearest32(w.props.visibleRows), MAX_VISIBLE_ROWS));
      if (tag === "arc" && w.props.angles) w.props.angles = [0, 1].map(i => withinTurns(nearest32(w.props.angles[i])));
    };

    w.set = p => {
      live();
      const given = readProps(tag, p);
      live();
      patches.push({ tag: w.tag, keys: [...new Set([...keysOf(p), ...given.map(([k]) => k)])].sort() });
      apply(given);
      closeListOutOfSight();
      return w;
    };

    w.on = (event, fn) => {
      if (typeof fn !== "function") throw new TypeError("on(event, fn) needs a function");
      const name = cString(event);
      if (!Object.hasOwn(RAISES, name)) throw new TypeError(UNKNOWN_EVENT);
      live();
      stats.handlers++;
      (w.handlers[name] ??= []).push(fn);
      return w;
    };

    w.value = (...args) => {
      live();
      if (!args.length) {
        if (tag === "tabview") return w.active;
        const at = w.props.value ?? { led: true, textarea: "" }[tag];
        return w.rows ? at : valueOf(tag, at, w.props.range);
      }
      const v = convert(tag, "value", args[0]);   // undefined is a value too, once it is passed
      live();
      if (tag === "tabview") return selectTab(w, v);
      w.props.value = w.rows ? heldTo(w.rows, v) : tag === "textarea" ? fieldText(w, v) : valueOf(tag, v, w.props.range);
      return w;
    };

    w.add = (...args) => {
      const text = args.length ? cString(args[0]) : null;
      live();
      if (tag !== "list") throw new TypeError("add() only works on lv.list widgets");
      return makeWidget("row", w, text === null ? [] : [["text", text]]);
    };

    w.addTab = (...args) => {
      const name = args.length ? cString(args[0]) : null;
      live();
      if (tag !== "tabview") throw new TypeError("addTab() only works on lv.tabview widgets");
      if (name === null) throw new TypeError("addTab(name) needs a name");
      const page = makeWidget("tab", w, [["name", name]]);
      if (w.waiting !== null) selectTab(w, w.waiting);
      return page;
    };

    w.push = (...args) => {
      const n = args.length ? +args[0] : 0;
      live();
      if (tag !== "chart") throw new TypeError("push() only works on lv.chart widgets");
      // The largest number in 32 bits is LVGL's mark for a point with no value.
      w.pushed.push(n > 2 ** 31 - 1 ? 2 ** 31 - 2 : nearest32(n));
      return w;
    };
    w.target = (...args) => {
      live();
      if (tag !== "keyboard") throw new TypeError("target() only works on lv.keyboard widgets");
      const needs = "target() needs an lv.textarea, or null to detach";
      if (args.length < 1) throw new TypeError(needs);
      const [ta] = args;
      if (ta === null) return w;
      if (argWidget(ta).tag !== "textarea") throw new TypeError(needs);
      return w;
    };
    const dropdownOnly = method => {
      live();
      if (tag !== "dropdown") throw new TypeError(`${method}() only works on lv.dropdown widgets`);
    };
    w.open = () => {
      dropdownOnly("open");
      if (canShowList(w)) listOf = w;
      return w;
    };
    w.close = () => {
      dropdownOnly("close");
      if (listOf === w) listOf = null;
      return w;
    };
    w.isOpen = () => {
      dropdownOnly("isOpen");
      return listOf === w;
    };
    w.bounds = () => { live(); return { x: 0, y: 0, ...size, ...(w.rect ?? bounds(w)) }; };

    w.clean = () => {
      live();
      if (MADE_OF_PARTS.includes(tag))
        throw new TypeError("clean() would delete the parts this widget is made of");
      for (const k of [...w.kids]) destroy(k);
      w.kids = [];
      return w;
    };

    w.delete = () => {
      live();
      if (!w.parent) throw new TypeError("the screen cannot be deleted (use .clean())");
      const { parent } = w, at = parent.kids.indexOf(w);
      // As tab_delete() does in the C. Only a tabview has an active one other than 0.
      if (at < parent.active || (parent.active === parent.kids.length - 1 && parent.active > 0)) parent.active--;
      parent.waiting = null;
      parent.kids.splice(at, 1);
      destroy(w);
      return undefined;
    };

    // JS_ToInt32() and then lv_obj_move_to_index().
    w.index = (...args) => {
      let n = args.length ? args[0] | 0 : 0;
      live();
      const kids = w.parent?.kids ?? [], at = kids.indexOf(w);
      if (!args.length) return at;
      if (n < 0) n += kids.length;
      if (n < 0 || n >= kids.length || n === at) return w;
      stats.moves++;
      const names = kids.map(k => k.props.name);
      kids.splice(at, 1);
      kids.splice(n, 0, w);
      if (tag === "tab") kids.forEach((k, i) => { k.props.name = names[i]; });
      closeListOutOfSight();
      return w;
    };

    if (tag in PLACEHOLDER) w.props.text = PLACEHOLDER[tag];
    if (tag in PLACEHOLDER_ROWS) {
      w.rows = Array.from({ length: PLACEHOLDER_ROWS[tag] }, (_, i) => `Option ${i + 1}`);
      w.props.value = 0;
      // There is no selection to keep in those, so a maker's options start at the first.
      if (given && !given.some(([k]) => k === "value")) given.push(["value", 0]);
    }
    if (parent) parent.kids.push(w);
    stats.created++;
    if (given) apply(given);
    return w;
  }

  // The row a value selects: a whole number, and the last row for one past the end.
  const heldTo = (rows, v) => Math.max(0, Math.min(nearest32(v), rows.length - 1));

  // As tabview_select() does in the C.
  function selectTab(w, v) {
    w.waiting = nearest32(v) >= w.kids.length ? nearest32(v) : null;
    w.active = heldTo(w.kids, v);
    closeListOutOfSight();
    return w;
  }

  // What a field holds once it is given a text, or cut to a lower limit. LVGL takes a
  // text one character at a time when there is a limit, and then refuses line breaks where
  // there is one line. Without a limit it takes it whole.
  function fieldText(w, v) {
    const max = w.props.maxLength | 0;
    let chars = [...String(v)];
    if (max !== 0 && w.props.oneLine) chars = chars.filter(c => c !== "\n" && c !== "\r");
    return (max > 0 ? chars.slice(0, max) : chars).join("");
  }

  // What a picker has selected once `given` is applied to it, `row` being what it had.
  // Without a value it is the option with the same text, the same row first, or else
  // the row. The one row of an empty list is not looked for. See row_to_keep().
  function pickRow(w, row, given) {
    const { options, value } = Object.fromEntries(given);
    const old = w.rows;
    if (options !== undefined) w.rows = rowsOf(options);
    if (value !== undefined) row = value;
    else if (old.join("\n") !== "" && w.rows[row] !== old[row] && w.rows.includes(old[row]))
      row = w.rows.indexOf(old[row]);
    w.props.value = heldTo(w.rows, row);
  }

  // A button or row given text writes it to the first label it holds, which may
  // be one the app put there, and grows one if it has none, as widget_set_text()
  // does.
  function ensureLabel(w, text) {
    let label = w.kids.find(k => k.tag === "label");
    if (!label) {
      label = makeWidget("label", w, null);
      label.synthetic = true;
    }
    label.props.text = text;
  }

  const shown = w => !w || (!w.props.hidden && shown(w.parent));

  const disabled = w => !!w.props.disabled && CAN_BE_DISABLED.includes(w.tag);

  let listOf = null;   // the dropdown whose list is open

  const onShownTab = w => !w || ((w.tag !== "tab" || w.parent.kids[w.parent.active] === w) && onShownTab(w.parent));

  const canShowList = w => !disabled(w) && shown(w) && onShownTab(w);

  function closeListOutOfSight() {
    if (listOf && !canShowList(listOf)) listOf = null;
  }

  function reachable(w) {
    const { clickable = !MADE_WITHOUT.clickable.includes(w.tag), knob = true } = w.props;
    return !!clickable && (w.tag !== "arc" || !!knob) && !disabled(w) && shown(w);
  }

  let pressed = null;   // the widget that has heard "press" and not yet its "release"

  const raise = (w, event, x, y) => { for (const fn of w.handlers[event] || []) fn(w, x, y); };

  // The finger lifts, which the pressed widget hears wherever the finger is by then, and
  // whatever became of the widget short of being deleted.
  function lift(x, y) {
    const w = pressed;
    pressed = null;
    if (w) raise(w, "release", x, y);
  }

  function fire(w, event, x = 0, y = 0) {
    if (!Object.hasOwn(RAISES, event)) throw new Error(UNKNOWN_EVENT);
    if (RAISES[event] && !RAISES[event].includes(w.tag)) throw new Error(`a ${w.tag} never raises "${event}"`);
    if (event === "release") {
      // By id, since each lv.screen() is another handle.
      if (pressed?.id !== w.id) throw new Error(`there is no press on this ${w.tag} to end`);
      lift(x, y);
      return;
    }
    if (TOUCHES.includes(event) && !reachable(w)) throw new Error(`a finger cannot reach this ${w.tag}`);
    // A click and the next press both come after the finger has lifted.
    if (pressed && (event === "click" || event === "press")) {
      lift(x, y);
      if (w.dead || !reachable(w)) return;   // the handler took the widget away
    }
    if (event === "press") pressed = w;
    if (w.tag === "dropdown" && event === "ready") listOf = w;
    if (listOf === w && event === "cancel") listOf = null;
    raise(w, event, x, y);
  }

  function destroy(w) {
    w.dead = true;
    if (pressed === w) pressed = null;
    stats.deleted++;
    for (const k of w.kids) destroy(k);
    w.kids = [];
  }

  const screen = makeWidget("screen", null, null);
  stats.created = 0;   // the screen is the fixture, not something a test made

  let now = BOOT_UPTIME;
  const timers = new Set();
  let advancing = false;

  // The period runs from when the callback started, so a timer that is late is
  // late once: it does not fire again to make up the runs it missed.
  function runTimer(t) {
    t.last = now;
    t.calling = true;
    t.again = !t.once;
    try {
      t.fn();
    } finally {
      t.calling = false;
      if (!t.again) endTimer(t);
    }
  }

  function startTimer(t) {
    timers.add(t);
    t.round = round;
  }

  const endTimer = t => { timers.delete(t); };

  // lv_timer_create() adds at the head of the list, so the newest goes first.
  const newestFirst = () => [...timers].reverse();

  // As has_turn() does in the C: no callback begins once those of this pass have had
  // TIMER_SHARE_MS, and no timer is called again before each that was due has been.
  let round = 0, leftWaiting = false, shareSince = null;

  function hasTurn(t) {
    if (t.round === round) return false;
    if (shareSince === null) shareSince = now;
    else if (now - shareSince >= TIMER_SHARE_MS) {
      leftWaiting = true;
      return false;
    }
    t.round = round;
    return true;
  }

  // Also before the first pass, for the timers made since the last one.
  function endPass() {
    if (!leftWaiting) round++;
    shareSince = null;
  }

  // One lv_timer_handler() call, which calls each timer once at most, and none that a
  // callback in it has made. One that is due and has no turn stays due.
  function runDue() {
    leftWaiting = false;
    for (const t of newestFirst()) {
      if (!timers.has(t) || now - t.last < t.ms) continue;
      if (hasTurn(t)) runTimer(t);
      else t.last = now - t.ms;
    }
  }

  const checkMs = ms => {
    if (!Number.isFinite(ms) || ms < 0) throw new RangeError(`not a number of milliseconds: ${ms}`);
  };

  // The host drains the job queue after every lv_timer_handler(), which is when
  // a component re-renders and starts or stops its timers.
  const drainJobs = () => new Promise(r => setImmediate(r));

  async function advance(ms) {
    checkMs(ms);
    if (advancing) throw new Error("advance() is already running: await it");
    advancing = true;
    try {
      const end = now + ms;
      await drainJobs();
      endPass();
      for (;;) {
        const next = Math.min(...[...timers].map(t => t.last + t.ms));
        if (next > end) break;
        now = Math.max(now, next);
        runDue();
        await drainJobs();
        endPass();
      }
      now = Math.max(now, end);
    } finally {
      advancing = false;
    }
  }

  const lv = {
    // A method of a handle returns that handle, and its on() gives it to the handler.
    screen: () => {
      const handle = new Proxy(screen, { get: (w, k) => {
        const method = w[k];
        if (typeof method !== "function") return method;
        return (...args) => {
          const fn = args[1];
          if (k === "on" && typeof fn === "function") args[1] = (_, ...at) => fn(handle, ...at);
          const returned = method(...args);
          return returned === w ? handle : returned;
        };
      } });
      handles.add(handle);
      return handle;
    },
    size: () => ({ w: size.w, h: size.h }),
    textWidth: (...args) => {
      if (!args.length) throw new TypeError("textWidth(text, props) needs a text");
      const text = cString(args[0]), props = args[1];
      let font;
      if (props !== undefined) {
        if (Object(props) !== props) throw new TypeError("textWidth(text, props) needs an object, as in { font: 28 }");
        font = props.font;
        if (font !== undefined && font !== null) font |= 0;
        props.fixedDigits;   // which the board reads too, and can run a getter
      }
      const px = [font, screen.props.font | 0].find(n => FONTS.includes(n)) ?? 14;
      return Math.max(...text.split(/[\r\n]/).map(line => [...line].length)) * Math.round(0.6 * px);
    },
    timer: (ms, fn, options) => {
      if (typeof fn !== "function") throw new TypeError("timer(ms, fn) needs a function");
      const period = Math.max(10, Math.min(MAX_TIMER_MS, Math.trunc(ms) || 0));
      if (options !== undefined && Object(options) !== options)
        throw new TypeError("timer(ms, fn, options) needs an object, as in { once: true }");
      const t = { ms: period, fn, once: options !== undefined && !!options.once, calling: false, again: false, last: now };
      t.stop = () => { if (t.calling) t.again = false; else endTimer(t); };
      t.restart = () => {
        t.last = now;
        t.again = true;
        if (!timers.has(t)) startTimer(t);
      };
      startTimer(t);
      return t;
    },
    symbol: Object.fromEntries(
      Object.entries(SYMBOLS).map(([name, code]) => [name, String.fromCodePoint(code)])),
  };
  for (const tag of ["obj", "button", "label", "slider", "switch", "arc", "list",
                     "chart", "tabview", "textarea", "keyboard", "bar", "checkbox",
                     "roller", "dropdown", "spinner", "led", "box"]) {
    lv[tag] = (...args) => {
      if (!args.length) throw new TypeError("widget(parent, props?) needs a parent");
      const [parent, props] = args;
      const given = props && readProps(tag, props, MAKER_READS[tag]);
      return makeWidget(tag, argWidget(parent), given);
    };
  }

  return {
    lv,
    screen,
    stats,
    patches,
    timers,
    // Milliseconds since boot, on the clock advance() and wait() move. Like the
    // board's, it does not wrap at 2^32.
    uptime: () => now,
    // Let `ms` pass, firing each timer when it comes due, one due exactly at the
    // end included. Async, because the app's own promises run in between.
    advance,
    // Let `ms` pass with nothing running: a stall, or a callback that is slow.
    // Whatever came due meanwhile fires at the start of the next advance().
    wait: ms => { checkMs(ms); now += ms; },
    // Fire every timer once, due or not, without moving the clock. For a test
    // that wants the next readout and does not care when it was due.
    tick: () => { for (const t of newestFirst()) if (timers.has(t)) runTimer(t); },
    // Dispatch an event the way event_trampoline() does: the widget first, then
    // the touch point. "release" ends the "press" before it, and is raised on its own
    // ahead of a "click" or another "press" if the test has not.
    fire,
    // A person drags, taps or types a widget to a new value: the value is set,
    // then `change` is raised.
    change: (w, value, x = 0, y = 0) => {
      if (w.dead) die();
      if (!TOUCHABLE.includes(w.tag) || (w.tag === "textarea" ? disabled(w) : !reachable(w)))
        throw new Error(`nobody can change this ${w.tag} by touching it`);
      w.props.value = w.tag === "textarea" ? fieldText(w, value) : value;
      if (listOf === w) listOf = null;
      fire(w, "change", x, y);
    },
    // A person taps a tab or swipes to it: `change` is raised if it is another one.
    goToTab: (w, at, x = 0, y = 0) => {
      if (w.dead) die();
      if (w.tag !== "tabview" || !w.kids[at]) throw new Error(`this ${w.tag} has no tab ${at}`);
      if (!shown(w)) throw new Error("a finger cannot reach this tabview");
      if (w.active === at) return;
      selectTab(w, at);
      fire(w, "change", x, y);
    },
    // The page a tabview shows, or null if it has none.
    shownTab: w => {
      if (w.tag !== "tabview") throw new Error(`a ${w.tag} has no tabs`);
      return w.kids[w.active] ?? null;
    },
    // How brightly the board draws an LED, 0 to 255, which no script can read: its
    // brightness while it is on, and 0 while it is off.
    lamp: w => {
      if (w.tag !== "led") throw new Error(`a ${w.tag} is not a lamp`);
      return w.value() ? Math.min(255, Math.max(0, nearest32(w.props.brightness ?? 255))) : 0;
    },
    // The `flex` a widget lays its children out by, which no script can read.
    flow: w => w.flow ?? "none",
    // What .bounds() returns for this widget from now on, or null to go back to
    // the default. A partial rect is filled in from the whole panel.
    setBounds: (w, rect) => { w.rect = rect; },
    // The widget tree as nested plain text, for readable assertions. The label
    // a button grows for its own text is left out: it is the C layer's, not
    // something the tree under test asked for.
    dump: (w = screen, indent = "") => {
      let out = "";
      for (const k of w.kids) {
        if (k.synthetic) continue;
        const bits = [];
        if (k.props.text !== undefined) bits.push(JSON.stringify(k.props.text));
        if (k.props.name !== undefined) bits.push("name=" + JSON.stringify(k.props.name));
        out += `${indent}${k.tag}${bits.length ? " " + bits.join(" ") : ""}\n`;
        out += dumpTree(k, indent + "  ");
      }
      return out;
    },
  };
}
