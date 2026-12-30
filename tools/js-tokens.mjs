// js-tokens.mjs — every keyword and punctuator of JavaScript, for the tests that go
// through all of them.

import { readFileSync } from "node:fs";

// The keywords as the engine lists them, so that a new one has to be dealt with.
const atoms = readFileSync("firmware/quickjs-ng/src/quickjs-atom.h", "utf8").split("/* empty string */")[0];
export const KEYWORDS = [...atoms.matchAll(/^DEF\(\w+, "(\w+)"\)/gm)].map(m => m[1]);
if (KEYWORDS.length <= 40) throw new Error(`only ${KEYWORDS.length} keywords found in quickjs-atom.h`);

export const PUNCTUATORS = `{ } ( ) [ ] . ... ; , < > <= >= == != === !== + - * / % ** ++ -- << >> >>> & | ^ ! ~ && || ?? ? ?. :
  = += -= *= /= %= **= <<= >>= >>>= &= |= ^= &&= ||= ??= => # @`.split(/\s+/);
