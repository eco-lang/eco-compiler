#!/usr/bin/env node
// run-jvm-e2e.js — the JVM backend's E2E runner (plans/jvm-backend-07-e2e-runner.md). Node only,
// no dependencies; a sibling of run-js-e2e.js over the same corpus with the same directive meaning.
//
// Usage:
//   node test/scripts/run-jvm-e2e.js [--build-dir <build>] [--repo-root <repo>] [--gate G1|G2]
//        [--filter <substr>[,<substr>...]] [--jobs <n>] [--compile-jobs <n>] [--timeout <s>]
//        [--lower-timeout <s>] [--no-compile] [--keep] [--list] [--report <file>]
//        [--jvmc <path>] [--java <path>] [--runtime-jar <path>] [--java-opt <opt>]...
//        [--manifest <file>] [--verbose]
//   node test/scripts/run-jvm-e2e.js --self-test [--gate G1|G2] [--manifest <file>]
//
// Options:
//   --gate G1|G2       the manifest gate to run (default G1)
//   --filter, -f       comma-separated substrings of "<suite>/<Test>"; default $TEST_FILTER
//   --jobs, -j N       tests lowered and run at once (default 6)
//   --compile-jobs N   Elm compiles at once (default: --jobs)
//   --timeout S        program run time limit, seconds (default 60)
//   --lower-timeout S  eco-jvmc time limit, seconds (default 120)
//   --no-compile       use whatever .mlir the corpus holds; never run the Elm compiler
//   --keep             keep the logs of passing tests too (failures always keep theirs)
//   --list             print the selected tests and exit
//   --report FILE      where the TSV report goes (default <build>/test-jvm/report.tsv)
//   --jvmc PATH        the lowering tool (default $ECO_JVMC, else
//                      <build>/runtime/src/codegen/jvm/eco-jvmc)
//   --java PATH        the JDK's java (default $ECO_JAVA, else <build>/toolchain/jdk/bin/java)
//   --runtime-jar PATH runtime + kernel jar (default <build>/jvm/eco-runtime.jar)
//   --java-opt OPT     an extra JVM option before the main class (repeatable)
//   --manifest FILE    test list (default <repo>/test/jvm/manifest.tsv; columns suite, test, gate, ...)
//   --self-test        run the directive parser/matcher and classifier tests, then parse every
//                      source of the gate and print the directive census; exit 1 on any failure
//
// Stages per test (each failure is reported with its stage and class):
//   parse    the test's directives (jvm-e2e/directives.js, a port of test/CheckPatterns.hpp).
//   compile  Elm -> MLIR bytecode under the JVM profile, through test/scripts/jvm-compile-corpus.sh
//            (`one <suite> <Test>`): shadow tree <build>/test-jvm/<suite>/, private ECO_HOME
//            <build>/test-jvm/eco-home, config <build>/test-jvm/configs/jvm.json (from
//            test/jvm/eco-jvm-profile.json), output <build>/test-jvm/corpus/jvm/<suite>/<Test>.mlir
//            and .status (ok | compile-fail | verify-fail). See "Staleness" below.
//   lower    eco-jvmc <Test>.mlir -o <build>/test-jvm/jars/<suite>/<Test>.jar; skipped when the jar
//            is newer than the .mlir and was made by the same eco-jvmc (real path and mtime,
//            recorded in <Test>.jar.jvmc).
//   run      java -Xverify:all [--java-opt...] -cp <eco-runtime.jar>:<Test>.jar eco.program.Main,
//            stdin /dev/null (or the -- STDIN: text), stdout and stderr on one file descriptor
//            (run.log; the combined output keeps the order of the writes), time limit.
//   match    the exit status (-- EXIT:, default 0) and the CHECK family against that output,
//            CheckOrder::Unordered as the Elm E2E hosts (ElmE2ETestBase.hpp verifyE2EPatterns).
//
// Staleness of the compile stage. A test is recompiled when its .mlir or .status is missing, the
// .mlir is older than the test source, the suite's elm.json or any helper module of the suite
// (a src/*.elm without a top-level `main`), or the compile key changed. The compile key is
// sha256(eco-jvm-profile.json) + the newest mtime of guida.js and compiler/bin/index.js; it is
// stored per test in <build>/test-jvm/jars/<suite>/<Test>.compile-key together with the .mlir's
// mtime when the runner compiled or adopted it. A .mlir without a key (made by
// jvm-compile-corpus.sh itself) is adopted when it is newer than the profile and the compiler.
//
// Directives: see jvm-e2e/directives.js. This is a second reader of the grammar, like the JS
// runner's (program-tests.md): CheckPatterns.hpp is authoritative, and a directive added there
// must be added here in the same change. An unknown `-- NAME:` directive or CHECK variant is a
// parse error; `-- SKIP-JVM: <reason>` (reason mandatory) skips a test on the JVM.
//
// Outputs: <build>/test-jvm/report.tsv (header: suite test status stage class ms message;
// status PASS | FAIL | SKIP), per-test logs under <build>/test-jvm/logs/<suite>/<Test>/
// (compile.log, lower.log, run.log, failure.txt), kept for failures (all with --keep). Prints one
// line per test, a summary by stage and class; exit status 1 if any test failed, 2 on a runner
// error, else 0.
'use strict';

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { spawn } = require('child_process');
const D = require('./jvm-e2e/directives');
const C = require('./jvm-e2e/classify');

