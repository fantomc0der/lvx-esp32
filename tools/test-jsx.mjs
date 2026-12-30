// test-jsx.mjs — the JSX transform's tests.
//
//   node tools/test-jsx.mjs
//
// Two things are being checked, and the second matters more than the first.
// One: the shapes that appear in an app come out as the right h() call. Two:
// code that merely *looks* like JSX is left alone — `a < b`, a regex holding a
// `<`, a `<` inside a string or a comment. A transform that gets that wrong
// corrupts a file that would otherwise have worked, which is worse than
// refusing to build it.
//
// The build's comment stripper and the binding check's tokenizer read plain
// JavaScript with the transform's scanner, so they are given the same cases.

import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import vm from "node:vm";
import { scanJs, splitLines, stripComments, transformJsx } from "./jsx.mjs";
import { tokenize } from "./widget-methods.mjs";

let passed = 0;
const failures = [];

// Shape: what h() call came out, ignoring where the transform put its
// newlines. Those are the source's own, put back so line numbers survive, and
// they are checked separately below.
function is(input, expected, what) {
  const actual = transformJsx(input).trim().replace(/\s+/g, " ").replace(/\{ /g, "{").replace(/ \}/g, "}");
  if (actual === expected) { passed++; return; }
  failures.push([what || input, expected, actual]);
}

// Byte for byte, for the inputs that must come through untouched.
function same(input, what) {
  const actual = transformJsx(input);
  if (actual === input) { passed++; return; }
  failures.push([what, JSON.stringify(input), JSON.stringify(actual)]);
}

function throws(input, what) {
  try {
    transformJsx(input);
    failures.push([what, "an error", "no error"]);
  } catch {
    passed++;
  }
}

// ---------------------------------------------------------------- elements

is(`<label />`, `h("label", {})`, "self-closing, no props");
is(`<label text="hi" />`, `h("label", {text: "hi"})`, "string prop");
is(`<label w={100} />`, `h("label", {w: 100})`, "expression prop");
is(`<label busy />`, `h("label", {busy: true})`, "bare prop is true");
is(`<Row a={1} />`, `h(Row, {a: 1})`, "a capitalised name is an identifier");
is(`<ui.Row a={1} />`, `h(ui.Row, {a: 1})`, "a dotted name is an expression");
is(`<label>hi</label>`, `h("label", {}, "hi")`, "text child");
is(`<obj><label /></obj>`, `h("obj", {}, h("label", {}))`, "element child");
is(`<obj>{value}</obj>`, `h("obj", {}, value)`, "expression child");
is(`<>{a}{b}</>`, `h(Fragment, {}, a, b)`, "fragment");
is(`<obj>{/* nothing */}</obj>`, `h("obj", {})`, "a comment child is not a child");

is(`<obj a={1} {...rest} b={2} />`,
   `h("obj", Object.assign({}, {a: 1}, rest, {b: 2}))`,
   "spread merges in order");
is(`<obj {...rest} />`, `h("obj", Object.assign({}, rest))`, "spread alone");

is(`<button onClick={() => go(n + 1)}>Next</button>`,
   `h("button", {onClick: () => go(n + 1)}, "Next")`,
   "an arrow function prop");

is(`<obj>{items.map(i => <label key={i} text={i} />)}</obj>`,
   `h("obj", {}, items.map(i => h("label", {key: i, text: i})))`,
   "JSX nested inside an expression child");

is(`<obj>{on ? <label text="y" /> : <label text="n" />}</obj>`,
   `h("obj", {}, on ? h("label", {text: "y"}) : h("label", {text: "n"}))`,
   "JSX in both arms of a conditional");

is(`<obj>{on && <label />}</obj>`, `h("obj", {}, on && h("label", {}))`, "&& guard");

// Comments between attributes. Real apps annotate a prop, and the transform
// used to reject the file — found by porting apps/vitals.js, not by writing
// tests. Note the asymmetry, which is JSX's own: between attributes a comment
// is a comment, but in the children position it is text, so {/* … */} is the
// form that works down there.
is(`<obj\n  a={1}\n  // why b\n  b={2}\n/>`, `h("obj", {a: 1, b: 2})`, "// comment between attributes");
is(`<obj a={1} /* why b */ b={2} />`, `h("obj", {a: 1, b: 2})`, "/* */ comment between attributes");
is(`<obj\n  // trailing note\n/>`, `h("obj", {})`, "a comment as the only thing in the tag");
is(`<obj>// not a comment</obj>`, `h("obj", {}, "// not a comment")`, "a slash pair in children is text");

// ---------------------------------------------------------------- text rules

is(`<obj>
      hello
    </obj>`, `h("obj", {}, "hello")`, "indentation around text is dropped");

is(`<label>a {b} c</label>`, `h("label", {}, "a ", b, " c")`,
   "text either side of an expression keeps its spaces");

is(`<obj>
      <label />
      <label />
    </obj>`, `h("obj", {}, h("label", {}), h("label", {}))`,
   "whitespace between elements is not a child");

// ---------------------------------------------------------------- not JSX

same(`const c = a < b;`, "less-than after an identifier");
same(`if (x<y && y>z) {}`, "a comparison chain");
same(`const n = count<10 ? 1 : 2;`, "less-than before a number");
same(`const r = /<label>/.test(s);`, "a regex containing a tag");
same(`const s = "<label />";`, "a tag inside a string");
same("const s = `<label ${x} />`;", "a tag inside a template");
same(`// <label />\nconst x = 1;`, "a tag inside a line comment");
same(`/* <label /> */\nconst x = 1;`, "a tag inside a block comment");
same(`const f = a / b / c;`, "division is not a regex");
same(`const v = arr[0] < arr[1];`, "less-than after an index");
same(`const s = "a < b and c > d";`, "comparisons inside a string");

