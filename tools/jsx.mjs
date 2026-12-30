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
// `<`, and these it can get wrong. After a variable named of, yield or await, a `/`
// starts a regular expression and a `<` directly before a name starts an element:
// put the variable in parentheses. After a `}`, both are operators on the same line
// and start a statement on a later one, whatever the `}` closes. After the last name
// in a list like `let a, b`, when it has no value, both are operators on a later
// line too: end the list with a semicolon.

// tools/widget-props.mjs reads props through the same parser: `onElement`, when
// given, is called with { name, attrs: [{ name, line }], line, parent } for each
// element. A spread is not in `attrs`, since the names it carries are not in the
// source. `parent` is the name of the element whose children this one is written
// among, inside braces or not and through any fragment, or null. `onText` is called
// with { line, parent, code } for text among an element's children, where `code` is
// null, and for each `{…}` there, where it is the expression.

const ID_START = /[A-Za-z_$]/;
const ID_CHAR = /[A-Za-z0-9_$]/;
// What a word in the code is made of: any alphabet, so that the end of a longer
// name is never taken for a keyword.
const WORD_CHAR = /[\p{ID_Continue}$]/u;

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
]);
// A name on the same line as one of these is a label, and a line break ends the
// statement, with a label or without.
const JUMP_KEYWORDS = new Set(["break", "continue"]);
// A statement follows the parentheses after one of these, not an operator.
const HEAD_KEYWORDS = new Set(["if", "while", "for", "with"]);