const OUTPUT_LIMIT = 32 * 1024 * 1024;

// --- Arguments ------------------------------------------------------------------------------------

function parseArgs(argv) {
    const opts = {
        buildDir: null,
        repoRoot: path.resolve(__dirname, '..', '..'),
        gate: 'G1',
        filters: [],
        jobs: 6,
        compileJobs: null,
        timeoutSec: 60,
        lowerTimeoutSec: 120,
        noCompile: false,
        keep: false,
        list: false,
        report: null,
        jvmc: null,
        java: null,
        runtimeJar: null,
        javaOpts: [],
        manifest: null,
        selfTest: false,
        verbose: false,
    };
    let filterGiven = false;
    for (let i = 0; i < argv.length; i++) {
        const a = argv[i];
        const eq = a.indexOf('=');
        const key = eq > 0 && a.startsWith('--') ? a.slice(0, eq) : a;
        const val = () => {
            if (eq > 0 && a.startsWith('--')) return a.slice(eq + 1);
            if (i + 1 >= argv.length) throw new Error('missing value after ' + a);
            return argv[++i];
        };
        const posInt = (v) => {
            const n = parseInt(v, 10);
            if (!(n >= 1)) throw new Error(key + ' needs a positive integer, got ' + v);
            return n;
        };
        switch (key) {
            case '--build-dir': opts.buildDir = path.resolve(val()); break;
            case '--repo-root': opts.repoRoot = path.resolve(val()); break;
            case '--gate': opts.gate = val(); break;
            case '--filter': case '-f':
                filterGiven = true;
                opts.filters.push(...val().split(',').map((s) => s.trim()).filter(Boolean));
                break;
            case '--jobs': case '-j': opts.jobs = posInt(val()); break;
            case '--compile-jobs': opts.compileJobs = posInt(val()); break;
            case '--timeout': opts.timeoutSec = posInt(val()); break;
            case '--lower-timeout': opts.lowerTimeoutSec = posInt(val()); break;
            case '--no-compile': opts.noCompile = true; break;
            case '--keep': opts.keep = true; break;
            case '--list': opts.list = true; break;
            case '--report': opts.report = path.resolve(val()); break;
            case '--jvmc': opts.jvmc = path.resolve(val()); break;
            case '--java': opts.java = path.resolve(val()); break;
            case '--runtime-jar': opts.runtimeJar = path.resolve(val()); break;
            case '--java-opt': opts.javaOpts.push(val()); break;
            case '--manifest': opts.manifest = path.resolve(val()); break;
            case '--self-test': opts.selfTest = true; break;
            case '--verbose': case '-v': opts.verbose = true; break;
            case '--help': case '-h':
                console.log(fs.readFileSync(__filename, 'utf8').split('\n').slice(1)
                    .filter((l, k, all) => all.slice(0, k + 1).every((x) => x.startsWith('//')))
                    .map((l) => l.replace(/^\/\/ ?/, '')).join('\n'));
                process.exit(0);
                break;
            default:
                throw new Error('unknown argument: ' + a + ' (see --help)');
        }
    }
    if (!['G1', 'G2'].includes(opts.gate)) throw new Error('--gate must be G1 or G2, got ' + opts.gate);
    if (!filterGiven && process.env.TEST_FILTER) {
        opts.filters = process.env.TEST_FILTER.split(',').map((s) => s.trim()).filter(Boolean);
    }
    if (!opts.buildDir) opts.buildDir = path.join(opts.repoRoot, 'build');
    const b = opts.buildDir;
    opts.out = path.join(b, 'test-jvm');
    opts.jvmc = opts.jvmc || (process.env.ECO_JVMC && path.resolve(process.env.ECO_JVMC)) ||
        path.join(b, 'runtime', 'src', 'codegen', 'jvm', 'eco-jvmc');
    opts.java = opts.java || (process.env.ECO_JAVA && path.resolve(process.env.ECO_JAVA)) ||
        path.join(b, 'toolchain', 'jdk', 'bin', 'java');
    opts.runtimeJar = opts.runtimeJar || path.join(b, 'jvm', 'eco-runtime.jar');
    opts.manifest = opts.manifest || path.join(opts.repoRoot, 'test', 'jvm', 'manifest.tsv');
    opts.report = opts.report || path.join(opts.out, 'report.tsv');
    opts.compileJobs = opts.compileJobs || opts.jobs;
    return opts;
}

