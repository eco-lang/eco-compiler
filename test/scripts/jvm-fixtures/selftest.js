// selftest.js — `run-jvm-fixtures.js --self-test` (plans/jvm-phase2-07-mlir-fixtures.md step 2):
//   1. unit cases of the RUN-line parser (runlines.js) and the ordered matcher (checks.js), taken
//      from the semantics documented in CodegenIsolatedTest.hpp and CheckPatterns.hpp;
//   2. the manifest: exactly one row per `.mlir` file, every row well-formed, its `emits` column
//      equal to the file's RUN lines, a run row's lines runnable for its kind (A: jit lines without
//      native flags; B: `not` lines), kind A exactly the files with a jit line;
//   3. the C++ comparison: jvm-fixtures/fixture-dump.cpp, compiled with c++ against the native
//      harness's own code (parseRunLines & co. copied verbatim out of CodegenIsolatedTest.hpp, and
//      CheckPatterns.hpp), and dumpFixture() below must print identical records for EVERY fixture:
//      the parsed RUN lines, each line's patterns, and the ordered verdict (diagnostic text included)
//      against the fixture's own text, the empty output, the patterns' own text in order and
//      reversed, and every output the last runner invocation saved (<build>/test-jvm/fixtures/
//      outputs/: JVM program output and eco-jvmc diagnostics) plus two mutations of each (lines
//      reversed, last non-empty line dropped).
'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const R = require('./runlines');
const K = require('./checks');
const M = require('./manifest');

let failures = 0, count = 0;
function check(name, cond, detail) {
    count++;
    if (!cond) { failures++; console.log('  FAIL ' + name + (detail !== undefined ? ': ' + detail : '')); }
}
function eq(name, got, want) {
    const g = JSON.stringify(got), w = JSON.stringify(want);
    check(name, g === w, 'got ' + g + ', want ' + w);
}
function throws(name, fn, re) {
    try { fn(); } catch (e) { check(name, re.test(e.message), 'threw "' + e.message + '"'); return; }
    check(name, false, 'did not throw');
}

// Every unit case's source (and output) is also fed to the C++ comparison as a synthetic fixture,
// so the expectations below are checked against the native code too, not only against this file.
const synthetic = [];

function runLineCases() {
    const one = (l) => { synthetic.push({ src: l + '\n', out: '' }); return R.parseRunLines(l + '\n')[0]; };
    const r = one('// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s');
    eq('jit line', [r.emitMode, r.expectFail, r.prefixes], ['jit', false, ['CHECK']]);
    eq('default emit', one('// RUN: %ecoc %s | %FileCheck %s').emitMode, 'mlir-llvm');
    const n = one('  // RUN: not --crash env A=1 B=2 %ecoc %s -forbid-primitive-boxes -emit=jit | %FileCheck %s --check-prefixes=JIT,X');
    eq('not --crash env args prefixes', [n.expectFail, n.expectCrash, n.env, n.ecocArgs, n.prefixes],
        [true, true, ['A=1', 'B=2'], ['-forbid-primitive-boxes'], ['JIT', 'X']]);
    eq('trailing comma in prefixes', one('// RUN: %ecoc %s | %FileCheck %s --check-prefixes=A,').prefixes, ['A']);
    throws('empty prefix', () => one('// RUN: %ecoc %s | %FileCheck %s --check-prefixes=A,,B'), /empty check prefix/);
    throws('no pipe', () => one('// RUN: %ecoc %s'), /no `\| %FileCheck %s`/);
    throws('two pipes', () => one('// RUN: %ecoc %s | a | %FileCheck %s'), /more than one pipe/);
    throws('not ecoc', () => one('// RUN: mlir-opt %s | %FileCheck %s'), /expected %ecoc/);
    throws('redirect', () => one('// RUN: %ecoc %s 2>/dev/null | %FileCheck %s'), /unknown token/);
    throws('input not %s', () => one('// RUN: %ecoc x.mlir | %FileCheck %s'), /ecoc input is not %s/);
    throws('FileCheck option', () => one('// RUN: %ecoc %s | %FileCheck %s --match-full-lines'), /unsupported FileCheck option/);
    const none = R.parseRunLines('module {}\n');
    eq('no RUN line: implicit line without prefixes', [none.length, none[0].implicit, none[0].prefixes], [1, true, []]);
    eq('RUN not at line start is ignored', R.parseRunLines('x // RUN: bad\n')[0].implicit, true);
    eq('UNSETENV', R.unsetEnvNames('// UNSETENV: A B\nfoo // UNSETENV: C\n'), ['A', 'B', 'C']);
    eq('XFAIL anywhere', R.isExpectedFail('x // XFAIL: y\n'), true);
}

