// selftest.js — `run-jvm-e2e.js --self-test`: the directive parser and matcher against cases
// derived from test/CheckPatterns.hpp (its documented semantics and the C++ code paths, including
// its edge cases), the failure classifier, and then a parse of every test source of the selected
// manifest gate with a census of the directive kinds found.
'use strict';

const fs = require('fs');
const path = require('path');
const D = require('./directives');
const C = require('./classify');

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
    try { fn(); } catch (e) {
        check(name, !re || re.test(e.message), 'threw "' + e.message + '", want ' + re);
        return;
    }
    check(name, false, 'did not throw');
}
const pats = (content) => D.extractCheckPatterns(content).map((p) =>
    (p.negated ? '!' : p.kind === 'check' ? '' : p.kind + ':') + p.pattern +
    p.continuations.map((c) => (c.kind === 'same' ? ' &' : ' /') + c.pattern).join(''));
const verify = (content, output) => D.verifyPatterns(output, D.extractCheckPatterns(content));

function parserCases() {
    eq('plain CHECK', pats('-- CHECK: x: 1\n'), ['x: 1']);
    eq('body trimmed both ends, CR dropped', pats('-- CHECK: \t a b \t\r\n'), ['a b']);
    eq('prefix found anywhere in the line', pats('foo -- CHECK: y\n'), ['y']);
    eq('empty body skipped', pats('-- CHECK:\n'), []);
    eq('all-blank body kept, as C++ trimCheckPattern leaves it', pats('-- CHECK: \n-- CHECK:  \t\n'), [' ', '  \t']);
    eq('CHECK-NOT', pats('-- CHECK-NOT: bad\n'), ['!bad']);
    eq('DAG and LABEL are positive', pats('-- CHECK-DAG: d\n-- CHECK-LABEL: l\n'), ['dag:d', 'label:l']);
    eq('NEXT and SAME continue the previous positive',
        pats('-- CHECK: a\n-- CHECK-SAME: b\n-- CHECK-NEXT: c\n-- CHECK-NEXT: d\n'), ['a &b /c /d']);
    eq('NEXT continues a DAG', pats('-- CHECK-DAG: a\n-- CHECK-NEXT: b\n'), ['dag:a /b']);
    eq('NEXT at file start is standalone', pats('-- CHECK-NEXT: a\n-- CHECK-SAME: b\n'), ['a &b']);
    eq('NEXT after NOT is standalone', pats('-- CHECK: a\n-- CHECK-NOT: n\n-- CHECK-NEXT: b\n'), ['a', '!n', 'b']);
    eq('an empty NOT does not reset the chain', pats('-- CHECK: a\n-- CHECK-NOT:\n-- CHECK-NEXT: b\n'), ['a /b']);
    eq('prose between keeps the chain', pats('-- CHECK: a\nfoo\n-- CHECK-NEXT: b\n'), ['a /b']);
    throws('unknown CHECK variant is an error', () => D.extractCheckPatterns('-- CHECK-COUNT-3: x\n'),
        /unsupported CHECK variant in test file: -- CHECK-COUNT-3:/);
    throws('unknown CHECK variant anywhere in the line', () => D.extractCheckPatterns('x -- CHECK-EMPTY: \n'),
        /CHECK-EMPTY/);
    eq('CHECK-<word> without a colon before blank is prose', pats('-- CHECK-like lines: are prose\n'), []);
    eq('CHECK-MLIR family is not a CHECK pattern', pats('-- CHECK-MLIR: eco.x\n-- CHECK-MLIR-NOT: eco.y\n'), []);
    eq('CHECK-MLIR family parsed with its own prefix',
        D.extractCheckPatterns('-- CHECK-MLIR: eco.x\n-- CHECK-MLIR-NOT: eco.y\n', '-- CHECK-MLIR:', '-- CHECK-MLIR-NOT:')
            .map((p) => (p.negated ? '!' : '') + p.pattern), ['eco.x', '!eco.y']);
    eq('NOT wins over a CHECK on the same line (prefix order)', pats('-- CHECK: a -- CHECK-NOT: b\n'), ['!b']);
}

