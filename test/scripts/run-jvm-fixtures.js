#!/usr/bin/env node
// run-jvm-fixtures.js — the hand-written `.mlir` fixture suites (test/codegen, test/span-codegen) on
// the JVM backend (plans/jvm-phase2-07-mlir-fixtures.md; design_docs/jvm-backend/lowering.md §6).
// Node only, no dependencies; a sibling of run-jvm-e2e.js.
//
// Usage:
//   node test/scripts/run-jvm-fixtures.js [options]
//   node test/scripts/run-jvm-fixtures.js --self-test
//
// Every `.mlir` file has a row in test/jvm/fixtures-manifest.tsv (jvm-fixtures/manifest.js): kind
// A (executable), B (verifier-negative), C (native IR shape), D (other); status run or out (with a
// reason). The runner runs the `run` rows:
//   kind A  the row's RUN lines (its `-emit=jit` lines; the IR-shape lines of a mixed fixture are
//           not run, and the row says so): eco-jvmc <file> -o <jar> must succeed, then per line
//           `java -Xverify:all -cp <runtime jar>:<jar> eco.program.Main` with stdout and stderr on
//           one file descriptor (write order, as the native `2>&1`); the exit status is checked as
//           lit / CodegenIsolatedTest::runSubprocessTest (no `not`: 0; `not`: non-zero, not a
//           signal) and the output against the line's FileCheck prefixes in FileCheck order
//           (jvm-fixtures/checks.js, a port of CheckPatterns.hpp verifyPatternsOrdered).
//   kind B  eco-jvmc <file> must exit non-zero (not a signal) and its output must satisfy every RUN
//           line's prefixes (the shared verifier's diagnostic).
// RUN lines are parsed by jvm-fixtures/runlines.js, a port of CodegenIsolatedTest::parseRunLines
// (an unsupported line is a failure, as natively). `// XFAIL:` and `// UNSETENV:` keep their native
// meaning (expected failure / variables removed from the child's environment).
//
// Options:
//   --filter, -f S[,S]  substrings of "<suite>/<file>"; default $TEST_FILTER
//   --kind K[,K]        only rows of these kinds
//   --include-out       also try the `out` rows of kinds A and B (A: every jit line without native
//                       flags; B: every line), reported as OUT-PASS / OUT-FAIL, never failing the run:
//                       burn-down information
//   --list              print the selection and the manifest summary, then exit
//   --jobs, -j N        fixtures at once (default 6)
//   --timeout S         per java run, seconds (default 60, the native child watchdog)
//   --keep              keep the work directories of passing fixtures
//   --report FILE       TSV report (default <build>/test-jvm/fixtures/report.tsv when nothing is
//                       filtered, else <run dir>/report.tsv)
//   --jvmc PATH         eco-jvmc (default $ECO_JVMC, else <build>/runtime/src/codegen/jvm/eco-jvmc;
//                       a snapshot copy is used)
//   --java PATH         (default $ECO_JAVA, else <build>/toolchain/jdk/bin/java)
//   --runtime-jar PATH  (default <build>/jvm/eco-runtime.jar)
//   --classpath-prepend P  put P before the runtime jar (repeatable)
//   --manifest FILE     (default <repo>/test/jvm/fixtures-manifest.tsv)
//   --build-dir, --repo-root, --verbose
//   --self-test         unit cases of the parser and matcher, the manifest's coverage and
//                       consistency, and the C++ comparison: a small driver compiled with c++
//                       against the native CodegenIsolatedTest.hpp / CheckPatterns.hpp must agree
//                       with this runner's parser and matcher on every fixture
//                       (jvm-fixtures/selftest.js)
//
// Outputs: one line per fixture (PASS / FAIL / XFAIL / OUT-PASS / OUT-FAIL), a table by kind and
// tier, the report (suite file kind tier status result stage message), work directories under
// <build>/test-jvm/fixtures/runs/<time>-<pid>/<suite>__<file>/ (lower.log, run-<n>.log, run.cmd,
// failure.txt; kept for failures). Exit status 1 if a run row failed, 2 on a runner error.
'use strict';

const fs = require('fs');
const path = require('path');
const { spawn } = require('child_process');
const R = require('./jvm-fixtures/runlines');
const K = require('./jvm-fixtures/checks');
const M = require('./jvm-fixtures/manifest');