function matcherCases() {
    const v = (src, out, prefixes = ['CHECK']) => {
        synthetic.push({ src: '// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefixes=' + prefixes.join(',') + '\n' + src, out });
        return K.verifyPatternsOrdered(out, K.extractCheckPatternsForPrefixes(src, prefixes));
    };
    eq('in order', v('// CHECK: a\n// CHECK: b\n', 'a\nb\n'), '');
    eq('out of order', v('// CHECK: b\n// CHECK: a\n', 'a\nb\n'),
        'Missing pattern: a -- out of order: it only matches at output line 1, outside the allowed window (output lines 2..3)');
    eq('same line continues after the match', v('// CHECK: a\n// CHECK: a\n', 'aa\n'), '');
    eq('a repeated pattern needs two occurrences', v('// CHECK: a\n// CHECK: a\n', 'a\n'),
        'Missing pattern: a -- out of order: it only matches at output line 1, outside the allowed window (output lines 1..2)');
    eq('NOT anywhere', v('// CHECK: a\n// CHECK-NOT: z\n', 'z\na\n'), 'Unexpected pattern (CHECK-NOT): z');
    eq('NEXT', v('// CHECK: a\n// CHECK-NEXT: b\n', 'a\nb\n'), '');
    eq('NEXT not adjacent', v('// CHECK: a\n// CHECK-NEXT: b\n', 'a\nx\nb\n'),
        'Missing pattern: a (with 1 CHECK-SAME/CHECK-NEXT continuation(s)) -- the first match of the base pattern (output line 1) fails a CHECK-SAME/CHECK-NEXT continuation');
    eq('NEXT uses the first base match only', v('// CHECK: a\n// CHECK-NEXT: b\n', 'a\nx\na\nb\n'),
        'Missing pattern: a (with 1 CHECK-SAME/CHECK-NEXT continuation(s)) -- the first match of the base pattern (output line 1) fails a CHECK-SAME/CHECK-NEXT continuation');
    eq('SAME after the match', v('// CHECK: a\n// CHECK-SAME: b\n', 'ba\n'),
        'Missing pattern: a (with 1 CHECK-SAME/CHECK-NEXT continuation(s)) -- the first match of the base pattern (output line 1) fails a CHECK-SAME/CHECK-NEXT continuation');
    eq('DAG any order', v('// CHECK-DAG: b\n// CHECK-DAG: a\n// CHECK: c\n', 'a\nb\nc\n'), '');
    eq('DAG no overlap', v('// CHECK-DAG: a\n// CHECK-DAG: a\n', 'a\n'), 'Missing pattern (CHECK-DAG): a -- the first match of the base pattern (output line 1) fails a CHECK-SAME/CHECK-NEXT continuation');
    eq('LABEL blocks', v('// CHECK-LABEL: f\n// CHECK: x\n// CHECK-LABEL: g\n// CHECK: y\n', 'f\ny\ng\nx\n'),
        'Missing pattern: x -- out of order: it only matches at output line 4, outside the allowed window (output lines 1..3) (in the block of CHECK-LABEL: f)');
    eq('regex', v('// CHECK: n={{[0-9]+}};\n', 'n=42;\n'), '');
    eq('regex ^ at a later line start', v('// CHECK: a\n// CHECK: {{^}}b\n', 'a\nb\n'), '');
    eq('regex ^ not after the cursor mid-line', v('// CHECK: a\n// CHECK: {{^}}b\n', 'ab\n'),
        'Missing pattern: {{^}}b');
    eq('regex $ at line end', v('// CHECK: {{a$}}\n', 'ab\na\n'), '');
    eq('regex . does not cross lines', v('// CHECK: a{{.}}b\n', 'a\nb\n'), 'Missing pattern: a{{.}}b');
    eq('prefixes: first family wins, file order', v('// JIT: b\n// CHECK: a\n', 'b\na\n', ['CHECK', 'JIT']), '');
    eq('other prefixes are not read', v('// IR: zz\n// JIT: a\n', 'a\n', ['JIT']), '');
    synthetic.push({ src: '// RUN: %ecoc %s | %FileCheck %s --check-prefix=JIT\n// JIT-COUNT-2: a\n', out: 'a\n' });
    throws('unknown variant', () => K.extractCheckPatternsForPrefixes('// JIT-COUNT-2: a\n', ['JIT']), /unsupported CHECK variant in test file: \/\/ JIT-COUNT-2:/);
    eq('no directive', K.checkRunOutput({ prefixes: ['NOPE'] }, '// CHECK: a\n', 'a'), 'no directive for check prefix(es) of this RUN line');
}

