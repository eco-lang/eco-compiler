// Records JavaScript's answers for the JSONTestSuite parsing corpus (test_parsing/, MIT, LICENSE), which
// test/kernel/JsonKernelTest.cpp (J8) replays against the native parser and writer.
//
// Each file's bytes are decoded as node decodes UTF-8 (an invalid sequence becomes U+FFFD), as a host or
// `File.read` would hand them to an Elm program as a String; that text is given to JSON.parse. One line per
// file, sorted: the name, a tab, the input's UTF-16 units in hex, a tab, then either REJECT or the hex of
// the UTF-8 bytes of JSON.stringify(JSON.parse(text)).
//
//     node test/json-test-suite/record.js > test/json-test-suite/expected.tsv
"use strict";
const fs = require("fs");
const path = require("path");
const dir = path.join(__dirname, "test_parsing");
const hex16 = (s) => Array.from({ length: s.length }, (_, i) => s.charCodeAt(i).toString(16).padStart(4, "0")).join("");
const lines = [];
for (const name of fs.readdirSync(dir).sort()) {
    const text = fs.readFileSync(path.join(dir, name)).toString("utf8");
    let out;
    try {
        out = Buffer.from(JSON.stringify(JSON.parse(text)), "utf8").toString("hex");
    } catch (e) {
        out = "REJECT";
    }
    lines.push(name + "\t" + hex16(text) + "\t" + out);
}
process.stdout.write(lines.join("\n") + "\n");