function matcherCases() {
    eq('substring, not whole line', verify('-- CHECK: x: 1\n', 'x: 10\n'), '');
    eq('unordered', verify('-- CHECK: b\n-- CHECK: a\n', 'a\nb\n'), '');
    eq('DAG/LABEL are plain CHECKs (unordered)', verify('-- CHECK-LABEL: b\n-- CHECK-DAG: a\n', 'a\nb\n'), '');
    eq('duplicates collapse', verify('-- CHECK: a\n-- CHECK: a\n', 'a\n'), '');
    eq('missing', verify('-- CHECK: zz\n', 'a\n'), 'Missing pattern: zz');
    eq('NOT absent', verify('-- CHECK-NOT: zz\n', 'a\n'), '');
    eq('NOT present anywhere', verify('-- CHECK: a\n-- CHECK-NOT: b\n', 'b\na\n'), 'Unexpected pattern (CHECK-NOT): b');
    eq('first failing directive in written order', verify('-- CHECK: x\n-- CHECK-NOT: a\n', 'a\n'), 'Missing pattern: x');
    eq('regex {{...}}', verify('-- CHECK: n: {{[0-9]+}}!\n', 'n: 123!\n'), '');
    eq('regex no match', verify('-- CHECK: n: {{[0-9]+}}!\n', 'n: x!\n'), 'Missing pattern: n: {{[0-9]+}}!');
    eq('literal part of a regex pattern is escaped', verify('-- CHECK: a.b{{c}}\n', 'axbc\n'), 'Missing pattern: a.b{{c}}');
    eq('literal part escaped, matches literally', verify('-- CHECK: (a.b){{c}}\n', '(a.b)c\n'), '');
    eq('without {{ a pattern is a plain substring', verify('-- CHECK: [1,2]\n', 'x: [1,2]\n'), '');
    eq('unmatched {{ is literal', verify('-- CHECK: a{{b\n', 'a{{b\n'), '');
    eq('malformed regex falls back to substring of the raw pattern', verify('-- CHECK: x{{(}}\n', 'x{{(}}\n'), '');
    eq('regex . does not cross a newline', verify('-- CHECK: a{{.}}b\n', 'a\nb\n'), 'Missing pattern: a{{.}}b');
    eq('regex ^ anchors at the output start only (no multiline)', verify('-- CHECK: {{^}}b\n', 'a\nb\n'),
        'Missing pattern: {{^}}b');
    eq('regex ^ at the start', verify('-- CHECK: {{^}}a\n', 'a\nb\n'), '');
    eq('POSIX class in brackets (std::regex ECMAScript)', verify('-- CHECK: {{[^[:space:]]+}}1\n', 'ab1\n'), '');
    eq('[] is empty and [^] any, as in std::regex', verify('-- CHECK: {{[^]a]}}z\n', 'ba]z\n'), '');
    // Byte semantics: the runner reads sources and output as latin1, so 'é' is two "characters".
    eq('regex . is one byte of UTF-8', verify('-- CHECK: a{{..}}b\n', Buffer.from('aéb').toString('latin1')), '');
    eq('regex . is not a whole multi-byte char', verify('-- CHECK: a{{.}}b\n', Buffer.from('aéb').toString('latin1')),
        'Missing pattern: a{{.}}b');
    eq('NEXT: next line', verify('-- CHECK: one\n-- CHECK-NEXT: two\n', 'one\ntwo\n'), '');
    eq('NEXT: not the next line', verify('-- CHECK: one\n-- CHECK-NEXT: two\n', 'one\nx\ntwo\n'),
        'Missing pattern: one (with 1 CHECK-SAME/CHECK-NEXT continuation(s))');
    eq('NEXT: retries later base occurrences', verify('-- CHECK: k\n-- CHECK-NEXT: v\n', 'k\nx\nk\nv\n'), '');
    eq('NEXT: past the last line', verify('-- CHECK: k\n-- CHECK-NEXT: v\n', 'k\n'),
        'Missing pattern: k (with 1 CHECK-SAME/CHECK-NEXT continuation(s))');
    eq('NEXT: two lines on', verify('-- CHECK: a\n-- CHECK-NEXT: b\n-- CHECK-NEXT: c\n', 'a\nb\nc\n'), '');
    eq('NEXT: CRLF output', verify('-- CHECK: a\n-- CHECK-NEXT: {{^b$}}\n', 'a\r\nb\r\n'), '');
    eq('NEXT: an empty next line exists', verify('-- CHECK: a\n-- CHECK-NEXT: {{^$}}\n', 'a\n\n'), '');
    eq('SAME: after the base match', verify('-- CHECK: a\n-- CHECK-SAME: c\n', 'a b c\n'), '');
    eq('SAME: before the base match fails', verify('-- CHECK: c\n-- CHECK-SAME: a\n', 'a b c\n'),
        'Missing pattern: c (with 1 CHECK-SAME/CHECK-NEXT continuation(s))');
    eq('SAME: other line fails', verify('-- CHECK: a\n-- CHECK-SAME: c\n', 'a\nc\n'),
        'Missing pattern: a (with 1 CHECK-SAME/CHECK-NEXT continuation(s))');
    eq('SAME then NEXT', verify('-- CHECK: a\n-- CHECK-SAME: b\n-- CHECK-NEXT: c\n', 'a b\nc\n'), '');
    eq('legacy Expected output', D.extractExpectedOutput('Expected output: "hi there"'), 'hi there');
    eq('empty pattern list passes', D.verifyPatterns('anything', []), '');
}