// What comes before a `<` or a `/` says what it is. In each piece of code here, E is
// where an expression starts, so it is written once as an element and once as a
// regular expression, whose quote would hide the element after it if it were taken
// for a division. SP is the space in front, in every form it can take.
const parses = code => new vm.Script(`async function* f() {\n${code.replace(/^export default/, "void")
  .replace(/^(import|export) .*"/, "debugger")}\n}`);

function exactly(input, expected, what) {
  let actual;
  try {
    actual = transformJsx(input);
    parses(actual);
  } catch (e) {
    failures.push([what, JSON.stringify(expected), `${e.message}, from ${JSON.stringify(actual ?? input)}`]);
    return;
  }
  if (actual === expected) passed++;
  else failures.push([what, JSON.stringify(expected), JSON.stringify(actual)]);
}

function equal(actual, expected, what) {
  const a = JSON.stringify(actual), b = JSON.stringify(expected);
  if (a === b) passed++;
  else failures.push([what, b, a]);
}

const texts = (src, firstGroup) => tokenize(src, firstGroup).tokens.map(t => t.v);

// The two plain readers have to take `code` as they take `like`, the same code with
// something in place of the `text` that could be misread, which `stand` puts there.
function readsLike(code, text, like, stand) {
  const tokens = src => tokenize(src).tokens.map(t => [t.v, t.kind, t.line, t.dotted]);
  equal(tokens(code), tokens(like).map(([v, ...rest]) => [v === stand ? text : v, ...rest]), `the tokens of ${JSON.stringify(code)}`);
  equal(stripComments(code), stripComments(like).replaceAll(stand, () => text), `the comments of ${JSON.stringify(code)}`);
}

const A = 'h("a", {})';
const ONE_LINE = [" ", "\t", "\u00a0", "/**/", " /* return */ "];
// What ends a line for JavaScript, and a comment that starts with //.
const BREAKS = ["\n", "\r\n", "\r", "\u2028", "\u2029"];
const LINES = ["\n\n  ", ...BREAKS.flatMap(eol => [eol, ` // x${eol}`, ` /* x${eol} */ `])];

for (const [code, spaces] of [
  ["returnSPE;", [...ONE_LINE, ...LINES]],
  ["if (x) return 1; elseSPreturn E;", [...ONE_LINE, ...LINES]],
  ["if (x) return 1; else returnSPE;", ONE_LINE],
  ["do return E; while (0)", [""]],
  ["if (x) y(); else throwSPE;", ONE_LINE],
  ["export defaultSPE", [...ONE_LINE, ...LINES]],
  ["switch (x) { caseSPE: }", [...ONE_LINE, ...LINES]],
  ["switch (x) { case y: return E; }", [""]],
  ["switch (x) { case y: E; default: E }", [""]],
  ["if (x) y(); elseSPE;", [...ONE_LINE, ...LINES]],
  ["doSPE; while (0)", [...ONE_LINE, ...LINES]],
  ["yieldSPE;", [...ONE_LINE, ...LINES]],
  ["yield*SPE;", ONE_LINE],
  ["x = yield awaitSPE;", [...ONE_LINE, ...LINES]],
  ["return typeofSPE;", [...ONE_LINE, ...LINES]],
  ["return voidSPE;", [...ONE_LINE, ...LINES]],
  ["return deleteSPE;", [...ONE_LINE, ...LINES]],
  ["return newSPE;", [...ONE_LINE, ...LINES]],
  ["return x inSPE;", [...ONE_LINE, ...LINES]],
  ["return x instanceofSPE;", [...ONE_LINE, ...LINES]],
  ["for (const of ofSPE);", [...ONE_LINE, ...LINES]],
  ["for (let of ofSPE);", ONE_LINE],
  ["for (const {y} ofSPE);", ONE_LINE],
  ["for (const y ofSPE);", [...ONE_LINE, ...LINES]],
  ["for (;;) if (x) breakSPE", LINES],
  ["for (;;) if (x) continueSPE", LINES],
  ["debuggerSPE", LINES],
  // A label, which is on the line of its keyword. On a later one it is a statement.
  ["x: for (;;) if (y) break xSPE", LINES],
  ["x: for (;;) { if (y) continue xSPE }", LINES],
  ["x: { if (y) break /* z */ xSPE }", LINES],
  ["of: for (;;) if (y) break ofSPE", LINES],
  ["let: for (;;) if (y) continue letSPE", LINES],
  // A declaration without a value, and a module's import and export.
  ["let xSPE", LINES],
  ["varSPxSPE", LINES],
  ["let ofSPE", LINES],
  ['import "x"SPE', LINES],
  ["import x from \"y\"SPE", LINES],
  ["export * from \"y\"SPE", LINES],
  // The parentheses of a statement, which may hold others.
  ["if (x)SPE;", ["", ...ONE_LINE, ...LINES]],
  ["if (f(x) && (y))SPE;", ["", ...ONE_LINE, ...LINES]],
  ["while /* x */ (x)SPE;", ["", ...LINES]],
  ["for (const y of x)SPE;", ["", ...LINES]],
  ["for await (const y of x)SPE;", ["", ...LINES]],
  ["with (x)SPE;", ["", ...LINES]],
  // A line of its own after a block, and after what cannot end an expression.
  ["if (x) { y(); }SPE;", LINES],
  ["return (SPE);", LINES],
  ["return () =>SPE;", LINES],
  ["return x &&SPE;", LINES],
  ["return x ?SPE :SPE;", LINES],
  ["return [x,SPE];", LINES],
  ["x = {\n  return:SPE };", LINES],
  ["f(...SPE);", ["", ...ONE_LINE, ...LINES]],
  ["f(...awaitSPE);", [...ONE_LINE, ...LINES]],
]) {
  for (const sp of spaces) {
    const at = code.replaceAll("SP", sp);
    for (const [first, what] of [["", "an element"], ["/'/ + ", "a regex"]]) {
      exactly(at.replaceAll("E", `${first}<a/>`), at.replaceAll("E", first + A), `${what} in ${JSON.stringify(at)}`);
    }
    // To the tokenizer a string and a regular expression are both a value with no text.
    readsLike(at.replaceAll("E", "/[/*]'/.z"), "/[/*]'/", at.replaceAll("E", '"E".z'), '"E"');
  }
}

