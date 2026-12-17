// report.js — the JVM E2E runner's reports (test/scripts/run-jvm-e2e.js;
// plans/jvm-phase2-03-runner.md step 8):
//   <report>                   one row per selected test: suite test tier kind status stage class ms message
//   <report>.suites.tsv        per suite: tests, PASS, FAIL, SKIP and the failure classes
//   <report>.buckets.txt       failures by suite and class, distinct unsupported ops, link errors,
//                              lowering and compile errors, and the kernel census below
//   <report>.kernels.tsv       every kernel symbol the selected compiled programs declare, with the
//                              Java class, method and descriptor it binds to (JvmSymbols: Elm_Kernel_<M>_<n>
//                              -> eco.kernel.elm.<M>.<n>, Eco_Kernel_ -> eco.kernel.{eco,system,experimental} by the
//                              module table) and whether the
//                              classpath (--classpath-prepend dirs + runtime jar) has it (javap)
// and, with --baseline, the comparison with an earlier report on the console.
'use strict';

const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');
const C = require('./classify');

const STAGES = ['parse', 'compile', 'lower', 'run', 'match'];

function inc(map, key, n = 1) { map.set(key, (map.get(key) || 0) + n); }

function table(rows) {
    const w = rows[0].map((_, i) => Math.max(...rows.map((r) => String(r[i]).length)));
    return rows.map((r) => r.map((c, i) => (typeof c === 'number' ? String(c).padStart(w[i]) : String(c).padEnd(w[i])))
        .join('  ').trimEnd()).join('\n');
}

function sideFile(report, suffix) {
    return report.replace(/\.tsv$/, '') + suffix;
}

// --- kernel census -----------------------------------------------------------------------------

const KERNEL_PREFIXES = [['Elm_Kernel_', 'eco.kernel.elm.'], ['Eco_Kernel_', null]];

// The Eco_Kernel_ module table (JvmSymbols.cpp kernelBindingRules): each module in its library's package;
// a module in no row is unbound.
const ECO_MODULE_PACKAGE = new Map([
    ...['Crash', 'GC', 'Hash', 'MVar', 'NativeDriver'].map((m) => [m, 'eco.kernel.eco.']),
    ...['Bitmap', 'ChildProcess', 'Dom', 'FileSystem', 'FNV', 'HttpServer', 'HttpStream', 'SeqDictTrie', 'Socket',
        'Stream', 'System', 'Terminal', 'Tls', 'WebSocket'].map((m) => [m, 'eco.kernel.system.']),
    ...['Dynamic', 'JsonAuto', 'Tensor'].map((m) => [m, 'eco.kernel.experimental.']),
    ...['TestRunner'].map((m) => [m, 'eco.kernel.test.']),
]);

// The elm-explorations rows of the Elm_Kernel_ prefix (JvmSymbols.cpp kernelBindingRules, before the
// Elm_Kernel_ catch-all): a listed module binds to eco.kernel.explorations.<jpkg>., any other Elm_Kernel_
// module to eco.kernel.elm. One entry per package, as
//     ...['<Module>', ...].map((m) => [m, 'eco.kernel.explorations.<jpkg>.']),
// (test/scripts/jvm-check-kernel-table.py compares this table with the cpp rows).
const EXPLORATIONS_MODULE_PACKAGE = new Map([
    ...['MJS'].map((m) => [m, 'eco.kernel.explorations.linearalgebra.']),
    ...['WebGL', 'Texture'].map((m) => [m, 'eco.kernel.explorations.webgl.']),
    ...['Test', 'HtmlAsJson'].map((m) => [m, 'eco.kernel.explorations.test.']),
    ...['Markdown'].map((m) => [m, 'eco.kernel.explorations.markdown.']),
    ...['Benchmark'].map((m) => [m, 'eco.kernel.explorations.benchmark.']),
]);