function processDirectiveCases() {
    const p = (c, o) => D.parseTest(c, o);
    eq('EXIT absent', p('-- CHECK: a\n').exit, null);
    eq('EXIT', p('-- EXIT: 1\n').exit, 1);
    eq('EXIT trimmed, first wins', p('-- EXIT:  3 \r\n-- EXIT: 4\n').exit, 3);
    eq('EXIT signed', p('-- EXIT: +2\n').exit, 2);
    throws('EXIT malformed', () => p('-- EXIT: 1x\n'), /malformed EXIT directive/);
    throws('EXIT empty', () => p('-- EXIT:\n'), /malformed EXIT directive/);
    eq('EXIT must start the line', p('x -- EXIT: 3\n').exit, null);
    eq('STDIN absent', p('').stdin, null);
    eq('STDIN escapes and concatenation', p('-- STDIN: a\\nb\n-- STDIN:c\\t\\\\\\q\n').stdin, 'a\nbc\t\\\\q');
    eq('STDIN keeps further spaces', p('-- STDIN:   x \n').stdin, '  x ');
    eq('STDIN-DELAY-MS', p('-- STDIN-DELAY-MS: 250\n').stdinDelay, 250);
    throws('STDIN-DELAY-MS malformed', () => p('-- STDIN-DELAY-MS: -1\n'), /malformed -- STDIN-DELAY-MS:/);
    eq('ENV', p('-- ENV: A=b=c\n-- ENV: B=\n').env, [['A', 'b=c'], ['B', '']]);
    throws('ENV malformed', () => p('-- ENV: NOEQ\n'), /malformed ENV directive/);
    throws('ENV name with $', () => p('-- ENV: A$=1\n'), /malformed ENV directive/);
    eq('UNSETENV', p('-- UNSETENV: A B\n-- UNSETENV: C\n').unset, ['A', 'B', 'C']);
    throws('UNSETENV empty', () => p('-- UNSETENV:  \n'), /empty UNSETENV/);
    throws('ENV and UNSETENV of one name', () => p('-- ENV: A=1\n-- UNSETENV: A\n'), /both name A/);
    eq('expandVars', D.expandVars('x${A}y$$z$', (n) => (n === 'A' ? '1' : undefined)), 'x1y$z$');
    throws('expandVars unknown', () => D.expandVars('${NOPE}', () => undefined), /not known/);
    eq('RLIMIT-FSIZE', p('-- RLIMIT-FSIZE: 4096\n').fsize, 4096);
    eq('BOXES parsed and ignored', p('-- BOXES: 0\n-- CHECK: a\n').patterns.length, 1);
    throws('BOXES malformed is still an error', () => p('-- BOXES: many\n'), /malformed -- BOXES:/);
    eq('native-only directives ignored', p('-- XFAIL-NATIVE: x\n-- XFAIL-BOXES: y\n-- TEXT-MLIR: z\n' +
        '-- SKIP-JS: j\n-- SKIP-AOT: a\n-- DIVERGENCE: d\n-- ELM: e\n-- CHECK-MLIR: eco.x\n-- CHECK: a\n').skip, null);
    eq('SKIP-JVM', p('-- SKIP-JVM: needs threads\n').skip, { cls: 'skip-jvm', reason: 'SKIP-JVM: needs threads' });
    throws('SKIP-JVM without reason', () => p('-- SKIP-JVM:  \n'), /SKIP-JVM: needs a reason/);
    eq('JS-ONLY skips', p('-- JS-ONLY: port payload\n').skip, { cls: 'js-only', reason: 'JS-ONLY: port payload' });
    eq('LINUX-ONLY on Linux runs', p('-- LINUX-ONLY: /dev/full\n', { platform: 'linux' }).skip, null);
    eq('LINUX-ONLY elsewhere skips', p('-- LINUX-ONLY:\n', { platform: 'darwin' }).skip,
        { cls: 'linux-only', reason: 'LINUX-ONLY: no reason given' });
    throws('unknown directive is an error', () => p('-- CHECKS: x\n'), /unknown directive -- CHECKS:/);
    throws('unknown directive is an error (2)', () => p('-- XFAIL-JVM: x\n'), /unknown directive -- XFAIL-JVM:/);
    eq('lowercase prose is not a directive', p('-- Note: x\n-- see: y\n').patterns, []);
    eq('FLAGS: the JSON, trimmed', p('-- FLAGS:  {"a":1} \r\n').flags, '{"a":1}');
    eq('FLAGS: the first line only', p('-- FLAGS: 1\n-- FLAGS: 2\n').flags, '1');
    eq('FLAGS: blank is no flags', p('-- FLAGS:   \n').flags, null);
    eq('FLAGS: absent', p('-- CHECK: x\n').flags, null);
    eq('FLAGS: must start a line', p('x -- FLAGS: 1\n').flags, null);
    eq('COMPILE-ERROR', p('-- COMPILE-ERROR: type mismatch\n-- CHECK: TYPE MISMATCH\n').compileError, 'type mismatch');
    throws('COMPILE-ERROR without CHECK', () => p('-- COMPILE-ERROR: x\n'), /needs CHECK lines/);
    eq('Expected output used without CHECKs', p('Expected output: "hi"\n').patterns.map((x) => x.pattern), ['hi']);
    eq('Expected output ignored with CHECKs', p('Expected output: "hi"\n-- CHECK: a\n').patterns.map((x) => x.pattern), ['a']);
}