const OUTPUT_LIMIT = 16 * 1024 * 1024;

function parseArgs(argv) {
    const o = {
        repoRoot: path.resolve(__dirname, '..', '..'), buildDir: null, filters: [], kinds: [],
        includeOut: false, list: false, jobs: 6, timeoutSec: 60, lowerTimeoutSec: 120, keep: false,
        report: null, jvmc: null, java: null, runtimeJar: null, prepend: [], manifest: null,
        verbose: false, selfTest: false,
    };
    const need = (i) => { if (i + 1 >= argv.length) throw new Error(argv[i] + ' needs a value'); return argv[i + 1]; };
    for (let i = 0; i < argv.length; i++) {
        const a = argv[i];
        switch (a) {
            case '--filter': case '-f': o.filters.push(...need(i).split(',').filter(Boolean)); i++; break;
            case '--kind': o.kinds.push(...need(i).split(',').filter(Boolean)); i++; break;
            case '--include-out': o.includeOut = true; break;
            case '--list': o.list = true; break;
            case '--jobs': case '-j': o.jobs = Math.max(1, parseInt(need(i), 10)); i++; break;
            case '--timeout': o.timeoutSec = Number(need(i)); i++; break;
            case '--keep': o.keep = true; break;
            case '--report': o.report = path.resolve(need(i)); i++; break;
            case '--jvmc': o.jvmc = path.resolve(need(i)); i++; break;
            case '--java': o.java = path.resolve(need(i)); i++; break;
            case '--runtime-jar': o.runtimeJar = path.resolve(need(i)); i++; break;
            case '--classpath-prepend': o.prepend.push(path.resolve(need(i))); i++; break;
            case '--manifest': o.manifest = path.resolve(need(i)); i++; break;
            case '--build-dir': o.buildDir = path.resolve(need(i)); i++; break;
            case '--repo-root': o.repoRoot = path.resolve(need(i)); i++; break;
            case '--verbose': o.verbose = true; break;
            case '--self-test': o.selfTest = true; break;
            case '--help': case '-h':
                process.stdout.write(fs.readFileSync(__filename, 'utf8').split('\n').slice(1, 49)
                    .map((l) => l.replace(/^\/\/ ?/, '')).join('\n') + '\n');
                process.exit(0);
                break;
            default: throw new Error('unknown argument ' + a);
        }
    }
    if (!o.filters.length && process.env.TEST_FILTER) o.filters = process.env.TEST_FILTER.split(',').filter(Boolean);
    o.buildDir = o.buildDir || path.join(o.repoRoot, 'build');
    o.jvmc = o.jvmc || process.env.ECO_JVMC || path.join(o.buildDir, 'runtime', 'src', 'codegen', 'jvm', 'eco-jvmc');
    o.java = o.java || process.env.ECO_JAVA || path.join(o.buildDir, 'toolchain', 'jdk', 'bin', 'java');
    o.runtimeJar = o.runtimeJar || path.join(o.buildDir, 'jvm', 'eco-runtime.jar');
    o.manifest = o.manifest || path.join(o.repoRoot, 'test', 'jvm', 'fixtures-manifest.tsv');
    o.out = path.join(o.buildDir, 'test-jvm', 'fixtures');
    return o;
}

// --- Processes ----------------------------------------------------------------------------------

const liveChildren = new Set();
function killGroup(child) {
    try { process.kill(-child.pid, 'SIGKILL'); } catch (e) { try { child.kill('SIGKILL'); } catch (e2) { /* gone */ } }
}