// JLS 3.9 reserved keywords, `_` and the literals (runtime/src/codegen/jvm/JvmSymbols.cpp:80-99).
const JAVA_RESERVED = new Set(('abstract assert boolean break byte case catch char class const continue default do ' +
    'double else enum extends final finally float for goto if implements import instanceof int interface long native ' +
    'new package private protected public return short static strictfp super switch synchronized this throw throws ' +
    'transient try void volatile while _ true false null').split(' '));

function jvmType(t) {
    t = t.trim();
    if (t === 'i64') return 'J';
    if (t === 'f64') return 'D';
    if (t === 'i32' || t === 'i1') return 'I';
    return 'Ljava/lang/Object;';
}

// symbol -> {cls, method, desc} or {cls: null} for a prefix with no binding.
function binding(sym, args, res) {
    const r0 = res.trim();
    const descOf = () => '(' + args.split(',').filter((a) => a.trim()).map(jvmType).join('') + ')' +
        (r0 === '()' ? 'V' : jvmType(r0.replace(/^\((.*)\)$/, '$1')));
    // Effect-manager registration (JvmSymbols): Eco_System_registerManager_<Home> ->
    // eco.kernel.system.Managers.registerManager_<Home>.
    if (sym.startsWith('Eco_System_registerManager_')) {
        return { cls: 'eco.kernel.system.Managers', method: sym.slice('Eco_System_'.length), desc: descOf() };
    }
    for (const [pre, pkg] of KERNEL_PREFIXES) {
        if (sym.startsWith(pre)) {
            const rest = sym.slice(pre.length);
            const u = rest.indexOf('_');
            if (u <= 0) break;
            const mod = rest.slice(0, u);
            const p = pkg === null ? ECO_MODULE_PACKAGE.get(mod)
                : pre === 'Elm_Kernel_' && EXPLORATIONS_MODULE_PACKAGE.has(mod) ? EXPLORATIONS_MODULE_PACKAGE.get(mod)
                : pkg;
            if (p === undefined) break;
            const r = res.trim();
            const desc = '(' + args.split(',').filter((a) => a.trim()).map(jvmType).join('') + ')' +
                (r === '()' ? 'V' : jvmType(r.replace(/^\((.*)\)$/, '$1')));
            // A Java reserved word gets `_` appended (JvmSymbols.cpp isJavaReservedWord).
            const name = rest.slice(u + 1);
            return { cls: p + rest.slice(0, u), method: JAVA_RESERVED.has(name) ? name + '_' : name, desc };
        }
    }
    return { cls: null, method: '', desc: '' };
}

// The kernel declarations of one generic-text program, cached beside the jar by mtime.
function kernelsOf(genMlir, cacheFile) {
    const m = (() => { try { return fs.statSync(genMlir).mtimeMs; } catch (e) { return -1; } })();
    if (m < 0) return null;
    try {
        const c = JSON.parse(fs.readFileSync(cacheFile, 'utf8'));
        if (c.mtimeMs === m) return c.kernels;
    } catch (e) { /* none */ }
    const text = fs.readFileSync(genMlir, 'latin1');
    const kernels = [];
    let last = null;
    const HDR = /^\s*"func\.func"\(\) <\{function_type = \(([^)]*)\) -> (\([^)]*\)|[^,]+), sym_name = "([^"]+)"/;
    let pos = 0;
    while (pos < text.length) {
        let nl = text.indexOf('\n', pos);
        if (nl < 0) nl = text.length;
        const line = text.slice(pos, nl);
        pos = nl + 1;
        if (line.includes('"func.func"')) {
            const h = HDR.exec(line);
            last = h ? { args: h[1], res: h[2], sym: h[3] } : null;
        } else if (last && line.startsWith('  }) {') && line.includes('is_kernel = true')) {
            kernels.push([last.sym, last.args, last.res]);
            last = null;
        }
    }
    try {
        fs.mkdirSync(path.dirname(cacheFile), { recursive: true });
        const tmp = cacheFile + '.tmp.' + process.pid;
        fs.writeFileSync(tmp, JSON.stringify({ mtimeMs: m, kernels }));
        fs.renameSync(tmp, cacheFile);
    } catch (e) { /* cache only */ }
    return kernels;
}