// --- Manifest -------------------------------------------------------------------------------------

function readManifest(file, gate) {
    const lines = fs.readFileSync(file, 'utf8').split('\n').filter((l) => l.trim());
    const header = lines.shift().split('\t');
    const si = header.indexOf('suite'), ti = header.indexOf('test'), gi = header.indexOf('gate');
    if (si < 0 || ti < 0 || gi < 0) throw new Error(file + ': header needs suite, test and gate columns');
    const tests = [];
    for (const l of lines) {
        const c = l.split('\t');
        if (c[gi] === gate) tests.push({ suite: c[si], name: c[ti], id: c[si] + '/' + c[ti] });
    }
    return tests;
}

// --- Files and processes ----------------------------------------------------------------------------

function mtimeMs(file) {
    try { return fs.statSync(file).mtimeMs; } catch (e) { return -1; }
}

// Text inside the runner is a "byte string" (latin1-decoded bytes): sources, compiler and program
// output are matched byte for byte, as CheckPatterns.hpp does on std::string. bin() converts back to
// UTF-8 text for the console; files are written with 'latin1', which restores the bytes.
function readOr(file, dflt) {
    try { return fs.readFileSync(file, 'latin1'); } catch (e) { return dflt; }
}

function bin(s) { return Buffer.from(String(s), 'latin1').toString('utf8'); }

function writeText(file, s) { fs.writeFileSync(file, s, 'latin1'); }

function isExecutable(file) {
    try { fs.accessSync(file, fs.constants.X_OK); return fs.statSync(file).isFile(); } catch (e) { return false; }
}

// Runs a command; resolves {code, signal, timedOut, outputLimit, output, timeoutSec}. With
// options.outFile the child's stdout and stderr are one file descriptor on that file, so the
// combined output keeps the exact order of the writes (two pipes would interleave them by
// arrival); otherwise both go through pipes.
function run(cmd, args, options = {}) {
    const timeoutSec = options.timeoutSec || 0;
    return new Promise((resolve) => {
        const fds = [];
        let stdinSpec;
        if ((options.stdin === undefined || options.stdin === null) && !options.stdinDelay) {
            stdinSpec = fs.openSync('/dev/null', 'r');
            fds.push(stdinSpec);
        } else stdinSpec = 'pipe';
        let outSpec = 'pipe';
        if (options.outFile) { outSpec = fs.openSync(options.outFile, 'w'); fds.push(outSpec); }
        let child;
        try {
            child = spawn(cmd, args, { cwd: options.cwd, env: options.env || process.env,
                                       stdio: [stdinSpec, outSpec, outSpec] });
        } catch (e) {
            for (const fd of fds) fs.closeSync(fd);
            resolve({ code: -1, signal: null, timedOut: false, outputLimit: 0, output: String(e), timeoutSec });
            return;
        }
        for (const fd of fds) fs.closeSync(fd);
        const chunks = [];
        let size = 0, outputLimit = 0;
        const overLimit = () => { outputLimit = OUTPUT_LIMIT; child.kill('SIGKILL'); };
        let poll = null;
        if (options.outFile) {
            poll = setInterval(() => { if (!outputLimit && mtimeMs(options.outFile) >= 0 &&
                                           fs.statSync(options.outFile).size > OUTPUT_LIMIT) overLimit(); }, 250);
        } else {
            const onData = (d) => {
                if (outputLimit) return;
                size += d.length;
                if (size > OUTPUT_LIMIT) { overLimit(); return; }
                chunks.push(d);
            };
            child.stdout.on('data', onData);
            child.stderr.on('data', onData);
        }
        let spawnError = '';
        child.on('error', (e) => { spawnError += String(e) + '\n'; });
        let stdinTimer = null;
        if (stdinSpec === 'pipe') {
            child.stdin.on('error', () => {});
            const feed = () => child.stdin.end(Buffer.from(options.stdin === null || options.stdin === undefined ? '' : options.stdin, 'latin1'));
            if (!options.stdinDelay) feed();
            else stdinTimer = setTimeout(feed, options.stdinDelay);
        }
        let timedOut = false;
        const timer = timeoutSec ? setTimeout(() => { timedOut = true; child.kill('SIGKILL'); }, timeoutSec * 1000) : null;
        child.on('close', (code, signal) => {
            if (timer) clearTimeout(timer);
            if (stdinTimer) clearTimeout(stdinTimer);
            if (poll) clearInterval(poll);
            let out;
            if (options.outFile) {
                let buf = Buffer.alloc(0);
                try { buf = fs.readFileSync(options.outFile); } catch (e) { /* none */ }
                if (buf.length > OUTPUT_LIMIT) { buf = buf.subarray(0, OUTPUT_LIMIT); outputLimit = OUTPUT_LIMIT; }
                out = buf.toString('latin1');
            } else out = Buffer.concat(chunks).toString('latin1');
            resolve({ code, signal: timedOut || outputLimit ? null : signal, timedOut, outputLimit,
                      output: out + spawnError, timeoutSec });
        });
    });
}