export function transformJsx(src, file = "<input>", onElement = null, onText = null) {
  let i = 0;
  const n = src.length;
  let lastTok = "";    // last significant character, "x" for a word or a literal,
                       // "end" for one that no operator can follow
  let lastWord = "";   // the word lastTok stands for, unless it names a property
  let lineBreak = false;   // whether a line has ended since lastTok
  let holder = null;   // the element whose children are being read

  const lineAt = at => src.slice(0, at).split("\n").length;

  const fail = msg => {
    throw new Error(`${file}:${lineAt(i)}: ${msg}`);
  };

  // Whether a line break here ends the statement. A `}` most likely closed a block.
  const endsWithLine = () => lastTok === "}" || lastTok === "end" || JUMP_KEYWORDS.has(lastWord);

  const exprPos = () => EXPR_AFTER.has(lastTok) || EXPR_KEYWORDS.has(lastWord) ||
                        (lineBreak && endsWithLine());

  // Remembers a character, or an operator, that is not part of a word.
  const note = ch => {
    if (ch === "\n") lineBreak = true;
    if (/\s/.test(ch)) return;
    lastWord = "";
    lastTok = ch;
    lineBreak = false;
  };

  const readWord = () => {
    let word = "";
    while (i < n && WORD_CHAR.test(src[i])) word += src[i++];
    const label = JUMP_KEYWORDS.has(lastWord) && !lineBreak;
    const declared = lastWord === "let" || lastWord === "var";
    if (label || declared || lastTok === "." || lastTok === "#") lastWord = "";   // x.return, this.#in
    else if (lastWord !== "for") lastWord = word;   // only await can follow a for
    lastTok = label || declared ? "end" : "x";
    lineBreak = false;
    return word;
  };

  // ------------------------------------------------------------ literals

  const readString = () => {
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
    return out;
  };

  const readTemplate = () => {
    let out = src[i++];   // `
    while (i < n) {
      const c = src[i];
      if (c === "\\") { out += c + src[i + 1]; i += 2; continue; }
      if (c === "`") { out += c; i++; break; }
      if (c === "$" && src[i + 1] === "{") {
        out += "${";
        i += 2;
        const save = [lastTok, lastWord];
        lastTok = "{"; lastWord = "";
        out += readCode("}");
        [lastTok, lastWord] = save;
        if (src[i] !== "}") fail("unterminated ${ } in a template literal");
        out += "}";
        i++;
        continue;
      }
      out += c;
      i++;
    }
    lastTok = "x"; lastWord = "";
    return out;
  };

  const readRegex = () => {
    let out = src[i++];   // /
    let inClass = false;
    while (i < n) {
      const c = src[i];
      out += c;
      i++;
      if (c === "\\") { out += src[i]; i++; continue; }
      if (c === "[") inClass = true;
      else if (c === "]") inClass = false;
      else if (c === "/" && !inClass) break;
    }
    while (i < n && ID_CHAR.test(src[i])) out += src[i++];
    lastTok = "x"; lastWord = "";
    return out;
  };

  // ------------------------------------------------------------ code

  // Copies source, transforming any JSX it meets, until `close` is reached at
  // nesting depth zero (or EOF when close is null).
  const readCode = close => {
    let out = "";
    let depth = 0;
    const heads = [];   // for each open `(`, whether it follows a HEAD_KEYWORD
    while (i < n) {
      const c = src[i];
      if (close && depth === 0 && c === close) break;

      if (c === '"' || c === "'") { out += readString(); continue; }
      if (c === "`") { out += readTemplate(); continue; }
      if (c === "/" && src[i + 1] === "/") {
        while (i < n && src[i] !== "\n") out += src[i++];
        continue;
      }
      if (c === "/" && src[i + 1] === "*") {
        out += "/*"; i += 2;
        while (i < n && !(src[i] === "*" && src[i + 1] === "/")) {
          if (src[i] === "\n") lineBreak = true;
          out += src[i++];
        }
        out += "*/"; i += 2;
        continue;
      }
      if (c === "/" && exprPos()) { out += readRegex(); continue; }
      if (c === "<" && exprPos() && ID_START.test(src[i + 1] || "") ) {
        out += readElement();
        lastTok = ")"; lastWord = "";
        continue;
      }
      if (c === "<" && exprPos() && src[i + 1] === ">") {
        out += readElement();
        lastTok = ")"; lastWord = "";
        continue;
      }

      if (WORD_CHAR.test(c)) { out += readWord(); continue; }
      if (src.startsWith("...", i)) { out += "..."; i += 3; note("..."); continue; }
      if ((c === "+" || c === "-") && src[i + 1] === c) {
        // In front of its operand, or after one, which then ends the expression.
        const prefix = lineBreak || exprPos();
        out += c + c; i += 2;
        note(prefix ? c : "x");
        continue;
      }

      if (c === "(") heads.push(HEAD_KEYWORDS.has(lastWord));
      if (c === "(" || c === "[" || c === "{") depth++;
      else if (c === ")" || c === "]" || c === "}") depth--;
      note(c === ")" && heads.pop() ? ";" : c);
      out += c;
      i++;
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
        while (i < n && src[i] !== "\n") i++;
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

  const newlinesIn = (text, from, to) => {
    let k = 0;
    for (let p = from; p < to; p++) if (text[p] === "\n") k++;
    return k;
  };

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
    const parent = holder;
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
        named.push({ name: attr, line });
        skipSpaceAndComments();
        if (src[i] !== "=") { attrs.push({ name: attr, at, expr: "true", exprAt: at }); continue; }
        i++;
        skipSpaceAndComments();
        if (src[i] === '"' || src[i] === "'") {
          const exprAt = i;
          attrs.push({ name: attr, at, expr: JSON.stringify(readString().slice(1, -1)), exprAt });
        } else if (src[i] === "{") {
          const exprAt = ++i;
          if (bracesAreEmpty()) fail(`attribute ${attr} has an empty {}`);
          const expr = readBraces();
          if (src[i] !== "}") fail(`unterminated {} in attribute ${attr}`);
          i++;
          attrs.push({ name: attr, at, expr: tidy(expr), exprAt });
        } else if (src[i] === "<") {
          const exprAt = i;
          attrs.push({ name: attr, at, expr: readElement(), exprAt });
        } else {
          fail(`attribute ${attr} needs a "string" or a {value}`);
        }
      }
    } else {
      i++;   // the > of <>
    }
    onElement?.({ name, attrs: named, line: lineAt(start), parent });

    holder = name || parent;
    const kids = selfClosing ? [] : readChildren(name);
    holder = parent;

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
      onText?.({ line: lineAt(at), parent: holder, code: null });
      kids.push({ code: JSON.stringify(t), at });
    };

    for (;;) {
      if (i >= n) fail(`unterminated <${name || ""}>`);

      if (src[i] === "<" && src[i + 1] === "/") {
        flushText();
        i += 2;
        const close = src[i] === ">" ? "" : readName();
        skipSpace();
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
          onText?.({ line: lineAt(at), parent: holder, code: expr });
          kids.push({ code: tidy(expr), at });
        }
        continue;
      }
      text += src[i++];
    }
  };

  return readCode(null);
}

// JSX text rules: a line that is only whitespace disappears, leading and
// trailing indentation goes, and what is left joins with single spaces. So an
// element indented over three lines is one string, not one with the source's
// newlines baked into it.
function squashJsxText(text) {
  const lines = text.split("\n");
  const kept = [];
  for (let k = 0; k < lines.length; k++) {
    let line = lines[k];
    if (k > 0) line = line.replace(/^\s+/, "");
    if (k < lines.length - 1) line = line.replace(/\s+$/, "");
    if (line) kept.push(line);
  }
  return kept.join(" ");
}
