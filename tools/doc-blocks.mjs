// The code blocks under a heading of a document, for the tests that run its examples.
//
//   docBlocks("docs/binding-api.md", "### Tapping or holding", "js")   // [code, ...]
//
// The heading is its whole line. What is under it goes on to the next one of its level or
// above. A heading that is not there, or has no such block, throws and is named.

import { readFileSync } from "node:fs";

export function docBlocks(file, heading, lang) {
  const lines = readFileSync(file, "utf8").split(/\r?\n/), at = lines.indexOf(heading);
  if (at < 0) throw new Error(`${file} has no heading "${heading}"`);
  const level = heading.indexOf(" "), blocks = [];
  let open = null;
  for (const line of lines.slice(at + 1)) {
    if (open) {
      if (line === "```") { if (open.lang === lang) blocks.push(open.code); open = null; }
      else open.code += line + "\n";
    } else if (line.startsWith("```")) open = { lang: line.slice(3), code: "" };
    else if (/^#+ /.test(line) && line.indexOf(" ") <= level) break;
  }
  if (!blocks.length) throw new Error(`${file} has no ${lang} block under "${heading}"`);
  return blocks;
}