function manifestCases(o) {
    const { rows, errors } = M.readManifest(o.manifest);
    for (const e of errors) check('manifest format', false, e);
    const files = M.fixtureFiles(o.repoRoot);
    const byKey = new Map();
    for (const r of rows) {
        const key = r.suite + '/' + r.file;
        check('one row per file: ' + key, !byKey.has(key), 'duplicate row');
        byKey.set(key, r);
        const e = M.rowErrors(r);
        check('row ' + key, !e.length, e.join('; '));
    }
    for (const f of files) check('manifest row for ' + f, byKey.has(f), 'missing: classify the new fixture');
    for (const k of byKey.keys()) check('file for row ' + k, files.includes(k), 'no such file');
    for (const f of files) {
        const r = byKey.get(f);
        if (!r) continue;
        const content = fs.readFileSync(path.join(o.repoRoot, 'test', f), 'latin1');
        let runs;
        try { runs = R.parseRunLines(content); } catch (e) { check('RUN lines of ' + f, r.status === 'out', e.message); continue; }
        eq('emits column of ' + f, r.emits, runs.map(R.shape).join(','));
        const hasJit = runs.some((x) => x.emitMode === 'jit');
        if (r.suite === 'codegen' || r.suite === 'span-codegen') check('kind A iff a jit line: ' + f, (r.kind === 'A') === hasJit, 'kind ' + r.kind);
        if (r.status !== 'run') continue;
        const idx = r.runs.split(',').map(Number);
        check('runs of ' + f + ' exist', idx.every((i) => i >= 1 && i <= runs.length), r.runs);
        const lines = idx.map((i) => runs[i - 1]).filter(Boolean);
        const lerr = require('../run-jvm-fixtures').lineErrors(r, lines);
        check('runs of ' + f + ' fit kind ' + r.kind, !lerr.length, lerr.join('; '));
        if (r.kind === 'A') {
            const runnable = runs.filter((x) => x.emitMode === 'jit' && !x.ecocArgs.length && !x.expectCrash).map((x) => x.index);
            check('a kind-A run row runs every runnable jit line: ' + f, runnable.join(',') === r.runs, 'runs ' + r.runs + ', runnable ' + runnable.join(','));
            const skipped = runs.filter((x) => !idx.includes(x.index));
            if (skipped.length) check('a mixed row says what it does not run: ' + f, /not run/.test(r.note), 'note: ' + r.note);
        }
        if (r.kind === 'B') check('a kind-B run row runs every line: ' + f, r.runs === runs.map((x) => x.index).join(','), r.runs);
    }
    return { rows, files };
}

// --- C++ comparison --------------------------------------------------------------------------------

function esc(s) {
    let o = '';
    for (let i = 0; i < s.length; i++) {
        const c = s.charCodeAt(i);
        if (s[i] === '\\') o += '\\\\';
        else if (c < 0x20 || c >= 0x7f) o += '\\x' + (c & 0xff).toString(16).padStart(2, '0');
        else o += s[i];
    }
    return o;
}