// After each of these a `<` and a `/` are operators, on the same line or a later one.
// Read as an element, the `<b` would not end; read as a regular expression, the
// division would run to the slash in the string and hide the element.
for (const before of [
  "x", "myreturn", "return_", "$return", "return$", "_in", "returns", "return1", "do0", "elsereturn",
  "\u00e9return", "return\u00e9", "x.return", "x?.return", "x.case", "x.in", "x\n.of", "x. /* x */ typeof",
  "x.default", "1", "1.5", "1.", "0x1f", "1_000", '"return"', "'x'", "`return`", "`${x}`", "/return/g",
  "f(x)", "(x)", "x[0]", "x.if(y)", "xif(y)", "if (x) (y)", "if (x) f(y)", "if (x) y", "return x", "await (x)",
  "return []", "return ({})", "if (x) []",
  "x++", "x--", "x ++", "x[0]++", "f(x)[0]--", "-x++", "return x++", "x = y + z--",
  "for (;;) if (x) break\ny", "for (;;) if (x) continue // z\ny", "for (;;) if (x) break /*\n*/ y",
  "for (;;) if (x) break; y", "x: for (;;) if (y) break x\nz", "let x\ny", "let x\n'y'", "x.let\ny",
  "var let\ny", "let: for (;;) if (x) break let\ny", "x;\ny++",
  "from\n[0]", "import('x')", "x.break",
  "of", "return of", "x = of", "x + of", "if (x) of", "of\n.x", "a\\u{69}in", "\\u{61}in", "a\\u0069 in b", "1e-3", "0xff.in", ".5.in", "1..in",
]) {
  for (const sp of ["", " ", "\t", "\u00a0", "/* return */", ...LINES, " /* x\n */ "]) {
    const less = `${before}${sp}<b;`;
    exactly(less, less, `a comparison in ${JSON.stringify(less)}`);
    const over = `${before}${sp}/ b, "/", <a/>;`;
    exactly(over, over.replace("<a/>", A), `a division in ${JSON.stringify(over)}`);
    readsLike(`${before}${sp}/ b /* ' */, "/", c;`, "/", `${before}${sp}% b /* ' */, "/", c;`, "%");
  }
}
exactly('x = class { #in; f() { this.#in<b; this.#in / b, "/", <a/>; } };',
        `x = class { #in; f() { this.#in<b; this.#in / b, "/", ${A}; } };`, "a private name that is a keyword");
for (const sp of ["", " ", ...LINES]) {
  const at = op => `x = class { #in; f() { this.#in${sp}${op} b /* ' */, "/", c; } };`;
  readsLike(at("/"), "/", at("%"), "%");
}
// A class can extend a call or a member, and no sum.
for (const sp of [...ONE_LINE, ...LINES]) {
  const at = parent => `x = class extends${sp}${parent}.y { };`;
  exactly(at("<a/>"), at(A), `an element in ${JSON.stringify(at("<a/>"))}`);
  readsLike(at("/[/*]'/"), "/[/*]'/", at('"E"'), '"E"');
}
// In front of its operand, a ++ or a -- is followed by an expression.
for (const code of ["x = y + ++SP/'/.z + <a/>;", "xSP--/'/.z + <a/>;", "x = --SP<a/>.y;"]) {
  for (const sp of LINES) {
    const at = code.replace("SP", sp);
    exactly(at, at.replace("<a/>", A), `a prefix operator in ${JSON.stringify(at)}`);
  }
}
exactly('let x = y\n/ b + "/" + <a/>;', `let x = y\n/ b + "/" + ${A};`, "a division in a declaration");
exactly("while (x++<b) { --x; }", "while (x++<b) { --x; }", "a comparison after a postfix ++");
// A number that ends in a dot, a variable called let, and an operator made of two.
exactly("x = 1. in <a/>;", `x = 1. in ${A};`, "a keyword after a number that ends in a dot");
equal(transformJsx("let\nin <a/>;"), `let\nin ${A};`, "in after a variable called let");
for (const name of ["yield", "await"]) {
  equal(transformJsx(`for (let ${name} of <a/>);`), `for (let ${name} of ${A});`, `of after the declaration of ${name}`);
  equal(transformJsx(`let ${name}\n<a/>;`), `let ${name}\n${A};`, `a line after the declaration of ${name}`);
}
equal(transformJsx("if (1) let\nelse <a/>;"), `if (1) let\nelse ${A};`, "else after a variable called let");
exactly("x = y<<b;", "x = y<<b;", "a shift");
exactly("x = y ?.5 : <a/>;", `x = y ?.5 : ${A};`, "a conditional before a number");
// A regular expression ends on its line, so a `/` that nothing closes is a division.
for (const eol of BREAKS) {
  const code = `x = {}${eol}/ 2;${eol}y = <a/>;`;
  exactly(code, code.replace("<a/>", A), `a division on the line after a }, in ${JSON.stringify(code)}`);
  equal(texts(`x = {}${eol}/ [${eol}] /;`), ["x", "=", "{", "}", "/", "[", "]", "/", ";"], `nor does a class that ${JSON.stringify(eol)} is in`);
}
equal(tokenize("x = {}\n/ 2;").tokens.map(t => t.v), ["x", "=", "{", "}", "/", "2", ";"], "which is all it is");
equal(tokenize("x = {}\n/ [/] /;").tokens.map(t => t.v), ["x", "=", "{", "}", "", ";"], "a slash in a class ends nothing");
equal(tokenize("x = /\\//.y;").tokens.map(t => t.v), ["x", "=", "", ".", "y", ";"], "nor does an escaped one");