// class -> Map(method -> Set(descriptor)) for the public static methods javap finds; a class javap
// cannot find is absent.
function javapMethods(opts, classes) {
    const javap = path.join(path.dirname(opts.java), 'javap');
    const out = new Map();
    if (!classes.length) return out;
    const cp = [...opts.cpPrepend, opts.runtimeJar].join(':');
    for (let i = 0; i < classes.length; i += 100) {
        let text = '';
        try {
            text = execFileSync(javap, ['-s', '-p', '-cp', cp, ...classes.slice(i, i + 100)],
                { encoding: 'utf8', maxBuffer: 256 * 1024 * 1024, stdio: ['ignore', 'pipe', 'pipe'] });
        } catch (e) {
            text = String(e.stdout || '');   // exit 1 when some class is missing; the others are printed
        }
        let cls = null, method = null, isStatic = false;
        for (const line of text.split('\n')) {
            const cm = /^(?:public |final |abstract |sealed |non-sealed )*(?:class|interface|enum|record) ([\w.$]+)/.exec(line);
            if (cm) { cls = cm[1]; if (!out.has(cls)) out.set(cls, new Map()); method = null; continue; }
            const mm = /^  [^=]*?\b([\w$]+)\(/.exec(line);
            if (cls && mm && !line.startsWith('    ')) { method = mm[1]; isStatic = / static /.test(' ' + line) && /\bpublic\b/.test(line); continue; }
            const dm = /^    descriptor: (\S+)/.exec(line);
            if (cls && method && dm) {
                if (isStatic) {
                    const ms = out.get(cls);
                    if (!ms.has(method)) ms.set(method, new Set());
                    ms.get(method).add(dm[1]);
                }
                method = null;
            }
        }
    }
    return out;
}

function kernelCensus(opts, tests, h) {
    const syms = new Map();   // sym -> {args,res,b, tests:Set, suites:Set}
    let programs = 0;
    for (const t of tests) {
        if (t.kind === 'compile-error') continue;
        const p = h.corpusPaths(opts, t);
        if (h.readOr(p.status, '').trim() !== 'ok') continue;
        let ks = null;
        try { ks = kernelsOf(p.mlir.replace(/\.mlir$/, '.gen.mlir'), path.join(opts.out, 'jars', t.suite, t.name + '.kernels.json')); } catch (e) { ks = null; }
        if (!ks) continue;
        programs++;
        for (const [sym, args, res] of ks) {
            const key = sym + ' ' + args + ' -> ' + res;
            if (!syms.has(key)) syms.set(key, { sym, args, res, b: binding(sym, args, res), tests: new Set(), suites: new Set() });
            const e = syms.get(key);
            e.tests.add(t.id);
            e.suites.add(t.suite);
        }
    }
    const classes = [...new Set([...syms.values()].map((e) => e.b.cls).filter(Boolean))].sort();
    let have = new Map();
    try { have = javapMethods(opts, classes); } catch (e) { have = null; }
    const rows = [];
    for (const e of syms.values()) {
        let status;
        if (!e.b.cls) status = 'no-binding';
        else if (!have) status = 'unchecked';
        else if (!have.has(e.b.cls)) status = 'missing-class';
        else if (!have.get(e.b.cls).has(e.b.method)) status = 'missing-method';
        else if (!have.get(e.b.cls).get(e.b.method).has(e.b.desc)) {
            status = 'descriptor-mismatch (have ' + [...have.get(e.b.cls).get(e.b.method)].join(' ') + ')';
        } else status = 'ok';
        e.status = status;
        rows.push(e);
    }
    rows.sort((a, b) => (a.b.cls || '~').localeCompare(b.b.cls || '~') || a.sym.localeCompare(b.sym));
    return { rows, programs };
}

// --- buckets -------------------------------------------------------------------------------------

function normalise(msg) {
    return String(msg).replace(/ in @[^\s:]+/g, ' in @<fn>').replace(/\b\d{2,}\b/g, 'N').slice(0, 240);
}

function bucketText(opts, tests, results, census, label) {
    const out = [];
    const failed = tests.filter((t) => results.get(t.id).status === 'FAIL');
    out.push('JVM E2E buckets (' + label + '): ' + tests.length + ' tests, ' + failed.length + ' failed');
    out.push('Report: ' + opts.report);
    out.push('');
    // 1. suite x stage/class
    const classes = new Map();
    const bySuite = new Map();
    for (const t of failed) {
        const r = results.get(t.id);
        const k = r.stage + '/' + r.cls;
        inc(classes, k);
        if (!bySuite.has(t.suite)) bySuite.set(t.suite, new Map());
        inc(bySuite.get(t.suite), k);
    }
    const cols = [...classes.keys()].sort((a, b) => STAGES.indexOf(a.split('/')[0]) - STAGES.indexOf(b.split('/')[0]) || classes.get(b) - classes.get(a));
    if (cols.length) {
        out.push('== Failures by suite and stage/class');
        const rows = [['suite', ...cols, 'total']];
        for (const s of [...bySuite.keys()].sort()) {
            const m = bySuite.get(s);
            rows.push([s, ...cols.map((c) => m.get(c) || 0), [...m.values()].reduce((a, b) => a + b, 0)]);
        }
        rows.push(['TOTAL', ...cols.map((c) => classes.get(c)), failed.length]);
        out.push(table(rows), '');
    }
    const group = (title, pick) => {
        const m = new Map();
        for (const t of failed) {
            const r = results.get(t.id);
            const k = pick(r, t);
            if (k === null || k === undefined) continue;
            if (!m.has(k)) m.set(k, { n: 0, suites: new Set(), example: t.id });
            const e = m.get(k);
            e.n++;
            e.suites.add(t.suite);
        }
        if (!m.size) return;
        out.push('== ' + title + ' (' + m.size + ' distinct)');
        for (const [k, e] of [...m.entries()].sort((a, b) => b[1].n - a[1].n || a[0].localeCompare(b[0]))) {
            out.push(String(e.n).padStart(5) + '  ' + k + '   [' + [...e.suites].sort().join(',') + '; e.g. ' + e.example + ']');
        }
        out.push('');
    };
    group('Unsupported ops (lower-unsupported)', (r) => {
        if (r.stage !== 'lower') return null;
        const m = /unsupported (?:top-level )?op '([^']+)'/.exec(r.message);
        return m ? m[1] : null;
    });
    group('Other lowering errors', (r) => (r.stage === 'lower' && !/unsupported (?:top-level )?op '/.test(r.message)
        ? r.cls + ': ' + normalise(r.message.replace(/^eco-jvmc exit \d+: /, '')) : null));
    group('Link and verify errors at run time', (r) => (r.stage === 'run' && /^(link-error|verify-error)$/.test(r.cls)
        ? r.message.replace(/^.*?(java\.lang\.)/, '$1').slice(0, 300) : null));
    group('Compile failures (first error line)', (r) => (r.stage === 'compile' ? r.cls + ': ' + normalise(r.message) : null));
    group('Other run failures (class: first line)', (r) => (r.stage === 'run' && !/^(link-error|verify-error)$/.test(r.cls)
        ? r.cls + ': ' + normalise(r.message.replace(/^exit code -?\d+, expected -?\d+: /, '')).slice(0, 160) : null));
    group('Match failures (first failing directive)', (r) => (r.stage === 'match' ? normalise(r.message).slice(0, 160) : null));
    // kernel census
    if (census) {
        const missing = census.rows.filter((e) => e.status !== 'ok');
        out.push('== Kernel census: ' + census.rows.length + ' distinct kernel declarations in ' + census.programs +
            ' compiled programs; ' + missing.length + ' not resolved on the classpath (' + [...opts.cpPrepend, opts.runtimeJar].join(':') + ')');
        const byClass = new Map();
        for (const e of missing) {
            const k = (e.b.cls || '(no binding: ' + e.sym.replace(/_.*$/, '_') + '*)') + (e.status === 'missing-class' ? '  [class missing]' : '');
            if (!byClass.has(k)) byClass.set(k, { syms: [], tests: new Set() });
            const c = byClass.get(k);
            c.syms.push(e);
            for (const t of e.tests) c.tests.add(t);
        }
        for (const [k, c] of [...byClass.entries()].sort((a, b) => b[1].tests.size - a[1].tests.size || a[0].localeCompare(b[0]))) {
            out.push('  ' + k + ': ' + c.syms.length + ' methods, used by ' + c.tests.size + ' tests');
            for (const e of c.syms.sort((a, b) => a.b.method.localeCompare(b.b.method))) {
                out.push('      ' + (e.b.cls ? e.b.method + e.b.desc : e.sym + ' (' + e.args + ') -> ' + e.res) +
                    (e.status !== 'missing-class' && e.status !== 'missing-method' ? '  ' + e.status : '') + '  (' + e.tests.size + ' tests)');
            }
        }
        out.push('');
    }
    return out.join('\n') + '\n';
}

