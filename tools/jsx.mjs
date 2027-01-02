// jsx.mjs — turn JSX into h() calls, with no dependencies.
//
// The board runs plain ES2023 that QuickJS can parse, so JSX has to be gone
// before a script is pushed. Babel and esbuild both do this well and both cost
// an npm tree; CI here runs `node --check` and one script, and that is worth
// keeping. This is the transform, and only the transform:
//
//   <label text="hi" />              -> h("label", {text: "hi"})
//   <Row a={1} {...rest}>x</Row>     -> h(Row, Object.assign({a: 1}, rest), "x")
//   <>{a}{b}</>                      -> h(Fragment, {}, a, b)
//
// Lowercase names become strings (the runtime reads them as `lv` maker names);
// anything capitalised or dotted stays an expression, so it resolves to the
// component of that name in scope. That is JSX's own rule.
//
// Line numbers are preserved: the output has as many newlines as the source, and
// each name, value and child is on the line where it starts in the source, so a
// stack trace from the board points at the right line of the .jsx. A quoted
// attribute or a run of text that spans lines becomes one string, on the line of
// its first character that is kept. The punctuation the transform adds is not
// placed: the `)` that ends a call follows the last thing in it, not the line of
// the closing tag.
//
// What it does not do: entity escapes (&amp;), namespaced attributes
// (xlink:href), or TypeScript. The scanner tells a regular expression from a
// division, and an element from a comparison, by what comes before the `/` or the
// `<`, and these it can get wrong. After a variable named yield or await, a `/`
// starts a regular expression and a `<` directly before a name starts an element:
// put the variable in parentheses. So it is with one named of that starts a line,
// when no semicolon ends the statement before it. After a `}`, both are operators
// on the same line and start a statement on a later one, whatever the `}` closes,
// and a line break in a comment counts. After the last name in a list like
// `let a, b`, when it has no value, both are operators on a later line too: end the
// list with a semicolon. A `/` with no other after it on its line is never taken for
// a regular expression.
//
// scanJs() reads plain JavaScript by the same rules, for the other tools.

// tools/widget-props.mjs reads props through the same parser: `onElement`, when
// given, is called with { name, attrs: [{ name, line, expr }], spread, line, parent,
// within } for each element, where `expr` is the code of the attribute's value. A
// spread is not in `attrs`, since the names it carries are not in the source, but
// `spread` says that there is one. `within` is the element whose children this one is
// written among, inside braces or not and through any fragment, as it was given to
// `onElement`, or null, and `parent` its name. `onText` is called with { line, parent,
// within, code } for text among an element's children, where `code` is null, and for
// each `{…}` there, where it is the expression.

const ID_START = /[A-Za-z_$]/;
const ID_CHAR = /[A-Za-z0-9_$]/;
// What a word in the code is made of: any alphabet, so that the end of a longer
// name is never taken for a keyword. A name can have escapes in it, a keyword cannot.
const WORD = /(?:[\p{ID_Continue}$]|\\u(?:[\da-fA-F]{4}|\{[\da-fA-F]+\}))+/uy;
// A number takes its dots with it, so that the word after `1.` is no property.
const NUMBER = /(?:\d[\d_]*\.?[\d_]*(?:[eE][-+]?\d+)?|\.\d[\d_]*(?:[eE][-+]?\d+)?)[\p{ID_Continue}$]*/uy;
// It cannot span lines, so a `/` that nothing closes on its own line is an operator.
const REGEX = /\/(?:\\.|\[(?:\\.|[^\]\\\n\r\u2028\u2029])*\]|[^/[\\\n\r\u2028\u2029])+\/[\w$]*/y;
// What ends a line, and a comment that starts with // before it. A CR and an LF
// together are one.
const LINE_END = /\r\n|[\n\r\u2028\u2029]/;
const OPERATOR = />>>=|\.\.\.|[=!]==|\*\*=|<<=|>>=|>>>|&&=|\|\|=|\?\?=|=>|[=!<>]=|&&|\|\||\?\?|\?\.(?!\d)|\+\+|--|\*\*|[-+*/%&|^]=|<<|>>|[^]/y;