async function pool(items, jobs, fn) {
    let next = 0;
    const worker = async () => {
        while (next < items.length) {
            const i = next++;
            await fn(items[i], i);
        }
    };
    await Promise.all(Array.from({ length: Math.min(jobs, items.length) }, worker));
}

let prlimitPath;
function findPrlimit() {
    if (prlimitPath !== undefined) return prlimitPath;
    prlimitPath = null;
    for (const dir of (process.env.PATH || '').split(path.delimiter).concat(['/usr/bin', '/bin'])) {
        if (dir && isExecutable(path.join(dir, 'prlimit'))) { prlimitPath = path.join(dir, 'prlimit'); break; }
    }
    return prlimitPath;
}

// --- Compile stage --------------------------------------------------------------------------------

function corpusPaths(opts, t) {
    const d = path.join(opts.out, 'corpus', 'jvm', t.suite);
    return { mlir: path.join(d, t.name + '.mlir'), status: path.join(d, t.name + '.status'),
             log: path.join(d, t.name + '.log') };
}

// The compile key and the inputs every test shares (see the header).
function compileKey(opts) {
    const profile = path.join(opts.repoRoot, 'test', 'jvm', 'eco-jvm-profile.json');
    const guida = process.env.GUIDA_JS_PATH || path.join(opts.buildDir, 'compiler', 'build-xhr', 'bin', 'guida.js');
    const index = path.join(opts.repoRoot, 'compiler', 'bin', 'index.js');
    const profileHash = crypto.createHash('sha256').update(readOr(profile, '')).digest('hex').slice(0, 16);
    const compilerMtime = Math.floor(Math.max(mtimeMs(guida), mtimeMs(index)));
    return { key: 'profile=' + profileHash + ' compiler=' + compilerMtime,
             floorMtime: Math.max(compilerMtime, mtimeMs(profile)), guida };
}

// Per suite: the newest mtime among elm.json and the helper modules (src/*.elm without `main`).
const suiteInputCache = new Map();
function suiteInputsMtime(opts, suite) {
    if (suiteInputCache.has(suite)) return suiteInputCache.get(suite);
    const dir = path.join(opts.repoRoot, 'test', suite);
    let newest = mtimeMs(path.join(dir, 'elm.json'));
    const walk = (d) => {
        let entries = [];
        try { entries = fs.readdirSync(d, { withFileTypes: true }); } catch (e) { return; }
        for (const e of entries) {
            const p = path.join(d, e.name);
            if (e.isDirectory()) walk(p);
            else if (e.name.endsWith('.elm') && !/^main[ \t:=\n]/m.test(readOr(p, '')) &&
                     !/^-- COMPILE-ERROR:/m.test(readOr(p, ''))) {
                newest = Math.max(newest, mtimeMs(p));
            }
        }
    };
    walk(path.join(dir, 'src'));
    suiteInputCache.set(suite, newest);
    return newest;
}

function keyFile(opts, t) { return path.join(opts.out, 'jars', t.suite, t.name + '.compile-key'); }

function writeKey(opts, t, ck) {
    const p = corpusPaths(opts, t);
    fs.mkdirSync(path.dirname(keyFile(opts, t)), { recursive: true });
    fs.writeFileSync(keyFile(opts, t), JSON.stringify({ key: ck.key, mlirMtimeMs: mtimeMs(p.mlir) }) + '\n');
}