// The JS twin of fixture-dump.cpp dumpFixture().
function dumpFixture(file, outs) {
    const content = fs.readFileSync(file, 'latin1');
    const lines = ['FILE ' + esc(file), 'XFAIL ' + (R.isExpectedFail(content) ? 1 : 0)];
    for (const n of R.unsetEnvNames(content)) lines.push('UNSET ' + esc(n));
    let runs;
    try { runs = R.parseRunLines(content); } catch (e) { lines.push('RUNERR ' + esc(e.message)); return lines; }
    const texts = outs.map(([name, f]) => [name, fs.readFileSync(f, 'latin1')]);
    runs.forEach((r, i) => {
        lines.push('RUN ' + (i + 1) + ' ' + (r.expectFail ? 1 : 0) + ' ' + (r.expectCrash ? 1 : 0) + ' ' +
            (R.runsInProcess(r, content) ? 1 : 0) + ' ' + esc(r.emitMode) + ' env=' + esc(r.env.join(';')) +
            ' args=' + esc(r.ecocArgs.join(';')) + ' prefixes=' + esc(r.prefixes.join(';')));
    });
    runs.forEach((r, i) => {
        if (!r.prefixes.length) return;
        let ps;
        try { ps = K.extractCheckPatternsForPrefixes(content, r.prefixes); } catch (e) {
            lines.push('PERR ' + (i + 1) + ' ' + esc(e.message));
            return;
        }
        for (const p of ps) {
            lines.push('P ' + (i + 1) + ' ' + (p.negated ? 1 : 0) + ' ' + p.kind + ' ' + esc(p.pattern) +
                p.continuations.map((c) => ' ' + (c.kind === 'same' ? '&' : '/') + esc(c.pattern)).join(''));
        }
        for (const [name, text] of [['src', content], ['empty', ''], ...texts]) {
            const d = ps.length ? K.verifyPatternsOrdered(text, ps) : 'no directive';
            lines.push('V ' + (i + 1) + ' ' + esc(name) + ' ' + esc(d));
        }
    });
    return lines;
}

// The native header: parseRunLines & co., copied verbatim from CodegenIsolatedTest.hpp.
function nativeHeader(repoRoot) {
    const src = fs.readFileSync(path.join(repoRoot, 'test', 'codegen', 'CodegenIsolatedTest.hpp'), 'utf8');
    const cut = (from, to) => {
        const a = src.indexOf(from), b = src.indexOf(to, a + 1);
        if (a < 0 || b < 0) throw new Error('CodegenIsolatedTest.hpp changed: cannot find "' + from + '" .. "' + to + '"; update selftest.js');
        return src.slice(a, b);
    };
    return [
        '// Generated by test/scripts/jvm-fixtures/selftest.js from test/codegen/CodegenIsolatedTest.hpp. Do not edit.',
        '#pragma once',
        '#include "CheckPatterns.hpp"',
        '#include <cstdlib>', '#include <sstream>', '#include <stdexcept>', '#include <string>', '#include <vector>',
        'namespace CodegenIsolatedTest {',
        cut('/// One `// RUN:` line', '// CheckPattern / extractCheckPatterns'),
        cut('/// The `// UNSETENV: NAME...` names', '/// Check `output` against'),
        cut('/// Should this RUN line run in-process', '/**\n * Run a JIT RUN line'),
        '}  // namespace CodegenIsolatedTest', '',
    ].join('\n');
}

function buildDriver(o) {
    const dir = path.join(o.out, 'tools');
    fs.mkdirSync(dir, { recursive: true });
    const hdr = nativeHeader(o.repoRoot);
    const hdrFile = path.join(dir, 'fixture-dump-native.hpp');
    if (!fs.existsSync(hdrFile) || fs.readFileSync(hdrFile, 'utf8') !== hdr) fs.writeFileSync(hdrFile, hdr);
    const exe = path.join(dir, 'fixture-dump');
    const inputs = [hdrFile, path.join(__dirname, 'fixture-dump.cpp'), path.join(o.repoRoot, 'test', 'CheckPatterns.hpp')];
    const mt = (f) => { try { return fs.statSync(f).mtimeMs; } catch (e) { return -1; } };
    if (mt(exe) > Math.max(...inputs.map(mt))) return exe;
    const cxx = process.env.CXX || 'c++';
    const r = spawnSync(cxx, ['-std=c++20', '-O1', '-I', path.join(o.repoRoot, 'test'), '-I', dir,
        path.join(__dirname, 'fixture-dump.cpp'), '-o', exe + '.tmp'], { encoding: 'utf8' });
    if (r.status !== 0) throw new Error(cxx + ' failed to build fixture-dump:\n' + r.stdout + r.stderr);
    fs.renameSync(exe + '.tmp', exe);
    return exe;
}

function mutations(text) {
    const lines = text.split('\n');
    const rev = lines.slice().reverse().join('\n');
    const ne = lines.map((l, i) => [l, i]).filter(([l]) => l.trim() !== '');
    const drop = ne.length ? lines.filter((_, i) => i !== ne[ne.length - 1][1]).join('\n') : text;
    return [['rev', rev], ['droplast', drop]];
}