// After one of these, a `<` starts JSX and a `/` starts a regex. After an
// identifier, number, string, `)` or `]`, both are operators instead, on the same
// line or a later one, since JavaScript puts no semicolon before either.
const EXPR_AFTER = new Set([
  "", "(", "[", "{", ",", ";", ":", "=", "+", "-", "*", "/", "%", "!", "&",
  "|", "^", "~", "?", "<", ">", "...",
]);
const EXPR_KEYWORDS = new Set([
  "return", "case", "in", "of", "typeof", "instanceof", "new", "delete", "void",
  "do", "else", "yield", "await", "throw", "default", "debugger",
  "extends",
]);
// A name on the same line as one of these is a label, and a line break ends the
// statement, with a label or without.
const JUMP_KEYWORDS = new Set(["break", "continue"]);
// A statement follows the parentheses after one of these, not an operator.
const HEAD_KEYWORDS = new Set(["if", "while", "for", "with"]);
// A name follows one of these.
const DECLARE_KEYWORDS = new Set(["let", "var", "const"]);
// The ones in EXPR_KEYWORDS that can be a name.
const CONTEXTUAL = new Set(["of", "yield", "await"]);

// The lines of `text`, as Node counts them in a stack trace.
export const splitLines = text => text.split(LINE_END);

// Where `src` first has a line break that the board does not read as Node does, as
// { line, column, message }, or null. Both push.ps1 and the upload protocol drop a CR,
// which puts what follows a // comment into it. To QuickJS a // comment takes the U+2028
// or U+2029 that ends it along, so the `x` in `return // c` with an `x` on the next line
// is returned, and it does not count one in a comment or a string as a line, so stack
// traces would be off from there on.
export function findOddLineEnd(src) {
  const at = src.search(/\r(?!\n)|[\u2028\u2029]/);
  if (at < 0) return null;
  const lines = splitLines(src.slice(0, at));
  const code = src.charCodeAt(at).toString(16).toUpperCase().padStart(4, "0");
  return {
    line: lines.length,
    column: lines.at(-1).length + 1,
    message: `line break U+${code} in the source.\n` +
             `  The board does not read it as Node does. End the line with \\n, or write \\u${code} in a string.`,
  };
}

export function transformJsx(src, file = "<input>", onElement = null, onText = null) {
  return reader(src, { file, onElement, onText })(null);
}

// Reads plain JavaScript by the same rules, for the tools that need its tokens. Calls
// `onToken` with { kind, from, to, sub } for each, where `kind` is "comment", "string",
// "template", "regex", "number", "word" or "operator" (any other character is one of
// its own), `from` and `to` are offsets and `sub` counts the template substitutions it
// is inside. The `${` and the `}` of each substitution are a "substitution", inside it
// themselves. A word also has `property`, whether it follows a `.`, a `?.` or a `#` and so
// names no variable. A template comes after the tokens in its substitutions, with
// `pieces`, the [from, to] of its own text around them. Source that does not parse is read to its end
// without an error. With `firstGroup`, stops once the first bracket opened is closed.
export function scanJs(src, onToken, firstGroup = false) {
  reader(src, { onToken })(null, firstGroup);
}

// `src` with a space in place of each comment, or a line break for one that has one.
export function stripComments(src) {
  let out = "";
  let at = 0;
  scanJs(src, ({ kind, from, to }) => {
    if (kind !== "comment") return;
    out += src.slice(at, from) + (LINE_END.test(src.slice(from, to)) ? "\n" : " ");
    at = to;
  });
  return out + src.slice(at);
}

