// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The packed scripts against their sources, with the acorn parser that node itself carries (an internal module, hence
// --expose-internals): the same tokens, each with or without a newline before it as in the source (which decides
// automatic semicolon insertion, ECMA-262 12.10), and no comment but the licence comment.
// Use: node --expose-internals check_packed.js <web directory> <directory of the unpacked pages (check_web.py)>
"use strict";
const fs = require("fs");
const path = require("path");
const acorn = require("internal/deps/acorn/acorn/dist/acorn");

const [sources, packed] = process.argv.slice(2);
let checks = 0;
const fails = [];
function expect(ok, what) {
  checks++;
  if (!ok) fails.push(what);
}

function read(text) {
  const tokens = [], comments = [];
  let end = 0;
  const options = { ecmaVersion: "latest", sourceType: "script", onComment: comments,
    onToken: (t) => {
      // At the end of the text a semicolon is inserted with or without a newline (ECMA-262 12.10.1).
      if (t.type.label === "eof") return;
      tokens.push(JSON.stringify([t.type.label, String(t.value), /[\n\r\u2028\u2029]/.test(text.slice(end, t.start))]));
      end = t.end;
    } };
  acorn.parse(text, options);
  return { tokens, comments };
}

let total = 0;
const names = fs.readdirSync(sources).filter((n) => n.endsWith(".js")).sort();
expect(names.length > 0, "there are scripts");
for (const name of names) {
  const source = read(fs.readFileSync(path.join(sources, name), "utf8"));
  const shipped = read(fs.readFileSync(path.join(packed, name), "utf8"));
  total += source.tokens.length;
  // The first token: what stands before it is the licence comment in both.
  let i = 0;
  while (i < source.tokens.length && source.tokens[i] === shipped.tokens[i]) i++;
  expect(i === source.tokens.length && i === shipped.tokens.length,
    name + ": token " + i + " differs: " + source.tokens[i] + " / " + shipped.tokens[i]);
  expect(shipped.comments.length === 1 && shipped.comments[0].value.includes("Licensed under"),
    name + ": the licence comment is the only comment");
}

for (const what of fails) console.log("FAIL: " + what);
console.log("packed scripts: " + names.length + " files, " + total + " tokens, " + checks + " checks, " +
  fails.length + " failed");
process.exit(fails.length ? 1 : 0);