// -> 'fresh' | 'adopt' | a reason string for recompiling.
function staleness(opts, t, ck) {
    const p = corpusPaths(opts, t);
    const status = readOr(p.status, '').trim();
    if (!status) return 'no .status';
    const mlirM = mtimeMs(p.mlir);
    // A compile failure has no .mlir: its .status file's mtime stands in.
    const outM = status === 'compile-fail' ? mtimeMs(p.status) : mlirM;
    if (outM < 0) return 'no .mlir';
    const src = path.join(opts.repoRoot, 'test', t.suite, 'src', t.name + '.elm');
    if (outM < Math.max(mtimeMs(src), suiteInputsMtime(opts, t.suite))) return 'source newer';
    let stamp = null;
    try { stamp = JSON.parse(fs.readFileSync(keyFile(opts, t), 'utf8')); } catch (e) { /* none */ }
    if (stamp && stamp.mlirMtimeMs === mlirM) {
        return stamp.key === ck.key ? 'fresh' : 'profile or compiler changed';
    }
    // Made outside this runner (jvm-compile-corpus.sh): adopt it if it postdates profile and compiler.
    return outM >= ck.floorMtime ? 'adopt' : 'older than profile or compiler';
}

async function compileStage(opts, tests, results) {
    const ck = compileKey(opts);
    const script = path.join(opts.repoRoot, 'test', 'scripts', 'jvm-compile-corpus.sh');
    if (!fs.existsSync(ck.guida)) throw new Error('missing ' + ck.guida + ' (build the `guida` target first)');
    const stale = [];
    let adopted = 0, fresh = 0;
    for (const t of tests) {
        const s = staleness(opts, t, ck);
        if (s === 'fresh') fresh++;
        else if (s === 'adopt') { adopted++; writeKey(opts, t, ck); }
        else { t.staleReason = s; stale.push(t); }
    }
    console.log('Compile: ' + fresh + ' up to date, ' + adopted + ' adopted from the corpus, ' +
        stale.length + ' to compile (' + ck.key + ')');
    if (!stale.length) return;
    const env = Object.assign({}, process.env, { BUILD: opts.buildDir, GUIDA_JS_PATH: ck.guida });
    // The script's `one` mode runs `setup` itself when the config or the suite's shadow is missing;
    // do it once here so parallel compiles never race on it.
    const needSetup = !fs.existsSync(path.join(opts.out, 'configs', 'jvm.json')) ||
        stale.some((t) => !fs.existsSync(path.join(opts.out, t.suite, 'src')));
    if (needSetup) {
        console.log('Compile: setting up the shadow projects (jvm-compile-corpus.sh setup)');
        const r = await run('bash', [script, 'setup'], { env });
        if (r.code !== 0) throw new Error('jvm-compile-corpus.sh setup failed (exit ' + r.code + '):\n' + r.output.slice(-4000));
    }
    const compileOne = async (t) => {
        const logDir = path.join(opts.out, 'logs', t.suite, t.name);
        fs.mkdirSync(logDir, { recursive: true });
        const r = await run('bash', [script, 'one', t.suite, t.name], { env });
        const p = corpusPaths(opts, t);
        writeText(path.join(logDir, 'compile.log'),
            '$ BUILD=' + opts.buildDir + ' bash ' + script + ' one ' + t.suite + ' ' + t.name +
            '\n(recompiled: ' + t.staleReason + ')\n' + r.output + '\n--- compiler log (' + p.log + ') ---\n' +
            readOr(p.log, '(none)\n'));
        if (r.code !== 0) {
            results.set(t.id, fail('compile', 'compile-tool', 'jvm-compile-corpus.sh exit ' + r.code + ': ' +
                C.firstLine(r.output)));
            return;
        }
        writeKey(opts, t, ck);
        if (opts.verbose) console.log('  compiled ' + t.id + ': ' + readOr(p.status, '?').trim());
    };
    // The first compile of each suite runs alone (it settles the package and project caches, as
    // jvm-compile-corpus.sh's compile_list does), the rest in parallel.
    const firsts = [], rest = [];
    const seen = new Set();
    for (const t of stale) (seen.has(t.suite) ? rest : firsts).push(t), seen.add(t.suite);
    for (const t of firsts) await compileOne(t);
    await pool(rest, opts.compileJobs, compileOne);
}

// --- Results --------------------------------------------------------------------------------------

function fail(stage, cls, message, detail) {
    return { status: 'FAIL', stage, cls, message: C.cell(message), detail: detail || '' };
}

// --- One test: lower, run, match ------------------------------------------------------------------