// --- baseline ------------------------------------------------------------------------------------

function readReport(file) {
    const lines = fs.readFileSync(file, 'utf8').split('\n').filter((l) => l.trim());
    const header = lines.shift().split('\t');
    const si = header.indexOf('suite'), ti = header.indexOf('test'), st = header.indexOf('status'), ci = header.indexOf('class');
    const m = new Map();
    for (const l of lines) {
        const c = l.split('\t');
        m.set(c[si] + '/' + c[ti], { status: c[st], cls: c[ci] || '' });
    }
    return m;
}

function baselineText(opts, tests, results) {
    const base = readReport(opts.baseline);
    const reg = [], fix = [], changed = [], added = [];
    for (const t of tests) {
        const now = results.get(t.id);
        const was = base.get(t.id);
        if (!was) { added.push(t.id + ' ' + now.status); continue; }
        if (was.status === 'PASS' && now.status !== 'PASS') reg.push(t.id + ': ' + now.status + ' ' + now.stage + ' [' + now.cls + '] ' + now.message.slice(0, 160));
        else if (was.status !== 'PASS' && now.status === 'PASS') fix.push(t.id + ' (was ' + was.status + (was.cls ? ' [' + was.cls + ']' : '') + ')');
        else if (was.status === 'FAIL' && now.status === 'FAIL' && was.cls !== now.cls) changed.push(t.id + ': [' + was.cls + '] -> [' + now.cls + ']');
    }
    const out = ['', 'Baseline ' + opts.baseline + ': ' + reg.length + ' regressions, ' + fix.length + ' fixes, ' +
        changed.length + ' failures changed class, ' + added.length + ' not in the baseline'];
    if (reg.length) out.push('Regressions:', ...reg.map((x) => '  ' + x));
    if (fix.length) out.push('Fixes:', ...fix.map((x) => '  ' + x));
    if (changed.length) out.push('Changed failure class:', ...changed.map((x) => '  ' + x));
    return out.join('\n');
}