// ---------------------------------------------------------------- what ends a line

// The comment ends there and the code after it does not, for all three readers, and each
// of them puts that code on the line that Node does.
for (const eol of BREAKS) {
  const name = JSON.stringify(eol);
  const lineIn = code => {
    try { vm.runInNewContext(code, {}, { filename: "at.js" }); } catch (e) { return Number(e.stack.match(/at\.js:(\d+)/)[1]); }
  };
  const lines = code => splitLines(code).length;
  equal(stripComments(`a; // b${eol}c; /* d${eol} */ e;`), `a;  ${eol}c; \n e;`, `the comments that ${name} ends or is in`);
  equal(texts(`a // b${eol}c // d`), ["a", "c"], `the code after a comment that ${name} ends`);
  exactly(`x; // b${eol}<a/>; // c${eol}<a/>;`, `x; // b${eol}${A}; // c${eol}${A};`, `elements after comments that ${name} ends`);
  exactly(`x = <a // b${eol}c={1} />;`, `x = h("a", {\nc: 1});`, `a comment among attributes that ${name} ends`);
  exactly(`x = <a>${eol}  b${eol}  c${eol}</a>;`, `x = h("a", {},\n"b c")\n\n;`, `text on lines that ${name} ends`);

  for (const before of [`${eol}`, `// b${eol}`, `/* b${eol} */`, `\`b${eol}\`;`, `'b\\${eol}';`, `x = 1;${eol}`, `${eol}${eol} // b${eol}`]) {
    const code = `var x; ${before}null.y;`;
    const line = lineIn(code);
    equal(tokenize(code).tokens.find(t => t.v === "null").line, line, `the line of a token in ${JSON.stringify(code)}`);
    equal(lines(code.split("null")[0]), line, `the lines in ${JSON.stringify(code)}`);
    let error = "";
    try { transformJsx(code.replace("null.y", "<a>"), "at.jsx"); } catch (e) { error = e.message; }
    equal(error, `at.jsx:${line}: unterminated <a>`, `the line of an error in ${JSON.stringify(code)}`);
    const found = [];
    transformJsx(code.replace("null.y", "<a b/>"), "", e => found.push(e.line, e.attrs[0].line));
    equal(found, [line, line], `the line of an element in ${JSON.stringify(code)}`);
  }

  // The line of what follows each part of an element is kept.
  for (const element of ["<a\n  b={1}\n/>", "<a // b\n/>", "<a b='c\nd' />", "<a b={// c\nx\n} />", "<a\n>\n b\n c {x\n}\n</a\n>", "<a {...x\n}\n b />",
                         "<a>{/* b\n */}</a>", "<><b/>\n\n<b\n/></>"]) {
    const src = `var x, h = () => {}, Fragment; ${element.replaceAll("\n", eol)}; null.y;`;
    equal(lineIn(transformJsx(src)), lines(src), `the line after ${JSON.stringify(src)}`);
  }
}
// In a string and a template, U+2028 and U+2029 are characters like any other.
for (const c of ["\u2028", "\u2029"]) {
  for (const code of [`'a${c}//'; b`, `"a${c}/*"; b`, `\`a${c}//\`; b`]) {
    parses(code);
    equal(texts(code), ["", ";", "b"], `the tokens of ${JSON.stringify(code)}`);
    equal(stripComments(code), code, `the comments of ${JSON.stringify(code)}`);
    same(code, `the transform of ${JSON.stringify(code)}`);
  }
}

// ---------------------------------------------------------------- the plain readers

equal(stripComments("a/**/b; // x\nreturn /*\n*/ c;"), "a b;  \nreturn \n c;", "a comment is a space, or a line break");
equal(stripComments("`${`//`} /* ${a /* b */}`; '//';"), "`${`//`} /* ${a  }`; '//';", "comments and templates in a template");
{
  const kinds = [];
  scanJs("a<b/>/c/; `x${1}`; '' // d", ({ kind, from, to, sub }) => kinds.push([kind, from, to, sub]));
  equal(kinds, [["word", 0, 1, 0], ["operator", 1, 2, 0], ["word", 2, 3, 0], ["operator", 3, 4, 0], ["operator", 4, 5, 0],
                ["regex", 5, 8, 0], ["operator", 8, 9, 0],
                ["substitution", 12, 14, 1], ["number", 14, 15, 1], ["substitution", 15, 16, 1], ["template", 10, 17, 0], ["operator", 17, 18, 0],
                ["string", 19, 21, 0], ["comment", 22, 26, 0]], "plain JavaScript has no elements");
}
{
  const names = [];
  scanJs("a.b?.c; #d in e; [...f]; g ? .5 : h; i. /* x */\nj", ({ kind, from, to, property }) => {
    if (kind === "word") names.push([[from, to], property]);
  });
  equal(names.filter(([, property]) => property).map(([at]) => at), [[2, 3], [5, 6], [9, 10], [48, 49]], "the words that name a property");
}
equal(texts("1.5 1. .5 1e-3 0xffn 1_0 1..x a?.5:b?.c x>>>=y"),
      ["1.5", "1.", ".5", "1e-3", "0xffn", "1_0", "1.", ".", "x", "a", "?", ".5", ":", "b", "?.", "c", "x", ">>>=", "y"], "numbers and operators");
