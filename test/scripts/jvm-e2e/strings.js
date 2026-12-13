'use strict';
// The String check of the JVM E2E runner (--strings-check; plans/jvm-phase5-02-string-flip.md,
// step B; T-STR). A program run with -Deco.strings.check=<mode> -Deco.strings.check.file=<f>
// writes one line per java.lang.String it met as an Elm value (eco.runtime.StrCheck):
//   eco.strings.check: <JSON string of the text> <TAB> <eco.* frames, |-separated>
// A record whose text is a CONSTANT_String of the program's own classes (eco/program/**) is a
// literal of generated code, which stays a java.lang.String until eco-jvmc emits literal fields
// (H6); any other record is a producer that was missed, and fails the test (class `strings`).

const fs = require('fs');
const zlib = require('zlib');

const PREFIX = 'eco.strings.check: ';

// The records of a check file (missing file: none).
function readRecords(file) {
    let text;
    try { text = fs.readFileSync(file, 'utf8'); } catch (e) { return []; }
    const out = [];
    for (const line of text.split('\n')) {
        if (!line.startsWith(PREFIX)) continue;
        const rest = line.slice(PREFIX.length);
        const tab = rest.lastIndexOf('\t');
        let value;
        try { value = JSON.parse(tab >= 0 ? rest.slice(0, tab) : rest); } catch (e) { value = null; }
        out.push({ text: value, raw: tab >= 0 ? rest.slice(0, tab) : rest, frames: tab >= 0 ? rest.slice(tab + 1) : '' });
    }
    return out;
}

// Every entry of a zip file whose name passes `want`, as [name, Buffer] (stored or deflated).
function zipEntries(file, want) {
    const b = fs.readFileSync(file);
    let eocd = -1;
    for (let i = b.length - 22; i >= Math.max(0, b.length - 22 - 65535); i--) {
        if (b.readUInt32LE(i) === 0x06054b50) { eocd = i; break; }
    }
    if (eocd < 0) return [];
    const n = b.readUInt16LE(eocd + 10);
    let off = b.readUInt32LE(eocd + 16);
    const out = [];
    for (let k = 0; k < n && off + 46 <= b.length; k++) {
        if (b.readUInt32LE(off) !== 0x02014b50) break;
        const method = b.readUInt16LE(off + 10), csize = b.readUInt32LE(off + 20);
        const nlen = b.readUInt16LE(off + 28), xlen = b.readUInt16LE(off + 30), clen = b.readUInt16LE(off + 32);
        const local = b.readUInt32LE(off + 42);
        const name = b.toString('utf8', off + 46, off + 46 + nlen);
        if (want(name)) {
            const start = local + 30 + b.readUInt16LE(local + 26) + b.readUInt16LE(local + 28);
            const data = b.subarray(start, start + csize);
            out.push([name, method === 0 ? Buffer.from(data) : zlib.inflateRawSync(data)]);
        }
        off += 46 + nlen + xlen + clen;
    }
    return out;
}

// Modified UTF-8 (JVMS 4.4.7) to a JS string of the same UTF-16 units.
function modifiedUtf8(buf, start, end) {
    let s = '';
    let i = start;
    while (i < end) {
        const c = buf[i];
        let u;
        if (c < 0x80) { u = c; i += 1; }
        else if ((c & 0xE0) === 0xC0) { u = ((c & 0x1F) << 6) | (buf[i + 1] & 0x3F); i += 2; }
        else { u = ((c & 0x0F) << 12) | ((buf[i + 1] & 0x3F) << 6) | (buf[i + 2] & 0x3F); i += 3; }
        s += String.fromCharCode(u);
    }
    return s;
}

// The CONSTANT_String texts of one class file.
function classStrings(buf, into) {
    if (buf.length < 10 || buf.readUInt32BE(0) !== 0xCAFEBABE) return;
    const count = buf.readUInt16BE(8);
    const utf8 = new Map();
    const strings = [];
    let p = 10;
    for (let i = 1; i < count; i++) {
        const tag = buf[p];
        switch (tag) {
            case 1: { const len = buf.readUInt16BE(p + 1); utf8.set(i, [p + 3, p + 3 + len]); p += 3 + len; break; }
            case 3: case 4: p += 5; break;
            case 5: case 6: p += 9; i++; break;
            case 7: case 16: case 19: case 20: p += 3; break;
            case 8: strings.push(buf.readUInt16BE(p + 1)); p += 3; break;
            case 9: case 10: case 11: case 12: case 17: case 18: p += 5; break;
            case 15: p += 4; break;
            default: return; // unknown tag: stop (no literal is then recognised from this class)
        }
    }
    for (const k of strings) {
        const r = utf8.get(k);
        if (r) into.add(modifiedUtf8(buf, r[0], r[1]));
    }
}

const literalCache = new Map();

// The literal texts of a program jar's generated classes (eco/program/**), cached by path and mtime.
function jarLiterals(jar) {
    let key;
    try { key = jar + ' ' + fs.statSync(jar).mtimeMs; } catch (e) { return new Set(); }
    let set = literalCache.get(key);
    if (set) return set;
    set = new Set();
    try {
        for (const [, data] of zipEntries(jar, (n) => n.startsWith('eco/program/') && n.endsWith('.class'))) classStrings(data, set);
    } catch (e) { /* unreadable jar: no literals known */ }
    literalCache.set(key, set);
    return set;
}

// The check of one run: { literal: n, produced: [records] }.
function check(file, jar) {
    const recs = readRecords(file);
    if (!recs.length) return { literal: 0, produced: [] };
    const lits = jarLiterals(jar);
    const produced = recs.filter((r) => r.text === null || !lits.has(r.text));
    return { literal: recs.length - produced.length, produced };
}

// The first frame outside eco.runtime.Rt/Structural/Shapes and the String helpers: where the
// String was handed in.
function site(frames) {
    const fs_ = frames.split('|');
    const skip = /^eco\.runtime\.(Rt|Structural|Shapes|Families|StrCheck|Printer|EStrs)\.|^eco\.kernel\.elm\.Str\./;
    return fs_.find((f) => !skip.test(f)) || fs_[0] || '?';
}

// The summary over a run: text for the console and a TSV (test, kind, site, text, frames).
function summary(mode, tests, results) {
    let lit = 0, tested = 0;
    const bySite = new Map();
    const rows = ['# strings-check=' + mode, 'test\tkind\tsite\ttext\tframes'];
    for (const t of tests) {
        const r = results.get(t.id);
        if (!r || !r.strings) continue;
        tested++;
        lit += r.strings.literal;
        for (const p of r.strings.produced) {
            const s = site(p.frames);
            bySite.set(s, (bySite.get(s) || 0) + 1);
            rows.push([t.id, 'produced', s, p.raw, p.frames].join('\t'));
        }
    }
    const lines = ['String check (' + mode + '): ' + tested + ' runs checked, ' + lit + ' literal records (generated-code ldc), ' +
        [...bySite.values()].reduce((a, b) => a + b, 0) + ' records of missed producers'];
    for (const [s, n] of [...bySite.entries()].sort((a, b) => b[1] - a[1])) lines.push('  ' + String(n).padStart(5) + '  ' + s);
    return { text: lines.join('\n'), tsv: rows.join('\n') + '\n' };
}

module.exports = { PREFIX, readRecords, classStrings, modifiedUtf8, jarLiterals, check, site, summary };