// Returns the function that reads code: it copies the source with the JSX in it
// transformed. When there is an `onToken` the source is plain JavaScript, where a `<`
// is always an operator.
function reader(src, { file, onElement, onText, onToken }) {
  let i = 0;
  let sub = 0;         // how many template substitutions `i` is inside
  const n = src.length;
  let lastTok = "";    // last significant character, "x" for a word or a literal,
                       // "end" for one that no operator can follow
  let lastWord = "";   // the word lastTok stands for, unless it names a property
  let lineBreak = false;   // whether a line has ended since lastTok
  let holder = null;   // the element whose children are being read, as onElement is given it

  const lineAt = at => splitLines(src.slice(0, at)).length;

  const fail = msg => {
    throw new Error(`${file}:${lineAt(i)}: ${msg}`);
  };

  const token = (kind, from, more) => onToken?.({ kind, from, to: i, sub, ...more });

  // The text a sticky pattern matches at `i`, or "".
  const match = pattern => {
    pattern.lastIndex = i;
    return pattern.exec(src)?.[0] ?? "";
  };

  // Whether a line break here ends the statement. A `}` most likely closed a block.
  const endsWithLine = () => lastTok === "}" || lastTok === "end" || JUMP_KEYWORDS.has(lastWord);

  // Whether what came before needs an expression after it, wherever the lines end.
  const operandNext = () => EXPR_AFTER.has(lastTok) || EXPR_KEYWORDS.has(lastWord);

  const exprPos = () => operandNext() || (lineBreak && endsWithLine());

  // Remembers a character, or an operator, that is not part of a word.
  const note = ch => {
    if (LINE_END.test(ch)) lineBreak = true;
    if (/\s/.test(ch)) return;
    lastWord = "";
    lastTok = ch;
    lineBreak = false;
  };

  const readWord = word => {
    const from = i;
    i += word.length;
    const property = lastTok === "." || lastTok === "#";   // x.return, this.#in
    const label = JUMP_KEYWORDS.has(lastWord) && !lineBreak;
    // A keyword that cannot be a name follows a variable called let.
    const declared = DECLARE_KEYWORDS.has(lastWord) && (!EXPR_KEYWORDS.has(word) || CONTEXTUAL.has(word));
    // The keyword of comes after a name or a pattern, so where an operand goes it is a variable.
    const variable = word === "of" && operandNext();
    if (label || declared || variable || property) lastWord = "";
    else if (lastWord !== "for") lastWord = word;   // only await can follow a for
    lastTok = label || declared ? "end" : "x";
    lineBreak = false;
    token("word", from, { property });
    return word;
  };

  // ------------------------------------------------------------ literals

  const readString = () => {
    const from = i;
    const q = src[i];
    let out = src[i++];
    while (i < n) {
      const c = src[i];
      out += c;
      i++;
      if (c === "\\") { out += src[i]; i++; continue; }
      if (c === q) break;
    }
    // import "x" and import y from "x" are whole statements.
    lastTok = lastWord === "import" || lastWord === "from" ? "end" : "x";
    lastWord = "";
    token("string", from);
    return out;
  };

  const readTemplate = () => {
    const from = i;
    let out = src[i++];   // `
    const pieces = [];
    let piece = i;
    while (i < n) {
      const c = src[i];
      if (c === "\\") { out += c + src[i + 1]; i += 2; continue; }
      if (c === "`") { pieces.push([piece, i]); out += c; i++; break; }
      if (c === "$" && src[i + 1] === "{") {
        pieces.push([piece, i]);
        out += "${";
        i += 2;
        sub++;
        token("substitution", i - 2);
        const save = [lastTok, lastWord];
        lastTok = "{"; lastWord = "";
        out += readCode("}");
        [lastTok, lastWord] = save;
        if (src[i] !== "}" && !onToken) fail("unterminated ${ } in a template literal");
        out += "}";
        i++;
        token("substitution", i - 1);
        sub--;
        piece = i;
        continue;
      }
      out += c;
      i++;
    }
    lastTok = "x"; lastWord = "";
    token("template", from, { pieces });
    return out;
  };

  // A regular expression or a number.
  const readValue = (kind, text) => {
    const from = i;
    i += text.length;
    lastTok = "x"; lastWord = "";
    token(kind, from);
    return text;
  };

  // ------------------------------------------------------------ code

  // Copies source, transforming any JSX it meets, until `close` is reached at
  // nesting depth zero (or EOF when close is null). With `firstGroup`, stops after the
  // bracket that takes the nesting back to zero.
  const readCode = (close, firstGroup = false) => {
    let out = "";
    let depth = 0;
    const heads = [];   // for each open `(`, whether it follows a HEAD_KEYWORD
    while (i < n) {
      const c = src[i];
      const from = i;
      if (close && depth === 0 && c === close) break;

      if (c === '"' || c === "'") { out += readString(); continue; }
      if (c === "`") { out += readTemplate(); continue; }
      if (c === "/" && src[i + 1] === "/") {
        while (i < n && !LINE_END.test(src[i])) out += src[i++];
        token("comment", from);
        continue;
      }
      if (c === "/" && src[i + 1] === "*") {
        out += "/*"; i += 2;
        while (i < n && !(src[i] === "*" && src[i + 1] === "/")) {
          if (LINE_END.test(src[i])) lineBreak = true;
          out += src[i++];
        }
        out += "*/"; i += 2;
        token("comment", from);
        continue;
      }
      const regex = c === "/" && exprPos() && match(REGEX);
      if (regex) { out += readValue("regex", regex); continue; }
      if (c === "<" && !onToken && exprPos() && ID_START.test(src[i + 1] || "") ) {
        out += readElement();
        lastTok = ")"; lastWord = "";
        continue;
      }
      if (c === "<" && !onToken && exprPos() && src[i + 1] === ">") {
        out += readElement();
        lastTok = ")"; lastWord = "";
        continue;
      }

      if (/\s/.test(c)) { note(c); out += c; i++; continue; }
      const number = match(NUMBER);
      if (number) { out += readValue("number", number); continue; }
      const word = match(WORD);
      if (word) { out += readWord(word); continue; }

      const op = match(OPERATOR);
      out += op;
      i += op.length;
      token("operator", from);
      if (op === "++" || op === "--") {
        // In front of its operand, or after one, which then ends the expression.
        note(lineBreak || exprPos() ? c : "x");
        continue;
      }

      if (c === "(") heads.push(HEAD_KEYWORDS.has(lastWord));
      if (c === "(" || c === "[" || c === "{") depth++;
      else if (c === ")" || c === "]" || c === "}") depth--;
      note(c === ")" && heads.pop() ? ";" : op === "..." ? op : op.at(-1));
      if (firstGroup && depth === 0 && (c === ")" || c === "]" || c === "}")) break;
    }
    return out;
  };

  // ------------------------------------------------------------ JSX

  const skipSpace = () => { while (i < n && /\s/.test(src[i])) i++; };

  // Around attributes and inside braces, a comment is a comment, in both forms. A
  // bare one among the children is text, per JSX, so this is only used there once a
  // brace is open. Skipped rather than emitted; lineUp() makes up for the newlines
  // it spanned.
  const skipSpaceAndComments = () => {
    for (;;) {
      skipSpace();
      if (src[i] === "/" && src[i + 1] === "/") {
        while (i < n && !LINE_END.test(src[i])) i++;
        continue;
      }
      if (src[i] === "/" && src[i + 1] === "*") {
        i += 2;
        while (i < n && !(src[i] === "*" && src[i + 1] === "/")) i++;
        i += 2;
        continue;
      }
      return;
    }
  };

  // Whether nothing but space and comments is left before the `}`. It only looks:
  // `i` stays where it is. No literal can be mistaken for a comment here, since the
  // look ends at the first character of the expression, and none starts with // or /*.
  const bracesAreEmpty = () => {
    const at = i;
    skipSpaceAndComments();
    const empty = src[i] === "}";
    i = at;
    return empty;
  };

  // Whether the braces hold a spread with nothing to spread. Leaves `i` after the
  // dots when they do, for the error, and where it was when they do not.
  const spreadIsEmpty = () => {
    const at = i;
    skipSpaceAndComments();
    if (src.startsWith("...", i)) {
      i += 3;
      if (bracesAreEmpty()) return true;
    }
    i = at;
    return false;
  };

  // The expression in a pair of braces, up to the `}`. What came before the braces
  // says nothing about how it starts, so a `/` or a `<` there is never an operator.
  // Its comments are kept. One that starts with // cannot swallow what the transform
  // writes next, because the newline that ends it is before the `}` and is kept too.
  const readBraces = () => {
    lastTok = "{";
    return readCode("}");
  };

  const readName = () => {
    let name = "";
    while (i < n && (ID_CHAR.test(src[i]) || src[i] === "." || src[i] === "-")) name += src[i++];
    return name;
  };

  const newlinesIn = (text, from, to) => splitLines(text.slice(from, to)).length - 1;

  // <a>...</a> or <a/> or <>...</>. Returns the h(...) call.
  //
  // Every attribute, value and child keeps the offset it was read from, and the
  // call is written once they are all known, each piece moved down to its own
  // line by lineUp(). So nothing that is skipped while reading (a comment, the
  // space around a brace, a newline that became \n in a string) has to be
  // accounted for where it is skipped. Putting the newlines back between the
  // pieces rather than all at the end also keeps generated lines short, which
  // matters on the way to the board: the host refuses a serial line past 4 KB and
  // push.ps1 paces per line.
  const readElement = () => {
    const start = i;
    const within = holder;
    holder = null;   // an element in an attribute is nobody's child
    i++;   // <
    const name = src[i] === ">" ? "" : readName();
    if (!name && src[i] !== ">") fail("expected an element name after <");

    const attrs = [];
    const named = [];
    let spread = false;
    let selfClosing = false;

    if (name) {
      for (;;) {
        // `/>` is checked before comments: all three start with a slash, and
        // only the next character tells them apart.
        skipSpace();
        if (src[i] === "/" && src[i + 1] === ">") { selfClosing = true; i += 2; break; }
        skipSpaceAndComments();
        if (i >= n) fail(`unterminated <${name}>`);
        if (src[i] === "/" && src[i + 1] === ">") { selfClosing = true; i += 2; break; }
        if (src[i] === ">") { i++; break; }

        if (src[i] === "{") {
          i++;
          if (spreadIsEmpty()) fail(`<${name}> has an empty {...}`);
          skipSpaceAndComments();
          if (src.slice(i, i + 3) !== "...") fail("only {...spread} is allowed in an attribute position");
          i += 3;
          const at = i;
          const expr = readBraces();
          if (src[i] !== "}") fail("unterminated {...spread}");
          i++;
          attrs.push({ spread: true, at, expr: tidy(expr) });
          spread = true;
          continue;
        }

        const at = i;
        const line = onElement && lineAt(i);
        const attr = readName();
        if (!attr) fail(`unexpected "${src[i]}" in <${name}>`);
        const told = { name: attr, line, expr: "true" };
        named.push(told);
        skipSpaceAndComments();
        if (src[i] !== "=") { attrs.push({ name: attr, at, expr: "true", exprAt: at }); continue; }
        i++;
        skipSpaceAndComments();
        if (src[i] === '"' || src[i] === "'") {
          const exprAt = i;
          attrs.push({ name: attr, at, expr: told.expr = JSON.stringify(readString().slice(1, -1)), exprAt });
        } else if (src[i] === "{") {
          const exprAt = ++i;
          if (bracesAreEmpty()) fail(`attribute ${attr} has an empty {}`);
          const expr = readBraces();
          if (src[i] !== "}") fail(`unterminated {} in attribute ${attr}`);
          i++;
          attrs.push({ name: attr, at, expr: told.expr = tidy(expr), exprAt });
        } else if (src[i] === "<") {
          const exprAt = i;
          attrs.push({ name: attr, at, expr: told.expr = readElement(), exprAt });
        } else {
          fail(`attribute ${attr} needs a "string" or a {value}`);
        }
      }
    } else {
      i++;   // the > of <>
    }
    const element = { name, attrs: named, spread, line: lineAt(start), parent: within?.name ?? null, within };
    onElement?.(element);

    holder = name ? element : within;
    const kids = selfClosing ? [] : readChildren(name);
    holder = within;

    const type = !name ? "Fragment"
               : /^[a-z]/.test(name) && !name.includes(".") ? JSON.stringify(name)
               : name;

    let out = `h(${type}, `;
    // Moves the output down to the line that offset `at` is on in the source, or
    // writes `gap` when it is there already.
    const lineUp = (at, gap) => {
      out += "\n".repeat(newlinesIn(src, start, at) - newlinesIn(out, 0, out.length)) || gap;
    };
    const writeProp = a => {
      out += `${propKey(a.name)}:`;
      lineUp(a.exprAt, " ");
      out += a.expr;
    };

    if (!spread) {
      out += "{";
      attrs.forEach((a, k) => {
        if (k) out += ",";
        lineUp(a.at, k ? " " : "");
        writeProp(a);
      });
      out += "}";
    } else {
      // Object.assign rather than object spread: the merge order is the same,
      // and one call is cheaper than building an intermediate object per
      // spread on an engine where every allocation is PSRAM.
      out += "Object.assign({}";
      let open = false;   // inside the {…} that a run of plain attributes shares
      for (const a of attrs) {
        if (a.spread && open) { out += "}"; open = false; }
        out += ",";
        lineUp(a.at, " ");
        if (a.spread) { out += a.expr; continue; }
        if (!open) { out += "{"; open = true; }
        writeProp(a);
      }
      out += open ? "})" : ")";
    }

    for (const kid of kids) {
      out += ",";
      lineUp(kid.at, " ");
      out += kid.code;
    }
    out += ")";
    // What is left (newlines after the last child, or inside the closing tag)
    // goes on the end, so that the code after the element is on its line too.
    lineUp(i, "");
    return out;
  };

  // Trims spaces and tabs but never newlines: dropping a leading one would put
  // what follows it on an earlier line.
  const tidy = s2 => s2.replace(/^[ 	]+/, "").replace(/[ 	]+$/, "");

  const propKey = name => (/^[A-Za-z_$][A-Za-z0-9_$]*$/.test(name) ? name : JSON.stringify(name));

  const readChildren = name => {
    const kids = [];
    let text = "";

    const flushText = () => {
      const t = squashJsxText(text);
      const at = i - text.trimStart().length;
      text = "";
      if (!t) return;
      onText?.({ line: lineAt(at), parent: holder?.name ?? null, within: holder, code: null });
      kids.push({ code: JSON.stringify(t), at });
    };

    for (;;) {
      if (i >= n) fail(`unterminated <${name || ""}>`);

      if (src[i] === "<" && src[i + 1] === "/") {
        flushText();
        i += 2;
        skipSpaceAndComments();
        const close = src[i] === ">" ? "" : readName();
        skipSpaceAndComments();
        if (src[i] !== ">") fail(`unterminated closing tag for <${name}>`);
        i++;
        if (close !== name) fail(`<${name}> is closed by </${close}>`);
        return kids;
      }
      if (src[i] === "<") {
        flushText();
        const at = i;
        kids.push({ code: readElement(), at });
        continue;
      }
      if (src[i] === "{") {
        flushText();
        const at = i;
        i++;
        // {/* a comment */} is a comment, not a child.
        const empty = bracesAreEmpty();
        if (spreadIsEmpty()) fail(`<${name}> has an empty {...}`);
        const expr = readBraces();
        if (src[i] !== "}") fail("unterminated {} in children");
        i++;
        if (!empty) {
          onText?.({ line: lineAt(at), parent: holder?.name ?? null, within: holder, code: expr });
          kids.push({ code: tidy(expr), at });
        }
        continue;
      }
      text += src[i++];
    }
  };

  return readCode;
}

// JSX text rules: a line that is only whitespace disappears, leading and
// trailing indentation goes, and what is left joins with single spaces. So an
// element indented over three lines is one string, not one with the source's
// newlines baked into it.
function squashJsxText(text) {
  const lines = splitLines(text);
  const kept = [];
  for (let k = 0; k < lines.length; k++) {
    let line = lines[k];
    if (k > 0) line = line.replace(/^\s+/, "");
    if (k < lines.length - 1) line = line.replace(/\s+$/, "");
    if (line) kept.push(line);
  }
  return kept.join(" ");
}