function classifierCases() {
    const r = (o) => Object.assign({ code: 0, signal: null, timedOut: false, outputLimit: 0, output: '', timeoutSec: 60 }, o);
    eq('run ok', C.classifyRun(r({}), 0, false), null);
    eq('expected exit 1', C.classifyRun(r({ code: 1 }), 1, false), null);
    eq('timeout', C.classifyRun(r({ timedOut: true, code: null }), 0, false).cls, 'timeout');
    eq('signal', C.classifyRun(r({ signal: 'SIGSEGV', code: null }), 0, false).cls, 'signal');
    eq('output limit', C.classifyRun(r({ outputLimit: 10, code: null }), 0, false).cls, 'output-limit');
    eq('verify error', C.classifyRun(r({ code: 3, output: 'x\nException in thread "main" java.lang.VerifyError: Bad type\n' }), 0, false).cls, 'verify-error');
    eq('link error', C.classifyRun(r({ code: 3, output: 'java.lang.NoSuchMethodError: eco.kernel.elm.Basics.add\n' }), 0, false).cls, 'link-error');
    eq('link error behind an expected exit', C.classifyRun(r({ code: 1, output: 'java.lang.NoClassDefFoundError: Foo' }), 1, true).cls, 'link-error');
    eq('plain mismatch behind an expected exit', C.classifyRun(r({ code: 1, output: 'Debug.todo: x' }), 1, true), null);
    eq('launch error', C.classifyRun(r({ code: 1, output: 'Error: Could not find or load main class eco.program.Main\n' }), 0, false).cls, 'launch-error');
    eq('stack overflow', C.classifyRun(r({ code: 2 }), 0, false).cls, 'stack-overflow');
    eq('internal exception', C.classifyRun(r({ code: 3, output: 'java.lang.ClassCastException: a\n' }), 0, false).cls, 'internal-exception');
    eq('elm crash', C.classifyRun(r({ code: 1, output: 'Debug.todo: boom\n' }), 0, false).cls, 'elm-crash');
    eq('other exit', C.classifyRun(r({ code: 7 }), 0, false).cls, 'exit-code');
    eq('missing exit 1', C.classifyRun(r({ code: 0 }), 1, false).cls, 'exit-code');
    eq('lower ok', C.classifyLower(r({}), true), null);
    eq('lower error', C.classifyLower(r({ code: 1, output: 'error: x' }), false).cls, 'lower-error');
    eq('lower unsupported op', C.classifyLower(r({ code: 1, output: "eco-jvmc: unsupported op 'eco.tag_word'" }), false).cls, 'lower-unsupported');
    eq('lower crash', C.classifyLower(r({ code: null, signal: 'SIGABRT' }), false).cls, 'lower-crash');
    eq('lower timeout', C.classifyLower(r({ timedOut: true }), false).cls, 'lower-timeout');
    eq('lower no jar', C.classifyLower(r({}), false).cls, 'lower-no-jar');
    eq('match class', C.classifyMatch('Unexpected pattern (CHECK-NOT): x'), 'unexpected-pattern');
    eq('cell', C.cell('a\tb\nc'), 'a b c');
}