// --- everything ----------------------------------------------------------------------------------

function writeAll(opts, tests, results, h) {
    const rows = ['suite\ttest\ttier\tkind\tstatus\tstage\tclass\tms\tmessage'];
    for (const t of tests) {
        const r = results.get(t.id);
        rows.push([t.suite, t.name, t.tier, t.kind || '', r.status, r.stage, r.cls, r.ms || 0, C.cell(r.message)].join('\t'));
    }
    h.writeAtomic(opts.report, rows.join('\n') + '\n');

    // per suite
    const suites = new Map();
    for (const t of tests) {
        if (!suites.has(t.suite)) suites.set(t.suite, { tier: t.tier, n: 0, pass: 0, fail: 0, skip: 0, cls: new Map() });
        const s = suites.get(t.suite);
        const r = results.get(t.id);
        s.n++;
        if (r.status === 'PASS') s.pass++;
        else if (r.status === 'SKIP') s.skip++;
        else { s.fail++; inc(s.cls, r.cls); }
    }
    const tot = { n: 0, pass: 0, fail: 0, skip: 0 };
    const trow = [['suite', 'tier', 'tests', 'PASS', 'FAIL', 'SKIP', 'failure classes']];
    const tsv = ['suite\ttier\ttests\tpass\tfail\tskip\tfailure_classes'];
    for (const [name, s] of [...suites.entries()].sort((a, b) => a[0].localeCompare(b[0]))) {
        const cls = [...s.cls.entries()].sort((a, b) => b[1] - a[1]).map(([c, n]) => c + ':' + n).join(' ');
        trow.push([name, s.tier, s.n, s.pass, s.fail, s.skip, cls]);
        tsv.push([name, s.tier, s.n, s.pass, s.fail, s.skip, cls].join('\t'));
        tot.n += s.n; tot.pass += s.pass; tot.fail += s.fail; tot.skip += s.skip;
    }
    trow.push(['TOTAL', '', tot.n, tot.pass, tot.fail, tot.skip, '']);
    tsv.push(['TOTAL', '', tot.n, tot.pass, tot.fail, tot.skip, ''].join('\t'));
    h.writeAtomic(sideFile(opts.report, '.suites.tsv'), tsv.join('\n') + '\n');

    // failures by stage and class
    const byClass = new Map();
    for (const t of tests) {
        const r = results.get(t.id);
        if (r.status === 'FAIL') inc(byClass, r.stage + '\t' + r.cls);
    }

    // kernel census + buckets
    let census = null;
    try { census = kernelCensus(opts, tests, h); } catch (e) { console.log('(kernel census failed: ' + e.message + ')'); }
    if (census) {
        const k = ['symbol\tsignature\tclass\tmethod\tdescriptor\tstatus\ttests\tsuites'];
        for (const e of census.rows) {
            k.push([e.sym, '(' + e.args + ') -> ' + e.res, e.b.cls || '', e.b.method, e.b.desc, e.status, e.tests.size,
                [...e.suites].sort().join(',')].join('\t'));
        }
        h.writeAtomic(sideFile(opts.report, '.kernels.tsv'), k.join('\n') + '\n');
    }
    h.writeAtomic(sideFile(opts.report, '.buckets.txt'), bucketText(opts, tests, results, census, h.label));

    // console
    console.log('\nPer suite:\n' + table(trow));
    if (byClass.size) {
        console.log('\nFailures by stage and class:');
        [...byClass.entries()]
            .sort((a, b) => STAGES.indexOf(a[0].split('\t')[0]) - STAGES.indexOf(b[0].split('\t')[0]) || b[1] - a[1])
            .forEach(([k, n]) => {
                const [stage, cls] = k.split('\t');
                console.log('  ' + String(n).padStart(5) + '  ' + stage.padEnd(8) + ' ' + cls);
            });
    }
    if (census) {
        const miss = census.rows.filter((e) => e.status !== 'ok');
        const mc = new Set(miss.filter((e) => e.status === 'missing-class').map((e) => e.b.cls));
        console.log('\nKernel census: ' + census.rows.length + ' kernel declarations, ' + miss.length + ' unresolved (' +
            mc.size + ' missing classes); see ' + sideFile(opts.report, '.kernels.tsv'));
    }
    if (opts.baseline) {
        try { console.log(baselineText(opts, tests, results)); } catch (e) { console.log('(baseline: ' + e.message + ')'); }
    }
    console.log('\nJVM E2E (' + h.label + '): tests run: ' + (tot.pass + tot.fail) + ', passed: ' + tot.pass +
        ', failed: ' + tot.fail + ', skipped: ' + tot.skip);
    console.log('Report: ' + opts.report + ' (+ .suites.tsv, .buckets.txt, .kernels.tsv); logs of failures: ' +
        path.join(opts.runDir, 'logs'));
    return tot.fail;
}

module.exports = { writeAll, kernelsOf, binding, readReport };
