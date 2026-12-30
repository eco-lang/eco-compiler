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
    eq('BOXES parsed', p('-- BOXES: 0\n-- CHECK: a\n').boxes, 0);
    eq('BOXES absent', p('-- CHECK: a\n').boxes, null);
    eq('BOXES trimmed, first wins', p('-- BOXES:  12 \r\n-- BOXES: 3\n').boxes, 12);
    throws('BOXES malformed is an error', () => p('-- BOXES: many\n'), /malformed -- BOXES:/);
    throws('BOXES negative is an error', () => p('-- BOXES: -1\n'), /malformed -- BOXES:/);
    eq('XFAIL-BOXES reason', p('-- BOXES: 0\n-- XFAIL-BOXES:  task payload \n').xfailBoxes, 'task payload');
    eq('XFAIL-BOXES blank', p('-- BOXES: 0\n-- XFAIL-BOXES:\n').xfailBoxes, 'no reason given');
    eq('XFAIL-BOXES absent', p('-- BOXES: 0\n').xfailBoxes, null);
    throws('XFAIL-BOXES needs BOXES', () => p('-- XFAIL-BOXES: y\n'), /XFAIL-BOXES: without -- BOXES:/);
    throws('BOXES test may not set ECO_BOX_CENSUS_OUT', () => p('-- BOXES: 0\n-- ENV: ECO_BOX_CENSUS_OUT=x\n'),
        /may not set ECO_BOX_CENSUS_OUT in a -- BOXES: test/);
    throws('BOXES test may not unset ECO_INLINE_ALLOC', () => p('-- BOXES: 0\n-- UNSETENV: ECO_INLINE_ALLOC\n'),
        /may not name ECO_INLINE_ALLOC/);
    eq('ECO_INLINE_ALLOC allowed without BOXES', p('-- ENV: ECO_INLINE_ALLOC=0\n').env, [['ECO_INLINE_ALLOC', '0']]);
    eq('native-only directives ignored', p('-- XFAIL-NATIVE: x\n-- BOXES: 1\n-- XFAIL-BOXES: y\n-- TEXT-MLIR: z\n-- CONFIG: {}\n' +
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

// Runner-level cases: manifest reading and selection, stress flags, compile-error lines, the
// report's kernel binding and declaration scan, locks, the suites' local packages.
function runnerCases(opts) {
    const R = require('../run-jvm-e2e');
    const os = require('os');
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'jvm-e2e-selftest-'));
    try {
        const v2 = path.join(tmp, 'v2.tsv');
        fs.writeFileSync(v2, 'suite\ttest\tgate\ttier\tkind\treason\tnoncore_kernels\n' +
            'a\tT1\tG1\te2e\trun\t\t\na\tT2\t\te2e\tcompile-error\t\t\nb\tT3\tG2\te2e\trun\t\t\n' +
            's\tS1\t\tstress\trun\t\t\nx\tX1\t\tout\trun\tnot registered\t\n');
        const rows = R.readManifest(v2);
        const sel = (args) => R.selectTests(R.parseArgs([...args, '--repo-root', opts.repoRoot]), rows).map((t) => t.id);
        eq('manifest v2 rows', rows.map((r) => [r.id, r.gate, r.tier, r.kind]),
            [['a/T1', 'G1', 'e2e', 'run'], ['a/T2', '', 'e2e', 'compile-error'], ['b/T3', 'G2', 'e2e', 'run'],
             ['s/S1', '', 'stress', 'run'], ['x/X1', '', 'out', 'run']]);
        eq('default selection is gate G1', sel([]), ['a/T1']);
        eq('--gate G2', sel(['--gate', 'G2']), ['b/T3']);
        eq('--gate G1,G2', sel(['--gate', 'G1,G2']), ['a/T1', 'b/T3']);
        eq('--tier e2e', sel(['--tier', 'e2e']), ['a/T1', 'a/T2', 'b/T3']);
        eq('--tier all is e2e+stress', sel(['--tier', 'all']), ['a/T1', 'a/T2', 'b/T3', 's/S1']);
        eq('--tier out', sel(['--tier', 'out']), ['x/X1']);
        eq('--suite without tier: its non-out rows', sel(['--suite', 'a,s,x']), ['a/T1', 'a/T2', 's/S1']);
        eq('--suite with --tier out', sel(['--suite', 'x', '--tier', 'out']), ['x/X1']);
        eq('--suite and --gate intersect', sel(['--suite', 'a', '--gate', 'G1']), ['a/T1']);
        eq('--filter narrows', sel(['--tier', 'e2e', '--filter', 'T2,T3']), ['a/T2', 'b/T3']);
        throws('unknown suite', () => sel(['--suite', 'nope']), /unknown suite nope/);
        throws('bad gate', () => R.parseArgs(['--gate', 'G3']), /--gate must be G1 or G2/);
        throws('bad tier', () => R.parseArgs(['--tier', 'core']), /--tier must be/);
        const v1 = path.join(tmp, 'v1.tsv');
        fs.writeFileSync(v1, 'suite\ttest\tgate\treason\na\tT1\tG1\t\na\tT9\tout\tr\n');
        eq('manifest v1: G1/G2 rows are tier e2e, others out', R.readManifest(v1).map((r) => [r.id, r.gate, r.tier]),
            [['a/T1', 'G1', 'e2e'], ['a/T9', '', 'out']]);
        const o1 = R.parseArgs(['--suite', 'a']), o2 = R.parseArgs(['--tier', 'e2e']), o3 = R.parseArgs(['--filter', 'X']);
        check('--suite: per-invocation report', o1.report.startsWith(path.join(o1.out, 'runs') + path.sep));
        check('--filter: per-invocation report', o3.report.startsWith(path.join(o3.out, 'runs') + path.sep));
        eq('whole tier: the shared report', o2.report, path.join(o2.out, 'report.tsv'));
        check('gate run: per-invocation report', R.parseArgs(['--gate', 'G2']).report.includes(path.sep + 'runs' + path.sep));
        check('run directories differ per invocation (pid)', o1.runDir.endsWith('-' + process.pid));
        eq('--report wins', R.parseArgs(['--suite', 'a', '--report', '/x/r.tsv']).report, '/x/r.tsv');
        eq('stress flags record (StressFlags::toJson)', R.stressFlagsJson({ n: 10, m: 50, seed: 1, timeout: 5, verbose: 0 }, 1234),
            '{"maxSize":50,"numLoops":10,"seed":1,"startMs":1234,"timeoutMs":5000,"verbose":false}');
        eq('--stress-flags', R.parseArgs(['--stress-flags', 'n=3,seed=7,verbose=1']).stress, { n: 3, m: 50, seed: 7, timeout: 0, verbose: 1 });
        throws('--stress-flags bad item', () => R.parseArgs(['--stress-flags', 'x=1']), /bad item x=1/);
        check('no --enable-native-access by default (JVM_IO_004)', !JSON.stringify(R.parseArgs([])).includes('enable-native-access'));
        eq('serial collector by default', R.gcOpts(R.parseArgs([])), ['-XX:+UseSerialGC']);
        eq('--java-opt collector replaces it', R.gcOpts(R.parseArgs(['--java-opt', '-XX:+UseG1GC'])), []);
        eq('other --java-opt keeps it', R.gcOpts(R.parseArgs(['--java-opt', '-Xmx2g'])), ['-XX:+UseSerialGC']);
        eq('--classpath-prepend repeatable', R.parseArgs(['--classpath-prepend', '/a', '--classpath-prepend', '/b']).cpPrepend, ['/a', '/b']);
        // The local packages agree with jvm-compile-corpus.sh suite_flags and the native *Test.hpp.
        const sh = fs.readFileSync(path.join(opts.repoRoot, 'test', 'scripts', 'jvm-compile-corpus.sh'), 'utf8');
        for (const [suite, pkgs] of Object.entries(R.LOCAL_PACKAGES)) {
            const line = sh.split('\n').find((l) => new RegExp('^\\s*[a-z|-]*\\b' + suite + '\\b[a-z|-]*\\)').test(l)) || '';
            eq('local packages of ' + suite + ' as suite_flags', pkgs.map((p) => line.includes('$REPO/' + p)), pkgs.map(() => true));
        }
        // The report's binding and declaration scan.
        const B = require('./report');
        eq('binding Elm_Kernel', B.binding('Elm_Kernel_Bytes_width', '!eco.value', 'i64'),
            { cls: 'eco.kernel.elm.Bytes', method: 'width', desc: '(Ljava/lang/Object;)J' });
        eq('binding Eco_Kernel, typed suffix kept', B.binding('Eco_Kernel_Hash_combine_Int', 'i64, f64, i32, i1', '!eco.value'),
            { cls: 'eco.kernel.eco.Hash', method: 'combine_Int', desc: '(JDII)Ljava/lang/Object;' });
        eq('binding, no result', B.binding('Elm_Kernel_A_b', '', '()').desc, '()V');
        eq('binding, manager registration', B.binding('Eco_System_registerManager_System', '', '!eco.value'),
            { cls: 'eco.kernel.system.Managers', method: 'registerManager_System', desc: '()Ljava/lang/Object;' });
        eq('binding, Java reserved word gets _', B.binding('Eco_Kernel_MVar_new', '', '!eco.value').method, 'new_');
        eq('binding, other prefix', B.binding('Foo_bar', '', 'i64').cls, null);
        eq('binding, eco/system module', B.binding('Eco_Kernel_FileSystem_read', '', '!eco.value').cls,
            'eco.kernel.system.FileSystem');
        eq('binding, eco/experimental module', B.binding('Eco_Kernel_JsonAuto_x', '', '!eco.value').cls,
            'eco.kernel.experimental.JsonAuto');
        eq('binding, Eco_Kernel_ module in no row', B.binding('Eco_Kernel_Nope_x', '', 'i64').cls, null);
        const gen = path.join(tmp, 'T.gen.mlir');
        fs.writeFileSync(gen, '  "func.func"() <{function_type = (i64, !eco.value) -> !eco.value, sym_name = "Elm_Kernel_A_f", sym_visibility = "private"}> ({\n' +
            '  ^bb0(%a: i64, %b: !eco.value):\n    "eco.return"(%b) : (!eco.value) -> ()\n  }) {is_kernel = true} : () -> ()\n' +
            '  "func.func"() <{function_type = () -> i64, sym_name = "user"}> ({\n  }) {eco.x} : () -> ()\n');
        eq('kernel declaration scan', B.kernelsOf(gen, path.join(tmp, 'T.kernels.json')), [['Elm_Kernel_A_f', 'i64, !eco.value', '!eco.value']]);
        eq('kernel declaration scan (cached)', B.kernelsOf(gen, path.join(tmp, 'T.kernels.json')), [['Elm_Kernel_A_f', 'i64, !eco.value', '!eco.value']]);
        // Compile error lines.
        eq('compile error title', C.compileErrorLine('Compiling...\n-- TYPE MISMATCH ----------- src/A.elm\n\nx'), '-- TYPE MISMATCH -- src/A.elm');
        eq('compiler crash line', C.compileErrorLine('a\nMap.!: Error: given key\n'), 'Map.!: Error: given key');
        // Locks.
        const Lk = require('./locks');
        const ld = path.join(tmp, 'locks', 'x');
        check('lock taken', Lk.tryLock(ld));
        check('lock held excludes', !Lk.tryLock(ld));
        Lk.unlock(ld);
        check('lock released', Lk.tryLock(ld));
        Lk.unlock(ld);
        fs.mkdirSync(ld, { recursive: true });
        fs.writeFileSync(path.join(ld, 'owner'), '999999999 ' + os.hostname() + ' 0\n');
        check('stale lock (dead owner) is broken', Lk.tryLock(ld));
        Lk.unlock(ld);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
}

// The parser comparison: every selected source read by test/CheckPatterns.hpp (through
// checkpatterns-dump.cpp, built here with the host's C++ compiler) and by directives.js must give
// the same records. Returns the number of differing files, or null when no compiler was found.
function esc(s) {
    let o = '';
    for (let i = 0; i < s.length; i++) {
        const c = s.charCodeAt(i);
        if (c === 0x5c) o += '\\\\';
        else if (c < 0x20 || c >= 0x7f) o += '\\x' + c.toString(16).padStart(2, '0');
        else o += s[i];
    }
    return o;
}

function dumpRecord(file, content) {
    const out = ['FILE ' + file];
    try {
        const ps = D.extractCheckPatterns(content);
        const ms = D.extractCheckPatterns(content, '-- CHECK-MLIR:', '-- CHECK-MLIR-NOT:');
        const exit = D.extractExit(content);
        const stdin = D.extractStdin(content);
        const ce = D.extractReason(content, '-- COMPILE-ERROR:', 'no description given');
        const fsize = D.extractCount(content, '-- RLIMIT-FSIZE:');
        const delay = D.extractCount(content, '-- STDIN-DELAY-MS:');
        const boxes = D.extractCount(content, '-- BOXES:');
        const xfb = D.extractReason(content, '-- XFAIL-BOXES:', 'no reason given');
        const env = D.extractEnv(content);
        const unset = D.extractUnsetenv(content);
        const dump = (tag, list) => {
            for (const p of list) {
                out.push(tag + ' ' + (p.negated ? 1 : 0) + ' ' + p.kind + ' ' + esc(p.pattern) +
                    p.continuations.map((c) => ' ' + (c.kind === 'same' ? '&' : '/') + esc(c.pattern)).join(''));
            }
        };
        dump('P', ps);
        dump('M', ms);
        if (exit !== null) out.push('EXIT ' + exit);
        if (stdin !== null) out.push('STDIN ' + esc(stdin));
        if (ce !== null) out.push('CE ' + esc(ce));
        if (fsize !== null) out.push('FSIZE ' + fsize);
        if (delay !== null) out.push('DELAY ' + delay);
        if (boxes !== null) out.push('BOXES ' + boxes);
        if (xfb !== null) out.push('XFB ' + esc(xfb));
        for (const [k, v] of env) out.push('ENV ' + esc(k) + '=' + esc(v));
        for (const n of unset) out.push('UNSET ' + esc(n));
        let self = '';
        for (const p of ps) { self += p.pattern + '\n'; for (const c of p.continuations) self += c.pattern + '\n'; }
        out.push('V src ' + esc(D.verifyPatterns(content, ps)));
        out.push('V empty ' + esc(D.verifyPatterns('', ps)));
        out.push('V self ' + esc(D.verifyPatterns(self, ps)));
    } catch (e) {
        out.push('ERR');
    }
    return out;
}

function parserComparison(opts, tests) {
    const { execFileSync } = require('child_process');
    const crypto = require('crypto');
    const srcCpp = path.join(__dirname, 'checkpatterns-dump.cpp');
    const hdr = path.join(opts.repoRoot, 'test', 'CheckPatterns.hpp');
    const cxx = ['c++', 'g++', 'clang++'].find((c) => { try { execFileSync(c, ['--version'], { stdio: 'ignore' }); return true; } catch (e) { return false; } });
    if (!cxx) return null;
    const key = crypto.createHash('sha256').update(fs.readFileSync(srcCpp)).update(fs.readFileSync(hdr)).digest('hex').slice(0, 12);
    const exe = path.join(opts.out, 'tools', 'checkpatterns-dump-' + key);
    if (!fs.existsSync(exe)) {
        fs.mkdirSync(path.dirname(exe), { recursive: true });
        const tmp = exe + '.tmp.' + process.pid;
        execFileSync(cxx, ['-std=c++20', '-O1', '-I', path.join(opts.repoRoot, 'test'), '-o', tmp, srcCpp], { stdio: 'inherit' });
        fs.renameSync(tmp, exe);
    }
    const files = tests.map((t) => path.join(opts.repoRoot, 'test', t.suite, 'src', t.name + '.elm')).filter((f) => fs.existsSync(f));
    // Synthetic sources for directive forms no test uses today (the BOXES pair's edge cases).
    const synth = path.join(opts.out, 'tools', 'checkpatterns-synthetic');
    fs.mkdirSync(synth, { recursive: true });
    const synthetic = {
        'BoxesXfail.elm': '-- BOXES: 0\n-- XFAIL-BOXES:  a reason \t\r\n-- XFAIL-BOXES: second\n-- CHECK: x\n',
        'BoxesXfailBlank.elm': '-- BOXES:  7\r\n-- XFAIL-BOXES:\t \n',
        'BoxesXfailEmpty.elm': '-- BOXES: 1\n-- XFAIL-BOXES:\n',
        'XfailOnly.elm': '-- XFAIL-BOXES: lone\n',
        'XfailNotAtStart.elm': '-- BOXES: 2\n x -- XFAIL-BOXES: no\n',
        'BoxesBad.elm': '-- BOXES: 1 2\n',
    };
    for (const [n, c] of Object.entries(synthetic)) {
        fs.writeFileSync(path.join(synth, n), c, 'latin1');
        files.push(path.join(synth, n));
    }
    const cppOut = [];
    for (let i = 0; i < files.length; i += 200) {
        cppOut.push(execFileSync(exe, files.slice(i, i + 200), { maxBuffer: 1 << 30 }).toString('latin1'));
    }
    const cppLines = cppOut.join('').split('\n').filter((l) => l !== '').map((l) => (l.startsWith('ERR') ? 'ERR' : l));
    const jsLines = [];
    for (const f of files) jsLines.push(...dumpRecord(f, fs.readFileSync(f, 'latin1')));
    // Compare per file.
    const split = (lines) => {
        const m = new Map();
        let cur = null;
        for (const l of lines) {
            if (l.startsWith('FILE ')) { cur = l.slice(5); m.set(cur, []); } else m.get(cur).push(l);
        }
        return m;
    };
    const a = split(cppLines), b = split(jsLines);
    let differ = 0;
    for (const f of files) {
        const x = (a.get(f) || []).join('\n'), y = (b.get(f) || []).join('\n');
        if (x !== y) {
            differ++;
            if (differ <= 5) {
                console.log('  DIFFER ' + f);
                const xl = x.split('\n'), yl = y.split('\n');
                for (let i = 0; i < Math.max(xl.length, yl.length); i++) {
                    if (xl[i] !== yl[i]) { console.log('    C++: ' + bin(xl[i] || '(none)') + '\n    JS:  ' + bin(yl[i] || '(none)')); break; }
                }
            }
        }
    }
    console.log('\nParser comparison with test/CheckPatterns.hpp (' + exe + '): ' + files.length + ' sources, ' +
        (files.length - differ) + ' identical, ' + differ + ' differ; ' + cppLines.filter((l) => l.startsWith('P ')).length +
        ' CHECK patterns, ' + cppLines.filter((l) => l === 'ERR').length + ' rejected by both');
    return differ;
}

function bin(s) { return Buffer.from(String(s), 'latin1').toString('utf8'); }

// Every selected source: parse it, count directive kinds (files using each and lines).
function corpusCensus(opts, tests) {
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
    console.log('\nDirective census over ' + tests.length + ' sources (' + opts.manifest + '):');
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

// The box census's reader and the BOXES verdict (boxes.js; ElmE2ETestBase.hpp applyBoxes).
function boxCases(opts) {
    const B = require('./boxes');
    const H = 'site\tkind\tcause\tclass\tmethod\tline\ttarget\tcount\tallocating\tbytes\tallowed\n';
    const c = B.parseCensus(H + '3\tInt\tKJ elm.Scheduler\teco.kernel.elm.Scheduler\tsucceed_Int\t25\tLong.valueOf\t11\t2\t32\t\n' +
        '5\tChar\tE1 entry-result\teco.program.P0\tf~entry\t0\tRt.boxChar\t4\t0\t0\tE1 *\n' +
        '7\tFloat\tD1 dbg\teco.program.P0\tg\t0\tRt.boxFloat\t1\t1\t16\t\n' +
        '9\tevent\tClosure.apply1\teco.program.P0\tg\t0\tClosure.apply1\t100\t0\t0\t\n');
    eq('census totals', [c.total, c.int, c.float, c.char, c.allocating, c.bytes, c.events.length], [16, 11, 1, 4, 3, 48, 1]);
    // The bound counts the boxes outside the run-time allow-list (the census's `allowed` column): 12 here.
    eq('census: outside the allow-list', c.outside, 12);
    eq('census: not a census', B.parseCensus('x\ty\n'), null);
    eq('census: empty census', B.parseCensus(H).total, 0);
    eq('top site', B.topSites(c, 1), ['11 Int KJ elm.Scheduler @ eco.kernel.elm.Scheduler.succeed_Int:25 (Long.valueOf)']);
    eq('no BOXES: no check', B.verdict(null, null, c, 'f').ok, true);
    eq('within the limit', B.verdict(16, null, c, 'f'), { ok: true, error: '', note: '', total: 16 });
    eq('within the limit by the allow-list', B.verdict(12, null, c, 'f'), { ok: true, error: '', note: '', total: 16 });
    const over = B.verdict(11, null, c, 'f.tsv');
    eq('over the limit', [over.ok, over.error.split('\n').slice(0, 2)],
        [false, ['BOXES: 12 boxed outside the allow-list (16 in all: Int 11, Float 1, Char 4), at most 11 (-- BOXES:)', 'census: f.tsv']]);
    check('over the limit names the top site', over.error.includes('top: 11 Int KJ elm.Scheduler @'));
    eq('no census recorded', B.verdict(0, null, null, 'f'), { ok: false, error: 'BOXES: no census recorded', note: '', total: null });
    eq('XFAIL-BOXES: a failure is expected', B.verdict(0, 'why', c, 'f'),
        { ok: true, error: '', note: 'XFAIL: why -- BOXES: 12 boxed outside the allow-list (16 in all: Int 11, Float 1, Char 4), at most 0 (-- BOXES:)', total: 16 });
    eq('XFAIL-BOXES: a pass is XPASS', B.verdict(100, 'why', c, 'f').error,
        'XPASS: the test is within its -- BOXES: limit; remove its -- XFAIL-BOXES line');
    eq('agent options', B.agentOpts('/a.jar', '/c.tsv', { forbid: '/l.md', stacks: 1 }),
        ['-javaagent:/a.jar=census=/c.tsv,stacks=1,forbid,allow=/l.md']);
    eq('agent options, allow-list only', B.agentOpts('/a.jar', '/c.tsv', { allow: '/l.md' }),
        ['-javaagent:/a.jar=census=/c.tsv,allow=/l.md']);
    throws('agent option with a comma', () => B.agentOpts('/a.jar', '/c,d.tsv'), /comma/);
    eq('forbidden line', B.forbiddenLine('x\neco box census: forbidden box: Int box at A.b (c)\ny'), 'Int box at A.b (c)');
    const R = require('../run-jvm-e2e');
    const o = R.parseArgs(['--tier', 'e2e', '--box-census']);
    eq('--box-census, whole tier e2e', o.boxCensusOut, path.join(o.out, 'box-census.tsv'));
    const o2 = R.parseArgs(['--tier', 'stress', '--box-census']);
    eq('--box-census, whole tier stress', o2.boxCensusOut, path.join(o2.out, 'box-census-stress.tsv'));
    const o3 = R.parseArgs(['--suite', 'elm', '--box-census']);
    eq('--box-census, a suite: in the run directory', o3.boxCensusOut, path.join(o3.runDir, 'box-census.tsv'));
    eq('--box-forbid default allow-list', R.parseArgs(['--box-forbid']).boxForbid,
        path.join(opts.repoRoot, 'test', 'jvm', 'box-allowlist.md'));
    eq('enforced by default (sub-plan 09)', R.parseArgs([]).enforceBoxes, true);
    eq('--no-enforce-boxes', R.parseArgs(['--no-enforce-boxes']).enforceBoxes, false);
    eq('allow-list default', R.parseArgs([]).boxAllow, path.join(opts.repoRoot, 'test', 'jvm', 'box-allowlist.md'));
    eq('--box-allow none', R.parseArgs(['--box-allow', 'none']).boxAllow, null);
    eq('--enforce-boxes', R.parseArgs(['--enforce-boxes']).enforceBoxes, true);
    eq('agent default', R.parseArgs([]).boxAgent, path.join(R.parseArgs([]).buildDir, 'jvm', 'eco-box-census.jar'));
}

function run(opts, tests) {
    console.log('run-jvm-e2e --self-test');
    parserCases();
    matcherCases();
    processDirectiveCases();
    boxCases(opts);
    classifierCases();
    runnerCases(opts);
    console.log('Unit cases: ' + (count - failures) + ' of ' + count + ' passed');
    const parseErrors = corpusCensus(opts, tests);
    let differ = 0;
    try {
        differ = parserComparison(opts, tests);
        if (differ === null) { console.log('\nParser comparison skipped: no C++ compiler (c++, g++, clang++) on PATH'); differ = 0; }
    } catch (e) {
        console.log('\nParser comparison failed to run: ' + (e.message || e));
        differ = 1;
    }
    return failures || parseErrors || differ ? 1 : 0;
}

module.exports = { run };