async function runTest(opts, t, results) {
    const started = Date.now();
    const p = corpusPaths(opts, t);
    const logDir = path.join(opts.out, 'logs', t.suite, t.name);
    fs.mkdirSync(logDir, { recursive: true });
    const done = (res) => {
        res.ms = Date.now() - started;
        results.set(t.id, res);
        if (res.status === 'FAIL') {
            writeText(path.join(logDir, 'failure.txt'),
                'FAIL ' + res.stage + ' [' + res.cls + ']: ' + res.message + '\n\n' + (res.detail || '') + '\n');
        }
        return res;
    };

    // compile (outcome)
    const status = readOr(p.status, '').trim();
    if (t.d.compileError !== null) {
        if (status === 'ok' || status === 'verify-fail') {
            return done(fail('compile', 'compile-error-expected',
                'compiled, but a compile error was expected (-- COMPILE-ERROR: ' + t.d.compileError + ')'));
        }
        if (status !== 'compile-fail') return done(fail('compile', 'no-mlir', 'no compile outcome (' + p.status + ')'));
        const log = readOr(p.log, '');
        const diag = D.verifyPatterns(log, t.d.patterns);
        if (diag) return done(fail('match', C.classifyMatch(diag), diag, '--- compiler output ---\n' + log.slice(0, 8000)));
        return done({ status: 'PASS', stage: 'match', cls: '', message: 'compile error as expected' });
    }
    if (!status) {
        return done(fail('compile', 'no-mlir', opts.noCompile
            ? 'no compiled .mlir in the corpus (--no-compile): ' + p.mlir
            : 'no compile outcome: ' + p.status));
    }
    if (status === 'compile-fail') {
        return done(fail('compile', 'compile-fail', 'Elm compile failed: ' + C.firstLine(readOr(p.log, '')),
            readOr(p.log, '')));
    }
    if (status === 'verify-fail') {
        const err = readOr(p.mlir.replace(/\.mlir$/, '.ecoc.mlir'), '');
        return done(fail('compile', 'verify-fail', 'ecoc rejected the MLIR: ' + C.firstLine(err), err.slice(0, 8000)));
    }
    if (status !== 'ok' || !fs.existsSync(p.mlir)) {
        return done(fail('compile', 'no-mlir', 'compile status "' + status + '" without ' + p.mlir));
    }
    // lower
    const jar = path.join(opts.out, 'jars', t.suite, t.name + '.jar');
    fs.mkdirSync(path.dirname(jar), { recursive: true });
    const jarM = mtimeMs(jar);
    // The jar's lowering tool (path and mtime) is recorded beside it, so switching tools relowers.
    const toolStamp = jar + '.jvmc';
    const tool = fs.realpathSync(opts.jvmc) + ' ' + Math.floor(mtimeMs(opts.jvmc));
    if (jarM < 0 || jarM < mtimeMs(p.mlir) || readOr(toolStamp, '') !== tool) {
        try { fs.unlinkSync(jar); } catch (e) { /* none */ }
        try { fs.unlinkSync(toolStamp); } catch (e) { /* none */ }
        const r = await run(opts.jvmc, [p.mlir, '-o', jar], { timeoutSec: opts.lowerTimeoutSec });
        if (fs.existsSync(jar)) writeText(toolStamp, tool);
        writeText(path.join(logDir, 'lower.log'),
            '$ ' + opts.jvmc + ' ' + p.mlir + ' -o ' + jar + '\n' + r.output +
            '\n(exit ' + r.code + (r.signal ? ', signal ' + r.signal : '') + (r.timedOut ? ', timed out' : '') + ')\n');
        const bad = C.classifyLower(r, fs.existsSync(jar));
        if (bad) {
            try { fs.unlinkSync(jar); } catch (e) { /* none */ }
            try { fs.unlinkSync(toolStamp); } catch (e) { /* none */ }
            return done(fail('lower', bad.cls, bad.message, r.output.slice(0, 8000)));
        }
    } else {
        writeText(path.join(logDir, 'lower.log'), '(jar up to date: ' + jar + ')\n');
    }

    // run
    let env;
    try {
        const base = Object.assign({}, process.env);
        if (t.needsPort) base.ECO_TEST_PORT = String(await require('./test-port').pickFreePort());
        env = Object.assign({}, base);
        for (const [name, value] of t.d.env) env[bin(name)] = bin(D.expandVars(value, (n) => base[bin(n)]));
        for (const name of t.d.unset) delete env[name];
    } catch (e) {
        return done(fail('run', 'directive-error', 'bad test directive: ' + (e.message || e)));
    }
    const sep = process.platform === 'win32' ? ';' : ':';
    // -- FLAGS: the JSON goes to the kernel through a UTF-8 file (no locale-dependent argv decoding).
    const flagOpts = [];
    if (t.d.flags !== null) {
        const flagsFile = path.join(path.dirname(jar), t.name + '.flags.json');
        writeText(flagsFile, t.d.flags);
        flagOpts.push('-Deco.flags.file=' + flagsFile);
    }
    const javaArgv = [opts.java, '-Xverify:all', ...opts.javaOpts, ...flagOpts, '-cp', opts.runtimeJar + sep + jar, 'eco.program.Main'];
    const argv = t.d.fsize === null ? javaArgv : [findPrlimit(), '--fsize=' + t.d.fsize + ':' + t.d.fsize, ...javaArgv];
    const r = await run(argv[0], argv.slice(1), {
        env, stdin: t.d.stdin, stdinDelay: t.d.stdinDelay, timeoutSec: opts.timeoutSec, cwd: path.dirname(jar),
        outFile: path.join(logDir, 'run.log'),
    });
    const expectedExit = t.d.exit === null ? 0 : t.d.exit;
    writeText(path.join(logDir, 'run.cmd'), argv.join(' ') + '\n(exit ' + r.code +
        (r.signal ? ', signal ' + r.signal : '') + (r.timedOut ? ', timed out' : '') + ', expected ' + expectedExit + ')\n');
    const outTail = '--- output (' + path.join(logDir, 'run.log') + ') ---\n' + r.output.slice(0, 4000);

    // match
    const runBad = C.classifyRun(r, expectedExit, false);
    if (runBad) return done(fail('run', runBad.cls, runBad.message, outTail));
    const diag = D.verifyPatterns(r.output, t.d.patterns);
    if (diag) {
        const cause = C.classifyRun(r, expectedExit, true);
        if (cause) return done(fail('run', cause.cls, cause.message + ' (and: ' + diag + ')', outTail));
        return done(fail('match', C.classifyMatch(diag), diag, outTail));
    }
    return done({ status: 'PASS', stage: 'match', cls: '', message: '' });
}