// Every source of the gate: parse it, count directive kinds (files using each and lines).
function corpusCensus(opts, readManifest) {
    const tests = readManifest(opts.manifest, opts.gate);
    const files = new Map(), lines = new Map();
    const errors = [];
    let withChecks = 0, noChecks = [];
    const stats = { exit: 0, stdin: 0, env: 0, skip: 0, flags: 0, compileError: 0, nextSame: 0 };
    for (const t of tests) {
        const src = path.join(opts.repoRoot, 'test', t.suite, 'src', t.name + '.elm');
        let content;
        try { content = fs.readFileSync(src, 'latin1'); } catch (e) { errors.push(t.id + ': cannot read ' + src); continue; }
        let d;
        try { d = D.parseTest(content); } catch (e) { errors.push(t.id + ': ' + e.message); continue; }
        const names = d.directiveNames;
        for (const n of new Set(names)) files.set(n, (files.get(n) || 0) + 1);
        for (const n of names) lines.set(n, (lines.get(n) || 0) + 1);
        if (d.patterns.length) withChecks++; else noChecks.push(t.id);
        if (d.exit !== null) stats.exit++;
        if (d.stdin !== null) stats.stdin++;
        if (d.env.length || d.unset.length) stats.env++;
        if (d.skip) stats.skip++;
        if (d.flags !== null) stats.flags++;
        if (d.compileError !== null) stats.compileError++;
        if (d.patterns.some((p) => p.continuations.length)) stats.nextSame++;
    }
    console.log('\nDirective census over ' + tests.length + ' ' + opts.gate + ' sources (' + opts.manifest + '):');
    console.log('  files  lines  directive          JVM runner');
    for (const n of [...files.keys()].sort((a, b) => files.get(b) - files.get(a) || a.localeCompare(b))) {
        console.log('  ' + String(files.get(n)).padStart(5) + '  ' + String(lines.get(n)).padStart(5) + '  ' +
            n.padEnd(18) + ' ' + D.KNOWN[n]);
    }
    console.log('  tests with output checks: ' + withChecks + '; without: ' + noChecks.length +
        (noChecks.length ? ' (' + noChecks.slice(0, 10).join(' ') + ')' : ''));
    console.log('  EXIT: ' + stats.exit + ', STDIN: ' + stats.stdin + ', ENV/UNSETENV: ' + stats.env +
        ', SAME/NEXT groups: ' + stats.nextSame + ', skipped: ' + stats.skip + ', FLAGS: ' + stats.flags +
        ', COMPILE-ERROR: ' + stats.compileError);
    console.log('  parse errors: ' + errors.length);
    for (const e of errors) console.log('    ' + e);
    return errors.length;
}

function run(opts, readManifest) {
    console.log('run-jvm-e2e --self-test');
    parserCases();
    matcherCases();
    processDirectiveCases();
    classifierCases();
    console.log('Unit cases: ' + (count - failures) + ' of ' + count + ' passed');
    const parseErrors = corpusCensus(opts, readManifest);
    return failures || parseErrors ? 1 : 0;
}

module.exports = { run };