equal(texts("\u00e9t\u00e9.\u{20000}x"), ["\u00e9t\u00e9", ".", "\u{20000}x"], "names in any alphabet");
equal(texts("a\\u0069n+\\u{61}in"), ["a\\u0069n", "+", "\\u{61}in"], "names with escapes");
equal(texts("f([{ a }, `${{}}`]) + b", true), ["f", "(", "[", "{", "a", "}", ",", "", "{", "}", "", "", "]", ")"], "the first group alone");
equal(texts("a = b[0] + c", true), ["a", "=", "b", "[", "0", "]"], "after an operator");
equal(texts("x = <b/>/c/"), ["x", "=", "<", "b", "/", ">", ""], "a < where an element could start");
equal(texts("x = <>/c/"), ["x", "=", "<", ">", ""], "or a fragment");
equal(tokenize("`a\n${b}\nc${d}`").tokens.at(-1).pieces, [{ text: "a\n", line: 1 }, { text: "\nc", line: 2 }, { text: "", line: 3 }],
      "the pieces of a template");
for (const src of ["`${x", "`x", "'x", "/* x", "x = /y", "f(]"]) {
  let error = null;
  try { tokenize(src); stripComments(src); } catch (e) { error = e.message; }
  equal(error, null, `plain JavaScript that does not end: ${src}`);
}

// What the transform gets wrong, as docs/ui-runtime.md says.
throws("x = yield\n<b;", "a variable called yield before a <");
throws("x = y\nof<b;", "or one called of that starts a line after a value");
throws("x = {} /*\n*/ <b;", "a line break in a comment after a }");
same("let x, y\n<a/>;", "a line after a list of names is no statement");
same("if (x) { } <a/>;", "nor is what follows a } on its line");
exactly('x = {} / b, "/", <a/>;', `x = {} / b, "/", ${A};`, "a division on the line of a }");
exactly('x = [\n{} / b, "/", <a/>];', `x = [\n{} / b, "/", ${A}];`, "a division on the line of a } that starts one");
exactly("return <><b x={m\n<n} />{m\n/ n}{m\n<n}{...<a/>}</>;",
        `return h(Fragment, {}, h("b", {x: m\n<n}), m\n/ n, m\n<n, ...${A});`, "operators that start a line in braces");

// ---------------------------------------------------------------- line numbers

// Every line of the source has to stay on its own line of the output, or a
// stack trace from the board points at the wrong place in the .jsx.
{
  const src = [
    `const a = 1;`,
    `const el = <obj`,
    `  w={10}`,
    `  h={20}>`,
    `  <label text="x" />`,
    `  {items.map(i => (`,
    `    <label key={i} />`,
    `  ))}`,
    `</obj>;`,
    `const z = 2;`,
  ].join("\n");
  const out = transformJsx(src);
  const lines = out.split("\n");
  const wrong = [];
  const expect = (nth, needle) => {
    if (!(lines[nth] || "").includes(needle)) wrong.push(`line ${nth + 1} should hold ${needle}, got ${JSON.stringify(lines[nth])}`);
  };
  expect(0, "const a = 1;");
  expect(2, "w: 10");
  expect(3, "h: 20");
  expect(4, '"label"');
  expect(5, "items.map");
  expect(9, "const z = 2;");
  if (out.split("\n").length !== src.split("\n").length) {
    wrong.push(`output has ${out.split("\n").length} lines, source has ${src.split("\n").length}`);
  }
  if (wrong.length) failures.push(["line numbers survive a multi-line element", "same line for same content", wrong.join("; ")]);
  else passed++;
}

// A self-closing tag whose `/>` sits on its own line: the newline in front of
// it belongs to nobody, and used to be dropped.
{
  const cases = [
    `const a = <Row\n  x={1}\n  y={2}\n/>;\n`,
    `const b = <obj\n  w={1}\n>\n  <label />\n</obj>;\n`,
    `const c = <>\n  <label />\n</>;\n`,
    `const d = <obj>\n  {list.map(i => (\n    <label key={i} />\n  ))}\n</obj>;\n`,
    `const e = <obj a="one" b={two}>text</obj>;\n`,
    // A comment child is dropped, but the line it sat on — and the newline in
    // front of it — still have to come back. Found by porting apps/vitals.js.
    `const f = <obj>\n  {/* why */}\n  <label />\n</obj>;\n`,
    `const g = <obj>\n  {/* only child */}\n</obj>;\n`,
    `const h2 = <obj\n  a={1}\n  // note\n  b={2}\n/>;\n`,
  ];
  for (const src of cases) {
    const out = transformJsx(src);
    const want = src.split("\n").length, got = out.split("\n").length;
    if (want === got) passed++;
    else failures.push([`line count for ${JSON.stringify(src.slice(0, 24))}...`, `${want} lines`, `${got} lines`]);
  }
}