function cppComparison(o, files) {
    const exe = buildDriver(o);
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'jvm-fixtures-selftest-'));
    const outDir = path.join(o.out, 'outputs');
    let saved = [];
    try { saved = fs.readdirSync(outDir); } catch (e) { /* no outputs yet */ }
    let input = '', js = [], nOut = 0;
    try {
        const synthFiles = synthetic.map((c, i) => {
            const p = path.join(tmp, 'synthetic-' + String(i).padStart(3, '0') + '.mlir');
            fs.writeFileSync(p, c.src, 'latin1');
            fs.writeFileSync(p + '.out', c.out, 'latin1');
            return p;
        });
        for (const f of [...files, ...synthFiles]) {
            const abs = path.isAbsolute(f) ? f : path.join(o.repoRoot, 'test', f);
            const content = fs.readFileSync(abs, 'latin1');
            const outs = [];
            const add = (name, text) => {
                const p = path.join(tmp, outs.length + '-' + f.replace(/\//g, '__'));
                fs.writeFileSync(p, text, 'latin1');
                outs.push([name, p]);
            };
            // The patterns' own text, in order and reversed (one per line, continuations after).
            let ps = [];
            try {
                const runs = R.parseRunLines(content);
                const pref = [...new Set(runs.flatMap((r) => r.prefixes))];
                if (pref.length) ps = K.extractCheckPatternsForPrefixes(content, pref);
            } catch (e) { /* reported by both dumps */ }
            const selfLines = [];
            for (const p of ps) { selfLines.push(p.pattern); for (const c of p.continuations) selfLines.push(c.pattern); }
            add('self', selfLines.join('\n') + '\n');
            add('selfrev', selfLines.slice().reverse().join('\n') + '\n');
            if (path.isAbsolute(f)) add('case', fs.readFileSync(f + '.out', 'latin1'));
            const stem = f.replace(/\//g, '__') + '.';
            for (const s of saved.filter((n) => n.startsWith(stem)).sort()) {
                const text = fs.readFileSync(path.join(outDir, s), 'latin1');
                const name = s.slice(stem.length);
                add(name, text);
                for (const [m, t] of mutations(text)) add(name + '~' + m, t);
                nOut++;
            }
            input += 'F\t' + abs + '\n' + outs.map(([n, p]) => 'O\t' + n + '\t' + p + '\n').join('');
            js.push(...dumpFixture(abs, outs));
        }
        const r = spawnSync(exe, [], { input: Buffer.from(input, 'latin1'), maxBuffer: 1 << 30 });
        if (r.status !== 0) throw new Error('fixture-dump failed: ' + r.stderr);
        const cpp = r.stdout.toString('latin1').split('\n');
        if (cpp[cpp.length - 1] === '') cpp.pop();
        let diffs = 0;
        const n = Math.max(cpp.length, js.length);
        let file = '';
        for (let i = 0; i < n; i++) {
            if (cpp[i] && cpp[i].startsWith('FILE ')) file = cpp[i].slice(5);
            if (cpp[i] !== js[i]) {
                if (diffs < 20) console.log('  DIFF ' + file + '\n    c++: ' + cpp[i] + '\n    js:  ' + js[i]);
                diffs++;
            }
        }
        const records = cpp.length;
        const verdicts = cpp.filter((l) => l.startsWith('V ')).length;
        const nonEmpty = cpp.filter((l) => l.startsWith('V ') && !/^V \d+ \S+ $/.test(l)).length;
        check('C++ and JS agree on every fixture', diffs === 0, diffs + ' differing records of ' + records);
        console.log('  compared ' + files.length + ' fixtures and ' + synthFiles.length + ' unit-case sources, ' + records + ' records, ' + verdicts +
            ' ordered verdicts (' + (verdicts - nonEmpty) + ' pass, ' + nonEmpty + ' fail), ' + nOut + ' saved runner outputs (+2 mutations each)');
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
}

async function main(o) {
    console.log('run-jvm-fixtures self-test');
    console.log('RUN-line parser cases');
    runLineCases();
    console.log('ordered matcher cases');
    matcherCases();
    console.log('manifest');
    const { rows, files } = manifestCases(o);
    console.log('  ' + rows.length + ' rows, ' + files.length + ' files');
    console.log('C++ comparison (fixture-dump.cpp against CodegenIsolatedTest.hpp + CheckPatterns.hpp)');
    try { cppComparison(o, files); } catch (e) { check('C++ comparison', false, e.message); }
    console.log((failures ? 'FAIL' : 'OK') + ': ' + (count - failures) + '/' + count + ' checks');
    return failures ? 1 : 0;
}

module.exports = { main, dumpFixture };