// --- Report ---------------------------------------------------------------------------------------

function writeReport(opts, tests, results) {
    const rows = ['suite\ttest\tstatus\tstage\tclass\tms\tmessage'];
    for (const t of tests) {
        const r = results.get(t.id);
        rows.push([t.suite, t.name, r.status, r.stage, r.cls, r.ms || 0, C.cell(r.message)].join('\t'));
    }
    fs.mkdirSync(path.dirname(opts.report), { recursive: true });
    writeText(opts.report, rows.join('\n') + '\n');
}

function printSummary(opts, tests, results) {
    let passed = 0, failed = 0, skipped = 0;
    const byClass = new Map();
    for (const t of tests) {
        const r = results.get(t.id);
        if (r.status === 'PASS') passed++;
        else if (r.status === 'SKIP') skipped++;
        else {
            failed++;
            const k = r.stage + '\t' + r.cls;
            byClass.set(k, (byClass.get(k) || 0) + 1);
        }
    }
    if (byClass.size) {
        console.log('\nFailures by stage and class:');
        const order = ['parse', 'compile', 'lower', 'run', 'match'];
        [...byClass.entries()]
            .sort((a, b) => order.indexOf(a[0].split('\t')[0]) - order.indexOf(b[0].split('\t')[0]) || b[1] - a[1])
            .forEach(([k, n]) => {
                const [stage, cls] = k.split('\t');
                console.log('  ' + String(n).padStart(5) + '  ' + stage.padEnd(8) + ' ' + cls);
            });
    }
    console.log('\nJVM E2E (' + opts.gate + '): tests run: ' + (passed + failed) + ', passed: ' + passed +
        ', failed: ' + failed + ', skipped: ' + skipped);
    console.log('Report: ' + opts.report + '; logs of failures: ' + path.join(opts.out, 'logs'));
    return failed;
}

// --- Main -----------------------------------------------------------------------------------------