// Byte for byte, since is() does not see where a line breaks or a space goes.
for (const [input, expected, what] of [
  ["<obj a\n  b={1} />", 'h("obj", {a: true,\nb: 1})', "a line break goes in front of the attribute after it"],
  ["<obj {...r} a={1}\n  b={2} />", 'h("obj", Object.assign({}, r, {a: 1,\nb: 2}))', "attributes in a row share an object"],
]) {
  const actual = transformJsx(input);
  if (actual === expected) passed++;
  else failures.push([what, JSON.stringify(expected), JSON.stringify(actual)]);
}

// Comments inside braces. Byte for byte, and each output also has to parse and to
// have as many lines as its source.
for (const [input, expected, what] of [
  // Only comments: not a child, and the lines are kept.
  ["<obj>{// a\n}<label/></obj>", 'h("obj", {},\nh("label", {}))', "a // comment child, first"],
  ["<obj><label/>{// a\n}</obj>", 'h("obj", {}, h("label", {}))\n', "a // comment child, last"],
  ["<obj>{// a\n}</obj>", 'h("obj", {})\n', "a // comment child, only"],
  ["<obj>{m}{// a\n}{n}</obj>", 'h("obj", {}, m,\nn)', "a // comment child, between two others"],
  ["<obj>m {// a\n} n</obj>", 'h("obj", {}, "m ",\n" n")', "a // comment child, beside text"],
  ["<obj>{// a\r\n}{n}</obj>", 'h("obj", {},\nn)', "a // comment child, CRLF"],
  ["<obj>{/* a\n */}<label/></obj>", 'h("obj", {},\nh("label", {}))', "a /* */ comment child, first"],
  // In a closing tag, which JSX lets space into as well.
  ["<obj></obj /* a */>", 'h("obj", {})', "a /* */ comment in a closing tag"],
  ["<obj></ /* a */ obj>", 'h("obj", {})', "a comment before the name in a closing tag"],
  ["<obj></obj // >\n>", 'h("obj", {})\n', "a // comment in a closing tag"],
  ["<><b></b/* a\n */></ /* > */>", 'h(Fragment, {}, h("b", {})\n)', "comments in the closing tag of a fragment"],
  ["<obj><label/>{/* a */}</obj>", 'h("obj", {}, h("label", {}))', "a /* */ comment child, last"],
  ["<obj>{m}{/* a */}{n}</obj>", 'h("obj", {}, m, n)', "a /* */ comment child, between two others"],
  ["<obj>m {/* a */} n</obj>", 'h("obj", {}, "m ", " n")', "a /* */ comment child, beside text"],
  ["<obj>{/* a */ // b\n /* c */ /**/\n // }\n}{n}</obj>", 'h("obj", {},\n\n\nn)', "several comments of both kinds"],
  ["<obj>{}{ \n }{n}</obj>", 'h("obj", {},\nn)', "braces with nothing in them"],
  // An expression with comments: they are kept, where they were.
  ["<obj>{/* a */ m /* b */}</obj>", 'h("obj", {}, /* a */ m /* b */)', "a value between two comments"],
  ["<obj>{m // a\n}<label/></obj>", 'h("obj", {}, m // a\n, h("label", {}))', "a value before a // comment"],
  ["<obj>{// a\n m}</obj>", 'h("obj", {}, // a\n m)', "a value after a // comment"],
  ["<obj a={m /* a */} b={/* b */ n} />", 'h("obj", {a: m /* a */, b: /* b */ n})', "/* */ comments in attribute values"],
  ["<obj a={// a\n m} b={n // b\n} />", 'h("obj", {a: // a\n m, b: n // b\n})', "// comments in attribute values"],
  ["<obj {.../* a */ m} {...n // b\n} />", 'h("obj", Object.assign({}, /* a */ m, n // b\n))', "comments in a spread"],
  ["<obj {/* a */ // b\n ...m} />", 'h("obj", Object.assign({},\nm))', "comments before the dots of a spread"],
  ["<obj>{...m /* a */}{/* b */ .../* c */ n}</obj>", 'h("obj", {}, ...m /* a */, /* b */ .../* c */ n)', "comments in a spread child"],
  // Around the = of an attribute.
  ["<obj a=/* c */{1} b /* c */ ={2} c/* c */=/* c */'d' />", 'h("obj", {a: 1, b: 2, c: "d"})', "/* */ comments around an ="],
  ["<obj a=// c\n{1} b // c\n={2}/>", 'h("obj", {a:\n1, b:\n2})', "// comments around an ="],
  ["<obj a=/* c\n */<b /> {...m} c /* c\n */ =\n'd' />", 'h("obj", Object.assign({}, {a:\nh("b", {})}, m, {c:\n\n"d"}))', "comments around an = beside a spread"],
  ["<obj a /* = */ b // = {1}\n/>", 'h("obj", {a: true, b: true})\n', "comments after a bare attribute"],
  // Not comments, though they hold the characters of one.
  ['<obj>{"/*" + m + "*/"}{"//"}</obj>', 'h("obj", {}, "/*" + m + "*/", "//")', "comment characters in a string"],
  ["<obj>{`/* ${`// ${m /* a */}`} */`}</obj>", 'h("obj", {}, `/* ${`// ${m /* a */}`} */`)', "comment characters in a template"],
  ["<obj>{m}{/[/*]/.test(n)}{/\\/*[*/]/}</obj>", 'h("obj", {}, m, /[/*]/.test(n), /\\/*[*/]/)', "comment characters in a regex child"],
  ["<obj a={m} b={/[/*]/} {...n} {.../[//]/} />", 'h("obj", Object.assign({}, {a: m, b: /[/*]/}, n, /[//]/))', "comment characters in a regex attribute"],
  ["<obj>{/* a */ m / n /* b */}{m /* a *// n}</obj>", 'h("obj", {}, /* a */ m / n /* b */, m /* a *// n)', "a division beside a comment"],
  ["<obj a={m} b={<label />}>{n}{<label />}</obj>", 'h("obj", {a: m, b: h("label", {})}, n, h("label", {}))', "an element first in braces that follow a value"],
]) {
  let actual;
  try {
    actual = transformJsx(input);
    new vm.Script(`(${actual})`);
  } catch (e) {
    failures.push([what, JSON.stringify(expected), `${e.message}, from ${JSON.stringify(actual)}`]);
    continue;
  }
  if (actual === expected && actual.split("\n").length === input.split("\n").length) passed++;
  else failures.push([what, JSON.stringify(expected), JSON.stringify(actual)]);
}