// Runs cmd with stdin /dev/null and stdout+stderr on one fd (outFile, write order), in its own
// process group (killed whole on timeout). Resolves {code, signal, timedOut, output (latin1)}.
function run(cmd, args, { cwd, env, outFile, timeoutSec }) {
    return new Promise((resolve) => {
        const stdin = fs.openSync('/dev/null', 'r');
        const out = fs.openSync(outFile, 'w');
        let child;
        try {
            child = spawn(cmd, args, { cwd, env, stdio: [stdin, out, out], detached: true });
        } catch (e) {
            fs.closeSync(stdin); fs.closeSync(out);
            resolve({ code: -1, signal: null, timedOut: false, output: String(e) });
            return;
        }
        fs.closeSync(stdin); fs.closeSync(out);
        liveChildren.add(child);
        let timedOut = false, spawnError = '';
        child.on('error', (e) => { spawnError += String(e) + '\n'; });
        const timer = timeoutSec ? setTimeout(() => { timedOut = true; killGroup(child); }, timeoutSec * 1000) : null;
        const poll = setInterval(() => {
            let sz = 0;
            try { sz = fs.statSync(outFile).size; } catch (e) { /* none */ }
            if (sz > OUTPUT_LIMIT) killGroup(child);
        }, 500);
        child.on('close', (code, signal) => {
            liveChildren.delete(child);
            try { process.kill(-child.pid, 'SIGKILL'); } catch (e) { /* none left */ }
            if (timer) clearTimeout(timer);
            clearInterval(poll);
            let buf = Buffer.alloc(0);
            try { buf = fs.readFileSync(outFile); } catch (e) { /* none */ }
            if (buf.length > OUTPUT_LIMIT) buf = buf.subarray(0, OUTPUT_LIMIT);
            resolve({ code, signal: timedOut ? null : signal, timedOut, output: buf.toString('latin1') + spawnError });
        });
    });
}

async function pool(items, jobs, fn) {
    let next = 0;
    const worker = async () => { while (next < items.length) { const i = next++; await fn(items[i], i); } };
    await Promise.all(Array.from({ length: Math.min(jobs, items.length) }, worker));
}

// A snapshot copy of eco-jvmc (it may be relinked while we run), shared by invocations.
function snapshotJvmc(o) {
    const real = fs.realpathSync(o.jvmc);
    const st = fs.statSync(real);
    const snap = path.join(o.out, 'tools', 'eco-jvmc-' + Math.floor(st.mtimeMs) + '-' + st.size);
    if (!fs.existsSync(snap)) {
        fs.mkdirSync(path.dirname(snap), { recursive: true });
        const tmp = snap + '.tmp.' + process.pid;
        fs.copyFileSync(real, tmp);
        fs.chmodSync(tmp, 0o755);
        fs.renameSync(tmp, snap);
    }
    return { path: snap, stamp: real + ' ' + new Date(st.mtimeMs).toISOString() };
}

// The last output of every RUN line and lowering, <build>/test-jvm/fixtures/outputs/<suite>__<file>.
// {lower|run<n>}: inputs of the self-test's C++ comparison.
function saveOutput(ctx, name, text) {
    const f = path.join(ctx.outputs, name);
    fs.writeFileSync(f + '.tmp' + process.pid, text, 'latin1');
    fs.renameSync(f + '.tmp' + process.pid, f);
}

// Keep the newest 10 run directories.
function pruneRuns(o) {
    const dir = path.join(o.out, 'runs');
    let names = [];
    try { names = fs.readdirSync(dir).sort(); } catch (e) { return; }
    for (const n of names.slice(0, Math.max(0, names.length - 10))) fs.rmSync(path.join(dir, n), { recursive: true, force: true });
}

// --- One fixture ----------------------------------------------------------------------------------

// The lit exit-status rule of runSubprocessTest; '' when the status is what the line expects.
function exitError(run, r, tool) {
    if (r.timedOut) return tool + ' timed out';
    if (run.expectCrash) return r.signal ? '' : '`not --crash` expects ' + tool + ' to crash';
    if (r.signal) return run.expectFail ? '`not` expects a non-zero exit, not a crash' : tool + ' crashed (signal ' + r.signal + ')';
    if (run.expectFail && r.code === 0) return '`not` expects a non-zero exit';
    if (!run.expectFail && r.code !== 0) return tool + ' failed (exit status ' + r.code + ')';
    return '';
}

function statusText(r, tool) {
    if (r.timedOut) return tool + ' timed out';
    return r.signal ? tool + ' died from signal ' + r.signal : tool + ' exited with status ' + r.code;
}

// The RUN lines this row runs: the manifest's for a run row; for --include-out, every runnable line
// of the kind (A: jit lines without native flags or crash; B: every line).
function selectedLines(row, runs) {
    if (row.status === 'run') {
        const idx = row.runs.split(',').map(Number);
        return idx.map((i) => {
            if (!runs[i - 1]) throw new Error('manifest names RUN line ' + i + ', the file has ' + runs.length);
            return runs[i - 1];
        });
    }
    if (row.kind === 'A') return runs.filter((r) => r.emitMode === 'jit' && !r.ecocArgs.length && !r.env.length && !r.expectCrash);
    return runs;
}