async function main() {
    const opts = parseArgs(process.argv.slice(2));
    if (opts.selfTest) return require('./jvm-e2e/selftest').run(opts, readManifest);

    let tests = readManifest(opts.manifest, opts.gate);
    const total = tests.length;
    if (opts.filters.length) tests = tests.filter((t) => opts.filters.some((f) => t.id.includes(f)));
    if (opts.list) {
        for (const t of tests) console.log(t.id);
        console.log(tests.length + ' of ' + total + ' ' + opts.gate + ' tests');
        return 0;
    }
    console.log('JVM E2E (' + opts.gate + '): ' + tests.length + ' of ' + total + ' tests selected' +
        (opts.filters.length ? ' (filter: ' + opts.filters.join(',') + ')' : '') + ' from ' + opts.manifest);
    if (!tests.length) throw new Error('no test selected');

    // Tools first: fail clearly before any work.
    const missing = [];
    if (!isExecutable(opts.jvmc)) missing.push('eco-jvmc: ' + opts.jvmc + ' (build target eco-jvmc, or pass --jvmc)');
    if (!isExecutable(opts.java)) missing.push('java: ' + opts.java + ' (build target jvm-jdk, or pass --java)');
    if (!fs.existsSync(opts.runtimeJar)) missing.push('runtime jar: ' + opts.runtimeJar + ' (build target jvm-runtime)');
    if (missing.length) throw new Error('missing tools:\n  ' + missing.join('\n  '));

    // A fresh log directory per selected test.
    for (const t of tests) fs.rmSync(path.join(opts.out, 'logs', t.suite, t.name), { recursive: true, force: true });

    const results = new Map();
    // Parse every test's directives.
    const runnable = [];
    for (const t of tests) {
        const src = path.join(opts.repoRoot, 'test', t.suite, 'src', t.name + '.elm');
        let content;
        try { content = fs.readFileSync(src, 'latin1'); } catch (e) {
            results.set(t.id, fail('parse', 'no-source', 'cannot read ' + src));
            continue;
        }
        try { t.d = D.parseTest(content); } catch (e) {
            results.set(t.id, fail('parse', 'directive-error', e.message || String(e)));
            continue;
        }
        t.needsPort = /\$\{ECO_TEST_PORT\}/.test(content);
        if (t.d.skip) results.set(t.id, { status: 'SKIP', stage: 'parse', cls: t.d.skip.cls, message: t.d.skip.reason });
        else if (t.d.fsize !== null && !findPrlimit()) {
            results.set(t.id, { status: 'SKIP', stage: 'parse', cls: 'no-prlimit', message: 'RLIMIT-FSIZE needs prlimit' });
        } else runnable.push(t);
    }

    if (opts.noCompile) console.log('Compile: skipped (--no-compile); using the corpus as it is');
    else await compileStage(opts, runnable.filter((t) => !results.has(t.id)), results);

    const todo = runnable.filter((t) => !results.has(t.id));
    console.log('Lowering and running ' + todo.length + ' tests (' + opts.jobs + ' at once; jvmc ' + opts.jvmc + ')');
    await pool(todo, opts.jobs, async (t) => {
        let res;
        try { res = await runTest(opts, t, results); } catch (e) {
            res = fail('run', 'runner-error', String(e && e.stack || e));
            results.set(t.id, res);
        }
        console.log(res.status === 'PASS' ? '  PASS ' + t.id + ' (' + res.ms + ' ms)'
            : '  FAIL ' + t.id + ' ' + res.stage + ' [' + res.cls + ']: ' + bin(res.message));
    });
    for (const t of tests) {
        const r = results.get(t.id);
        if (!todo.includes(t)) {
            if (r.status === 'SKIP') console.log('  SKIP ' + t.id + ': ' + bin(r.message));
            else console.log('  FAIL ' + t.id + ' ' + r.stage + ' [' + r.cls + ']: ' + bin(r.message));
        }
        // Logs: kept for failures, removed for passes (unless --keep).
        const logDir = path.join(opts.out, 'logs', t.suite, t.name);
        if (r.status === 'FAIL' && !fs.existsSync(path.join(logDir, 'failure.txt'))) {
            fs.mkdirSync(logDir, { recursive: true });
            writeText(path.join(logDir, 'failure.txt'), 'FAIL ' + r.stage + ' [' + r.cls + ']: ' + r.message + '\n');
        }
        if (r.status !== 'FAIL' && !opts.keep) fs.rmSync(logDir, { recursive: true, force: true });
    }
    writeReport(opts, tests, results);
    return printSummary(opts, tests, results) ? 1 : 0;
}

if (require.main === module) {
    main().then((code) => { process.exitCode = code; }, (e) => {
        console.error('run-jvm-e2e: ' + (e && e.message || e));
        if (process.env.RUN_JVM_E2E_DEBUG) console.error(e && e.stack);
        process.exitCode = 2;
    });
} else {
    module.exports = { parseArgs, readManifest, compileKey, staleness, corpusPaths, run };
}