// Shapes an element can take over several lines. In each, a name like m1 is a
// value or a piece of text the transform keeps, and it has to come out on the
// line it went in on. The names are looked up while the output runs, so the line
// is also checked as the engine reports it in a stack, which is what a person
// reading the board's log sees. So is the line of a throw after the element.
{
  const shapes = {
    "a spread in the middle": "<obj m1={m2} {...m3}\n  m4={m5}\n  m6={m7}\n  m8={m9}\n/>",
    "a spread first": "<obj\n  {...m1}\n  m2={m3}\n  m4={m5}\n/>",
    "a spread last": "<obj\n  m1={m2}\n  m3={m4}\n  {...m5}\n/>",
    "a spread alone": "<obj\n\n  {...m1}\n\n/>",
    "several spreads": "<obj m1={m2}\n  m3={m4}\n  {...m5}\n  m6={m7}\n  m8\n  {...m9}\n  {...m10} m11={m12}\n  m13={m14}>\n  {m15}\n</obj>",
    "a spread of a multi-line expression": "<obj {...{\n  a: m1,\n  b: m2,\n}}\n  m3={m4}\n  m5={m6} />",
    "a line break before the dots of a spread": "<obj {\n  ...m1}\n  m2={m3} />",
    "a line break after the dots of a spread": "<obj {...\n  m1\n  }\n  m2={m3} />",
    "a bare attribute on its own line": "<obj\n  m1\n  m2\n  m3={m4} />",
    "a line break before =": "<obj m1\n  ={m2} m3\n  =\"m4\" m5={m6} />",
    "a line break after =": "<obj m1=\n  {m2} m3=\n  \"m4\" m5=\n  <label m6={m7} /> m8={m9} />",
    "a line break after = beside a spread": "<obj {...m1} m2=\n  {m3} m4=\n  \"m5\" m6=\n  <label m7={m8} /> m9={m10} />",
    "comments around =": "<obj m1 /* x\n  */ = // x\n  {m2} m3=/* x\n\n  */\"m4\" // x\n  m5 // x\n  m6={m7} />",
    "a line that starts with an operator": "<obj m1={m2\n  / m3\n  <m4} m5={(m6)\n  /m7}>\n  {m8\n  <m9}\n  {[0][0] // x\n  / m10}\n</obj>",
    "a line break inside the braces of a value": "<obj m1={\n  m2\n} m3={m4} />",
    "a quoted value over several lines": "<obj m1=\"m2\n  x\n  x\" m3={m4}\n  m5='m6\n  x'\n/>",
    "a quoted value over several lines beside a spread": "<obj {...m1} m2=\"m3\n  x\" m4={m5}\n  m6={m7} {...m8} />",
    "a template literal as a value": "<obj m1={`m2\n  m3 ${m4\n  } m5\n`} m6={m7}\n  {...m8} m9={`\n  ${<label\n    m10={m11} />}`} m12={m13} />",
    "an element inside a value": "<obj m1={() => 0} m2={m3 && <Row {...m4}\n    m5={m6}\n    m7={m8}>\n    m9\n  </Row>} m10={m11}\n  m12={m13} />",
    "an element inside a spread": "<obj {...{ a: <Row\n    {...m1}\n    m2={m3}\n  /> }}\n  m4={m5} />",
    "comments between attributes": "<obj // x\n  /* x\n     x */ m1={m2} /* x */\n  // x\n  {...m3} /* x\n  */ m4={m5}\n  // x\n  m6={m7}\n  // x\n/>",
    "comments inside values": "<obj m1={/* x\n  */ m2 // x\n  } {...m3 /* x\n  */} m4={ // x\n  m5} m6={m7} />",
    "a comment as a child": "<obj>\n  {/* x\n      x */}\n  {m1}{/* x\n  */}{m2}\n  {/* x */}\n</obj>",
    "// comments as children": "<obj>{// x\n  }\n  {m1 // x\n  }{// x\n  m2}\n  x {// x\n  } m3\n  <b />{// x\n  }\n</obj>",
    "comments in spreads": "<obj {/* x\n  */ .../* x\n  */ m1 // x\n  } m2={m3}>\n  {/* x\n  */ ...[m4] // x\n  }{m5}\n</obj>",
    "text over several lines": "<label>\n\n  m1\n  x {m2} m3\n  x\n  {m4}\n  m5\n</label>",
    "text on the line of the tag": "<label>m1\n  x\n  <b>m2</b> m3\n</label>",
    "children after a spread": "<obj {...m1}\n  m2={m3}\n>\n  <label m4={m5} />\n\n  {[1].map(() => (\n    <label {...m6}\n      m7={m8}\n      m9={m10} />\n  ))}\n  {\n    m11\n  }\n</obj>",
    "a fragment": "<>\n  <label\n    m1={m2} />\n  m3\n  <>\n    {m4}\n  </>\n</>",
    "an empty element over two lines": "<obj\n>\n</obj>",
    "a line break inside the closing tag": "<obj>{m1}</obj\n\n>",
    "a dotted name": "<ui.Row\n  {...m1}\n  m2={m3}\n  m4={m5}\n/>",
  };

  const linesOf = text => {
    const at = {};
    text.split("\n").forEach((line, k) => { for (const m of line.match(/\bm\d+\b/g) ?? []) at[m] = k + 1; });
    return at;
  };
  const reported = e => Number(/shape\.jsx:(\d+)/.exec(e.stack)?.[1]);
  const show = at => Object.entries(at).map(([m, line]) => `${m}:${line}`).join(" ");

  for (const [what, shape] of Object.entries(shapes)) {
    for (const eol of ["\n", "\r\n"]) {
      const src = `const a = 1;
const el = ${shape};
throw new Error("after");
`.split("\n").join(eol);
      const out = transformJsx(src);
      const want = linesOf(src);
      const wrong = [];

      if (out.split("\n").length !== src.split("\n").length) {
        wrong.push(`${out.split("\n").length} lines for ${src.split("\n").length}`);
      }
      if (show(linesOf(out)) !== show(want)) wrong.push(`in the output: ${show(linesOf(out))}`);

      const scope = { h: () => ({}), Fragment: 0, Row: 0, ui: {} };
      for (const m of Object.keys(want)) {
        Object.defineProperty(scope, m, { get() {
          const line = reported(new Error());
          if (line !== want[m]) wrong.push(`${m} runs on line ${line}`);
          return {};
        } });
      }
      const after = src.split("\n").findIndex(line => line.startsWith("throw")) + 1;
      try {
        vm.runInNewContext(out, scope, { filename: "shape.jsx" });
      } catch (e) {
        if (e.message !== "after" || reported(e) !== after) wrong.push(`${e.message} thrown on line ${reported(e)}, not ${after}`);
      }

      if (wrong.length) failures.push([`line numbers: ${what}${eol === "\n" ? "" : ", CRLF"}`, show(want), wrong.join("; ")]);
      else passed++;
    }
  }
}