// Kind-consistency of the lines a row runs (a manifest error, not a JVM failure).
function lineErrors(row, lines) {
    const e = [];
    for (const l of lines) {
        if (row.kind === 'A') {
            if (l.emitMode !== 'jit') e.push('RUN ' + l.index + ' is -emit=' + l.emitMode + ', not jit');
            if (l.ecocArgs.length) e.push('RUN ' + l.index + ' passes native ecoc flags ' + l.ecocArgs.join(' '));
            if (l.expectCrash) e.push('RUN ' + l.index + ' is `not --crash`');
        } else if (row.kind === 'B' && !l.expectFail) {
            e.push('RUN ' + l.index + ' of a verifier-negative fixture has no `not`');
        }
    }
    return e;
}

function childEnv(content, line) {
    const env = Object.assign({}, process.env);
    for (const kv of line ? line.env : []) {
        const eq = kv.indexOf('=');
        env[kv.slice(0, eq)] = kv.slice(eq + 1);
    }
    for (const n of R.unsetEnvNames(content)) delete env[n];
    return env;
}

async function runFixture(o, ctx, row) {
    const file = path.join(o.repoRoot, 'test', row.suite, row.file);
    const work = path.join(ctx.runDir, (row.suite + '__' + row.file).replace(/\//g, '__'));
    fs.mkdirSync(work, { recursive: true });
    const res = { row, result: 'PASS', stage: '', message: '', work };
    const failWith = (stage, message) => { res.result = 'FAIL'; res.stage = stage; res.message = message; return res; };
    let content, runs, lines;
    try {
        content = fs.readFileSync(file, 'latin1');
        runs = R.parseRunLines(content);
        lines = selectedLines(row, runs);
    } catch (e) { return failWith('parse', e.message); }
    const lerr = lineErrors(row, lines);
    if (lerr.length) return failWith('manifest', lerr.join('; '));
    if (!lines.length) return failWith('manifest', 'no RUN line to run');
    const xfail = R.isExpectedFail(content) && process.env.ECO_TEST_XFAIL !== 'strict';

    // Lower once (every line of a fixture lowers the same file).
    const jar = path.join(work, 'fixture.jar');
    const lowerLog = path.join(work, 'lower.log');
    // With the runtime jar's kernel twin table (design_docs/jvm-backend/closures-and-calls.md §14; none when the
    // jar has no table): the twins the program runs against.
    const lr = await run(ctx.jvmc, [file, '-o', jar, '--kernel-twins', o.runtimeJar], { cwd: work, env: childEnv(content, null), outFile: lowerLog, timeoutSec: o.lowerTimeoutSec });
    const stem = (row.suite + '/' + row.file).replace(/\//g, '__') + '.';
    saveOutput(ctx, stem + 'lower', lr.output);

    const failures = [];
    const lineFail = (l, stage, msg) => { failures.push({ stage, msg: l.text + '\n' + msg }); };
    for (const l of lines) {
        if (row.kind === 'B') {
            const ee = exitError(l, lr, 'eco-jvmc');
            if (ee) { lineFail(l, 'lower', ee + '; ' + statusText(lr, 'eco-jvmc') + '\nOutput was:\n' + lr.output.slice(0, 500)); continue; }
            const ce = K.checkRunOutput(l, content, lr.output);
            if (ce) lineFail(l, 'match', ce + '\n' + statusText(lr, 'eco-jvmc') + '\nOutput was:\n' + lr.output.slice(0, 500));
            continue;
        }
        if (lr.code !== 0 || lr.signal || lr.timedOut) {
            lineFail(l, 'lower', statusText(lr, 'eco-jvmc') + '\n' + lr.output.slice(0, 1000));
            break;
        }
        const cp = [...o.prepend, o.runtimeJar, jar].join(':');
        const args = ['-Xverify:all', '-cp', cp, 'eco.program.Main'];
        fs.appendFileSync(path.join(work, 'run.cmd'), [o.java, ...args].join(' ') + '\n');
        const r = await run(o.java, args, { cwd: work, env: childEnv(content, l), outFile: path.join(work, 'run-' + l.index + '.log'), timeoutSec: o.timeoutSec });
        saveOutput(ctx, stem + 'run' + l.index, r.output);
        const ee = exitError(l, r, 'java');
        if (ee) { lineFail(l, 'run', ee + '; ' + statusText(r, 'java') + '\nOutput was:\n' + r.output.slice(0, 1000)); continue; }
        const ce = K.checkRunOutput(l, content, r.output);
        if (ce) lineFail(l, 'match', ce + '\n' + statusText(r, 'java') + '\nOutput was:\n' + r.output.slice(0, 1000));
    }

    if (xfail) {
        if (!failures.length) return failWith('xfail', 'XPASS: every RUN line passes; the defect looks fixed');
        res.result = 'XFAIL';
        res.message = failures[0].msg.split('\n').slice(1).join(' ').slice(0, 200);
        return res;
    }
    if (failures.length) {
        fs.writeFileSync(path.join(work, 'failure.txt'), failures.map((f) => '[' + f.stage + '] ' + f.msg).join('\n\n') + '\n', 'latin1');
        return failWith(failures[0].stage, failures[0].msg);
    }
    return res;
}

// --- Summary --------------------------------------------------------------------------------------

function table(rows) {
    const w = rows[0].map((_, i) => Math.max(...rows.map((r) => String(r[i]).length)));
    return rows.map((r) => r.map((c, i) => (i === 0 ? String(c).padEnd(w[i]) : String(c).padStart(w[i]))).join('  ')).join('\n');
}

function manifestSummary(rows) {
    const by = new Map();
    for (const r of rows) {
        const key = r.kind + '\t' + r.status + '\t' + (r.status === 'run' ? '-' : r.reason);
        by.set(key, (by.get(key) || 0) + 1);
    }
    const lines = [['kind', 'status', 'reason', 'files']];
    for (const k of [...by.keys()].sort()) lines.push([...k.split('\t'), by.get(k)]);
    lines.push(['all', '', '', rows.length]);
    return table(lines);
}

function resultSummary(results) {
    const by = new Map();
    for (const x of results) {
        const key = x.row.kind + ' ' + x.row.tier;
        if (!by.has(key)) by.set(key, { run: 0, pass: 0, fail: 0, xfail: 0, outPass: 0, outFail: 0 });
        const b = by.get(key);
        if (x.row.status === 'run') {
            b.run++;
            if (x.result === 'PASS') b.pass++;
            else if (x.result === 'XFAIL') b.xfail++;
            else b.fail++;
        } else if (x.result === 'PASS') b.outPass++;
        else b.outFail++;
    }
    const rows = [['kind tier', 'run', 'pass', 'fail', 'xfail', 'out-pass', 'out-fail']];
    const tot = { run: 0, pass: 0, fail: 0, xfail: 0, outPass: 0, outFail: 0 };
    for (const k of [...by.keys()].sort()) {
        const b = by.get(k);
        rows.push([k, b.run, b.pass, b.fail, b.xfail, b.outPass, b.outFail]);
        for (const f of Object.keys(tot)) tot[f] += b[f];
    }
    rows.push(['total', tot.run, tot.pass, tot.fail, tot.xfail, tot.outPass, tot.outFail]);
    return { text: table(rows), tot };
}

// --- Main -----------------------------------------------------------------------------------------

async function main() {
    const o = parseArgs(process.argv.slice(2));
    if (o.selfTest) {
        const code = await require('./jvm-fixtures/selftest').main(o);
        process.exit(code);
    }
    const { rows, errors } = M.readManifest(o.manifest);
    if (errors.length) throw new Error('manifest ' + o.manifest + ': ' + errors.join('; '));
    for (const r of rows) {
        const e = M.rowErrors(r);
        if (e.length) throw new Error('manifest row ' + r.suite + '/' + r.file + ': ' + e.join('; '));
    }
    const selected = rows.filter((r) =>
        (r.status === 'run' || (o.includeOut && (r.kind === 'A' || r.kind === 'B'))) &&
        (!o.kinds.length || o.kinds.includes(r.kind)) &&
        (!o.filters.length || o.filters.some((f) => (r.suite + '/' + r.file).includes(f))));
    if (o.list) {
        for (const r of selected) console.log(r.status + '\t' + r.kind + '\t' + r.suite + '/' + r.file + '\t' + r.runs);
        console.log('\n' + manifestSummary(rows));
        console.log('\nselected: ' + selected.length);
        return 0;
    }
    for (const [what, p] of [['java', o.java], ['runtime jar', o.runtimeJar], ['eco-jvmc', o.jvmc]]) {
        if (!fs.existsSync(p)) throw new Error(what + ' not found: ' + p);
    }
    const stamp = new Date().toISOString().replace(/[-:]/g, '').replace(/\..*/, '');
    const runDir = path.join(o.out, 'runs', stamp + '-' + process.pid);
    fs.mkdirSync(runDir, { recursive: true });
    pruneRuns(o);
    const j = snapshotJvmc(o);
    const ctx = { runDir, jvmc: j.path, outputs: path.join(o.out, 'outputs') };
    fs.mkdirSync(ctx.outputs, { recursive: true });
    console.log('eco-jvmc: ' + j.stamp + '\nruntime jar: ' + o.runtimeJar + '\nrun dir: ' + runDir);
    console.log('fixtures: ' + selected.length + ' (' + selected.filter((r) => r.status === 'run').length + ' run rows)\n');

    const results = [];
    await pool(selected, o.jobs, async (row) => {
        let res;
        try { res = await runFixture(o, ctx, row); } catch (e) {
            res = { row, result: 'FAIL', stage: 'runner', message: String(e && e.stack || e), work: '' };
        }
        if (row.status === 'out') res.result = res.result === 'PASS' ? 'PASS' : 'FAIL';
        results.push(res);
        const label = row.status === 'out' ? 'OUT-' + res.result : res.result;
        const first = res.message ? ' [' + res.stage + '] ' + res.message.split('\n').filter((l) => l && !l.startsWith('// RUN:')).slice(0, 2).join(' | ').slice(0, 220) : '';
        console.log(label.padEnd(8) + ' ' + row.kind + ' ' + row.suite + '/' + row.file + first);
        if (o.verbose && res.message) console.log(res.message.split('\n').map((l) => '    ' + l).join('\n'));
        if (res.result === 'PASS' && !o.keep && res.work) fs.rmSync(res.work, { recursive: true, force: true });
    });
    results.sort((a, b) => (a.row.suite + '/' + a.row.file).localeCompare(b.row.suite + '/' + b.row.file));

    const report = o.report || (o.filters.length || o.kinds.length || o.includeOut ? path.join(runDir, 'report.tsv') : path.join(o.out, 'report.tsv'));
    const clean = (s) => String(s).replace(/[\t\n\r]+/g, ' ').slice(0, 400);
    fs.mkdirSync(path.dirname(report), { recursive: true });
    fs.writeFileSync(report, ['suite\tfile\tkind\ttier\tstatus\tresult\tstage\tmessage',
        ...results.map((x) => [x.row.suite, x.row.file, x.row.kind, x.row.tier, x.row.status, x.result, x.stage || '-', clean(x.message || '-')].join('\t'))].join('\n') + '\n', 'latin1');

    const s = resultSummary(results);
    console.log('\n' + s.text);
    console.log('\nreport: ' + report);
    const failed = results.filter((x) => x.row.status === 'run' && x.result === 'FAIL');
    if (failed.length) {
        console.log('\nFAILED (' + failed.length + '):');
        for (const x of failed) {
            const m = x.message.split('\n').filter(Boolean);
            console.log('  ' + x.row.suite + '/' + x.row.file + ' [' + x.stage + '] ' + (m[0].startsWith('// RUN:') && m[1] ? m[1] : m[0]));
        }
    }
    console.log('\n' + (failed.length ? 'FAIL' : 'OK') + ': ' + s.tot.pass + '/' + s.tot.run + ' run rows pass' +
        (s.tot.xfail ? ', ' + s.tot.xfail + ' xfail' : '') + (o.includeOut ? '; out rows tried: ' + (s.tot.outPass + s.tot.outFail) + ', ' + s.tot.outPass + ' pass' : ''));
    return failed.length ? 1 : 0;
}

function onSignal(sig) {
    for (const c of liveChildren) killGroup(c);
    process.exit(sig === 'SIGINT' ? 130 : 143);
}
process.on('SIGINT', onSignal);
process.on('SIGTERM', onSignal);

module.exports = { parseArgs, exitError, selectedLines, lineErrors, manifestSummary };

if (require.main === module) {
    main().then((code) => process.exit(code), (e) => { console.error('run-jvm-fixtures: ' + (e && e.message || e)); process.exit(2); });
}