// The shapes above are the ones somebody thought of. These are the ones in use.
{
  const files = execFileSync("git", ["ls-files", "*.jsx"], { encoding: "utf8" }).split("\n").filter(Boolean);
  if (!files.length) failures.push(["line counts of the .jsx sources", "at least one file", "none"]);
  for (const file of files) {
    const src = readFileSync(file, "utf8");
    const want = src.split("\n").length, got = transformJsx(src, file).split("\n").length;
    if (want === got) passed++;
    else failures.push([`line count of ${file}`, `${want} lines`, `${got} lines`]);
  }
}

// ---------------------------------------------------------------- errors

throws(`<obj>`, "an unclosed element is an error");
throws(`<obj></label>`, "a mismatched closing tag is an error");
throws(`<obj a= />`, "an attribute with no value is an error");
throws(`<obj a={} />`, "an attribute with an empty {} is an error");

// The whole message. The line is the one the empty braces open on, or the one the
// dots of an empty spread are on.
for (const [input, expected] of [
  ["<obj\n  a={} />", "x.jsx:2: attribute a has an empty {}"],
  ["<obj\n  a={/* b */} />", "x.jsx:2: attribute a has an empty {}"],
  ["<obj\n  a={// b\n  /* c */\n  } />", "x.jsx:2: attribute a has an empty {}"],
  ["<obj\n  {...} />", "x.jsx:2: <obj> has an empty {...}"],
  ["<obj\n  {.../* b */} />", "x.jsx:2: <obj> has an empty {...}"],
  ["<obj {// b\n  ...// c\n  } />", "x.jsx:2: <obj> has an empty {...}"],
  ["<obj\n  {/* b */} />", "x.jsx:2: only {...spread} is allowed in an attribute position"],
  ["<obj>\n  {...}\n</obj>", "x.jsx:2: <obj> has an empty {...}"],
  ["<obj>{// b\n  ...// c\n  }</obj>", "x.jsx:2: <obj> has an empty {...}"],
  ["<obj a={/* b */", "x.jsx:1: unterminated {} in attribute a"],
  ["x = 1;\nyield<b;", 'x.jsx:2: unexpected ";" in <b>'],
  ["<obj\n  a=/* b */ />", 'x.jsx:2: attribute a needs a "string" or a {value}'],
  ["<obj\n  a /* b", "x.jsx:2: unterminated <obj>"],
  ["<obj></obj /* b", "x.jsx:1: unterminated closing tag for <obj>"],
  ["<obj>{`${b", "x.jsx:1: unterminated ${ } in a template literal"],
  ["<obj>{/* b */", "x.jsx:1: unterminated {} in children"],
  ["<obj>{/* b }</obj>", "x.jsx:1: unterminated {} in children"],
]) {
  let actual = "no error";
  try { transformJsx(input, "x.jsx"); } catch (e) { actual = e.message; }
  if (actual === expected) passed++;
  else failures.push([`the error for ${JSON.stringify(input)}`, expected, actual]);
}

// ---------------------------------------------------------------- report

if (failures.length) {
  for (const [what, expected, actual] of failures) {
    console.error(`FAIL  ${what}`);
    console.error(`      expected: ${expected}`);
    console.error(`      actual:   ${actual}`);
  }
  console.error(`\n${failures.length} failed, ${passed} passed`);
  process.exit(1);
}
console.log(`ok — ${passed} JSX transform tests passed`);
