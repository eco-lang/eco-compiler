#!/usr/bin/env node
// run-jvm-e2e.js — the JVM backend's E2E runner (plans/jvm-backend-07-e2e-runner.md, extended to
// every suite by plans/jvm-phase2-03-runner.md). Node only, no dependencies; a sibling of
// run-js-e2e.js over the same corpus with the same directive meaning.
//
// Usage:
//   node test/scripts/run-jvm-e2e.js [selection] [options]
//   node test/scripts/run-jvm-e2e.js --self-test [selection]
//
// Selection (test/jvm/manifest.tsv, written by `test/jvm/jvm_corpus.py manifest`):
//   --tier T[,T]       e2e (the 22 suites the native `test` binary registers, 1,919 tests),
//                      stress (stress-elm, 115), out (suites no native runner runs), all (e2e+stress)
//   --suite S[,S]      these suites (with no --tier: their e2e and stress rows)
//   --gate G1|G2[,..]  phase 1's gates (subsets of tier e2e); the default when neither --tier nor
//                      --suite is given is --gate G1, as before
//   --filter, -f       comma-separated substrings of "<suite>/<Test>"; default $TEST_FILTER
//   --list             print the selected tests and a per-suite table, then exit
//
// Options:
//   --jobs, -j N       tests lowered and run at once (default 6)
//   --compile-jobs N   Elm compiles at once (default: --jobs, at most 8)
//   --compile-only     compile (only what is stale) and stop: `--tier e2e --compile-only` is the
//                      resumable whole-corpus compile (also `jvm-compile-corpus.sh e2e`)
//   --no-compile       use whatever .mlir the corpus holds; never run the Elm compiler
//   --timeout S        program run time limit, seconds (default $ECO_TEST_TIMEOUT_SECONDS, else
//                      60, as the native child watchdog); stress runs add the flags' timeoutMs
//   --lower-timeout S  eco-jvmc time limit, seconds (default 120)
//   --stress-flags K=V[,K=V]  the stress tier's flags record: n (numLoops, default 10),
//                      m (maxSize, default 50), seed (default 1), timeout (seconds, default 0),
//                      verbose (0/1). One record per run; startMs is set once, when running starts.
//   --keep             keep the logs and work directories of passing tests too
//   --report FILE      the TSV report. Default: <build>/test-jvm/report.tsv for a whole-tier run
//                      (--tier with no --suite, --gate or --filter); otherwise <run dir>/report.tsv
//                      (one directory per invocation, so concurrent runs never share a report)
//   --baseline FILE    compare with an earlier report: print regressions (PASS -> not PASS) and fixes
//   --jvmc PATH        the lowering tool (default $ECO_JVMC, else
//                      <build>/runtime/src/codegen/jvm/eco-jvmc); a snapshot copy is used
//   --java PATH        the JDK's java (default $ECO_JAVA, else <build>/toolchain/jdk/bin/java)
//   --runtime-jar PATH runtime + kernel jar (default <build>/jvm/eco-runtime.jar)
//   --classpath-prepend DIR  put DIR (classes or a jar) before the runtime jar (repeatable), to
//                      test scratch kernel classes without touching the shared jar
//   --java-opt OPT     an extra JVM option before the main class (repeatable; after the runner's own).
//   --strings-check[=log]  run every program with -Deco.strings.check=true (or =log) and a per-test
//                     record file (eco.runtime.StrCheck; plans/jvm-phase5-02-string-flip.md): a
//                     java.lang.String used as an Elm value whose text is not a literal of the program's
//                     classes fails the test, class `strings`; literal records are counted. The summary
//                     and <report>.strings.tsv list the sites. =true stops a program at the first record
//                     (a literal too, until eco-jvmc emits literal fields); =log records and goes on.
//                      A collector option (-XX:+Use...GC) replaces the runner's default -XX:+UseSerialGC
//   --no-kernel-twins  lower without the kernel twin table (design_docs/jvm-backend/kernel-twins.md),
//                      for A/B. By default the table is the runtime jar's META-INF/eco/kernel-twins.tsv,
//                      else <build>/jvm/kernel-twins.tsv, else none; its sha256 is part of each jar's
//                      lowering stamp, so a changed table lowers again
//   --no-native-access do not pass --enable-native-access=ALL-UNNAMED (passed by default to every
//                      program, stress tier included, so eco.kernel.io.Posix's FFM calls are allowed;
//                      without it the kernels use their ProcessBuilder fallback)
//   --no-hosts         do not put the Java port hosts (jvm/test/hosts) on the classpath
//   --manifest FILE    test list (default <repo>/test/jvm/manifest.tsv)
//   --build-dir, --repo-root, --verbose
//   --self-test        the directive parser/matcher and classifier unit cases, then a parse of
//                      every selected source (default: every manifest row) with a census
//
// Box census (plans/jvm-phase4-01-box-census.md; the agent: jvm/tools/boxcensus, target jvm-box-census):
//   --enforce-boxes    a test with `-- BOXES: n` fails, class `boxes`, when its run makes more than n
//                      boxed Int/Float/Char OUTSIDE the run-time allow-list (`-- XFAIL-BOXES:` inverts it).
//                      JVM difference from the native runner, which counts every box: causes the JVM
//                      cannot avoid (design_docs/jvm-backend/box-allowlist.md, `box-allowlist runtime`:
//                      W1 wide layouts, W3 the array convention, U1 under-application, ...) are not
//                      counted against n. The summary shows both numbers and flags a test that passes
//                      only because of the allow-list.
//                      The default since phase 4 sub-plan 09.
//   --no-enforce-boxes report only: the BOXES tests still run under the agent and the summary lists each
//                      one's count and its verdict if enforced
//   --box-allow FILE   that allow-list (default <repo>/design_docs/jvm-backend/box-allowlist.md; the
//                      same list --box-forbid uses unless given its own); `none` counts every box
//   --box-census       run every selected test under the agent and write the tier census: per test
//                      (--box-census-out, default <build>/test-jvm/box-census.tsv for a whole `--tier e2e`
//                      run, box-census-<tiers>.tsv for another whole-tier run, else <run dir>/box-census.tsv),
//                      per cause (.causes.tsv) and per site (.sites.tsv)
//   --box-census-out FILE  the tier census's per-test file
//   --box-forbid[=ALLOW]  run every selected test under the agent in forbid mode: a box whose cause is not
//                      on the allow-list (default <repo>/design_docs/jvm-backend/box-allowlist.md, its
//                      `box-allowlist runtime` block) throws; the test fails, class `box-forbidden`
//   --box-stacks N     with --box-census: every N-th box of a site records its five callers
//                      (<census>.stacks.tsv per test, in the run directory with --keep); BOXES tests use 1
//   --box-agent JAR    the agent (default <build>/jvm/eco-box-census.jar)
//
// Stages per test (each failure is reported with its stage and class):
//   parse    the test's directives (jvm-e2e/directives.js, a port of test/CheckPatterns.hpp).
//   compile  Elm -> MLIR bytecode under the JVM profile, through test/scripts/jvm-compile-corpus.sh
//            (`one <suite> <Test>`): shadow tree <build>/test-jvm/<suite>/ (made for every suite;
//            elm.json refreshed when the source's differs), private ECO_HOME, config
//            <build>/test-jvm/configs/jvm.json (= test/jvm/eco-jvm-profile.json), the suite's
//            --local-package flags as its native *Test.hpp; output
//            <build>/test-jvm/corpus/jvm/<suite>/<Test>.mlir and .status (ok | compile-fail |
//            verify-fail). A COMPILE-ERROR test passes when the compile fails and its CHECKs match
//            the compiler output (ElmE2ETestBase.hpp runCompileErrorTest). Per-test lock.
//   lower    eco-jvmc <Test>.mlir -> <build>/test-jvm/jars/<suite>/<Test>.jar (written under a
//            temporary name, renamed); skipped when the jar is newer than the .mlir and was made
//            by the same eco-jvmc (real path and mtime, in <Test>.jar.jvmc). Per-test lock.
//   run      java -Xverify:all --enable-native-access=ALL-UNNAMED -XX:+UseSerialGC [--java-opt...] -cp [prepend:]<runtime jar>[:hosts]:<Test>.jar
//            eco.program.Main, in a fresh work directory (cwd), its own process group (killed
//            whole on timeout and after exit), stdin /dev/null (or the -- STDIN: text), stdout and
//            stderr on one file descriptor (run.log, in write order; the runtime log, Debug.log,
//            is on stderr, so this is native's "runtime log + raw output" of process mode, in
//            write order). Environment: the runner's, plus ECO_TEST_PORT (a free port from
//            20000-29999, reserved against other runner invocations), ECO_TEST_HTTP_URL,
//            ECO_TEST_HTTPS_URL, ECO_TEST_PROXY_URL and CURL_CA_BUNDLE (the in-process HTTP test
//            server, test/scripts/js-e2e-http-server.js; never in the compile's environment), then
//            -- ENV: (with ${VAR} from those) and -- UNSETENV:. -- FLAGS: or the stress flags go
//            to the kernel through -Deco.flags.file. RLIMIT-FSIZE through prlimit.
//   match    the exit status (-- EXIT:, default 0) and the CHECK family against that output,
//            CheckOrder::Unordered as the Elm E2E hosts (ElmE2ETestBase.hpp verifyE2EPatterns).
//
// Staleness of the compile stage. A test is recompiled when its .mlir or .status is missing, the
// .mlir is older than the test source, the suite's elm.json, any helper module of the suite
// (a src/*.elm without a top-level `main`) or any source of the suite's local packages
// (eco-kernel-cpp, system-kernel-cpp, experimental-kernel-cpp: *.elm, *.js, elm.json), or the
// compile key changed. The compile key is sha256(eco-jvm-profile.json) + the newest mtime of
// guida.js and compiler/bin/index.js; it is stored per test in
// <build>/test-jvm/jars/<suite>/<Test>.compile-key together with the .mlir's mtime when the runner
// compiled or adopted it. A .mlir without a key (made by jvm-compile-corpus.sh itself) is adopted
// when it is newer than the profile and the compiler. So a profile change or a compiler rebuild
// invalidates every test, a helper or package change its suites, a test edit that test.
//
// Directives: see jvm-e2e/directives.js. This is a second reader of the grammar, like the JS
// runner's (program-tests.md): CheckPatterns.hpp is authoritative, and a directive added there
// must be added here in the same change. An unknown `-- NAME:` directive or CHECK variant is a
// parse error; `-- SKIP-JVM: <reason>` (reason mandatory) skips a test on the JVM.
//
// Outputs: the report (header: suite test tier kind status stage class ms message; status PASS |
// FAIL | SKIP), beside it <report>.suites.tsv (per suite), <report>.buckets.txt (failures by suite
// and class, distinct unsupported ops, link errors, compile errors) and <report>.kernels.tsv (every
// kernel symbol the selected programs declare, checked against the classpath with javap). Per-test
// logs under <run dir>/logs/<suite>/<Test>/ (compile.log, lower.log, run.log, run.cmd,
// failure.txt), kept for failures (all with --keep); the run directory is
// <build>/test-jvm/runs/<selection>-<time>-<pid>/. Prints one line per test, a per-suite table and
// a summary by stage and class; exit status 1 if any test failed, 2 on a runner error, else 0.
'use strict';

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { spawn } = require('child_process');
const D = require('./jvm-e2e/directives');
const C = require('./jvm-e2e/classify');
const L = require('./jvm-e2e/locks');
const B = require('./jvm-e2e/boxes');
const S = require('./jvm-e2e/strings');

// Whether `-- BOXES:` is enforced without --enforce-boxes / --no-enforce-boxes: on since phase 4
// sub-plan 09 (the bound counts the boxes outside the run-time allow-list).
const ENFORCE_BOXES_DEFAULT = true;

const OUTPUT_LIMIT = 32 * 1024 * 1024;
const TIERS = ['e2e', 'stress', 'out'];

// Local packages per suite: the --local-package flags of the suite's native *Test.hpp (also in
// jvm-compile-corpus.sh suite_flags, which passes them); their sources are compile inputs.
const LOCAL_PACKAGES = {
    'eco-kernel': ['eco-kernel-cpp', 'system-kernel-cpp'],
    'stress-elm': ['eco-kernel-cpp', 'system-kernel-cpp'],
    'eco-system': ['system-kernel-cpp', 'experimental-kernel-cpp'],
    'elm-http': ['system-kernel-cpp'],
};

// --- Arguments ------------------------------------------------------------------------------------

function parseArgs(argv) {
    const opts = {
        buildDir: null,
        repoRoot: path.resolve(__dirname, '..', '..'),
        gates: [],
        tiers: [],
        suites: [],
        filters: [],
        jobs: 6,
        compileJobs: null,
        timeoutSec: null,
        lowerTimeoutSec: 120,
        noCompile: false,
        compileOnly: false,
        keep: false,
        list: false,
        report: null,
        baseline: null,
        jvmc: null,
        java: null,
        runtimeJar: null,
        kernelTwins: true,
        boxStacks: 0,
        javaOpts: [],
        stringsCheck: null,
        nativeAccess: true,
        cpPrepend: [],
        hosts: true,
        stress: { n: 10, m: 50, seed: 1, timeout: 0, verbose: 0 },
        manifest: null,
        selfTest: false,
        verbose: false,
        enforceBoxes: ENFORCE_BOXES_DEFAULT,
        boxCensus: false,
        boxCensusOut: null,
        boxForbid: null,
        boxAgent: null,
        boxAllow: undefined,
    };
    let filterGiven = false;
    const list = (v) => v.split(',').map((s) => s.trim()).filter(Boolean);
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
            if (!(n >= 1) || String(n) !== String(v).trim()) throw new Error(key + ' needs a positive integer, got ' + v);
            return n;
        };
        switch (key) {
            case '--build-dir': opts.buildDir = path.resolve(val()); break;
            case '--repo-root': opts.repoRoot = path.resolve(val()); break;
            case '--gate': opts.gates.push(...list(val())); break;
            case '--tier': opts.tiers.push(...list(val())); break;
            case '--suite': opts.suites.push(...list(val())); break;
            case '--filter': case '-f':
                filterGiven = true;
                opts.filters.push(...list(val()));
                break;
            case '--jobs': case '-j': opts.jobs = posInt(val()); break;
            case '--compile-jobs': opts.compileJobs = posInt(val()); break;
            case '--timeout': opts.timeoutSec = posInt(val()); break;
            case '--lower-timeout': opts.lowerTimeoutSec = posInt(val()); break;
            case '--no-compile': opts.noCompile = true; break;
            case '--compile-only': opts.compileOnly = true; break;
            case '--keep': opts.keep = true; break;
            case '--list': opts.list = true; break;
            case '--report': opts.report = path.resolve(val()); break;
            case '--baseline': opts.baseline = path.resolve(val()); break;
            case '--jvmc': opts.jvmc = path.resolve(val()); break;
            case '--java': opts.java = path.resolve(val()); break;
            case '--runtime-jar': opts.runtimeJar = path.resolve(val()); break;
            case '--classpath-prepend': opts.cpPrepend.push(path.resolve(val())); break;
            case '--java-opt': opts.javaOpts.push(val()); break;
            case '--strings-check': {
                const m = eq > 0 ? a.slice(eq + 1) : 'true';
                if (!['true', 'throw', 'log'].includes(m)) throw new Error('--strings-check takes =log (or =true), got ' + m);
                opts.stringsCheck = m === 'throw' ? 'true' : m;
                break;
            }
            case '--no-native-access': opts.nativeAccess = false; break;
            case '--no-kernel-twins': opts.kernelTwins = false; break;
            case '--box-stacks': opts.boxStacks = parseInt(val(), 10); break;
            case '--no-hosts': opts.hosts = false; break;
            case '--stress-flags':
                for (const kv of list(val())) {
                    const m = /^(n|m|seed|timeout|verbose)=(-?\d+)$/.exec(kv);
                    if (!m) throw new Error('--stress-flags: bad item ' + kv + ' (want n=, m=, seed=, timeout=, verbose=)');
                    opts.stress[m[1]] = parseInt(m[2], 10);
                }
                break;
            case '--manifest': opts.manifest = path.resolve(val()); break;
            case '--self-test': opts.selfTest = true; break;
            case '--enforce-boxes': opts.enforceBoxes = true; break;
            case '--no-enforce-boxes': opts.enforceBoxes = false; break;
            case '--box-census': opts.boxCensus = true; break;
            case '--box-census-out': opts.boxCensus = true; opts.boxCensusOut = path.resolve(val()); break;
            case '--box-forbid':
                opts.boxForbid = eq > 0 ? path.resolve(a.slice(eq + 1)) : path.join(opts.repoRoot, 'design_docs', 'jvm-backend', 'box-allowlist.md');
                break;
            case '--box-agent': opts.boxAgent = path.resolve(val()); break;
            case '--box-allow': { const v = val(); opts.boxAllow = v === 'none' ? null : path.resolve(v); break; }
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
    for (const g of opts.gates) if (!['G1', 'G2'].includes(g)) throw new Error('--gate must be G1 or G2, got ' + g);
    opts.tiers = [...new Set(opts.tiers.flatMap((t) => (t === 'all' ? ['e2e', 'stress'] : [t])))];
    for (const t of opts.tiers) if (!TIERS.includes(t)) throw new Error('--tier must be e2e, stress, out or all, got ' + t);
    if (opts.noCompile && opts.compileOnly) throw new Error('--no-compile and --compile-only exclude each other');
    if (!opts.gates.length && !opts.tiers.length && !opts.suites.length && !opts.selfTest) opts.gates = ['G1'];
    if (!filterGiven && process.env.TEST_FILTER) opts.filters = list(process.env.TEST_FILTER);
    if (opts.timeoutSec === null) {
        const env = parseInt(process.env.ECO_TEST_TIMEOUT_SECONDS || '', 10);
        opts.timeoutSec = env > 0 ? env : 60;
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
    opts.compileJobs = opts.compileJobs || Math.min(opts.jobs, 8);
    // One directory per invocation: logs, work directories, flags files and (filtered) the report.
    const slug = (opts.suites.length ? opts.suites.join('+') : opts.tiers.length ? opts.tiers.join('+') : opts.gates.join('+')) +
        (opts.filters.length ? '-f-' + opts.filters.join('+') : '');
    const stamp = new Date().toISOString().replace(/[-:]/g, '').replace(/\..*/, '').replace('T', '-');
    opts.runDir = path.join(opts.out, 'runs', slug.replace(/[^A-Za-z0-9+._-]/g, '_').slice(0, 60) + '-' + stamp + '-' + process.pid);
    // Only a whole-tier run (--tier with no --suite, --gate or --filter) writes the shared report;
    // every other selection (G1/G2 runs too) gets its own, so agents never overwrite each other's.
    opts.perInvocationReport = !opts.report && !(opts.tiers.length && !opts.suites.length && !opts.gates.length && !opts.filters.length);
    opts.report = opts.report || (opts.perInvocationReport ? path.join(opts.runDir, 'report.tsv') : path.join(opts.out, 'report.tsv'));
    opts.boxAgent = opts.boxAgent || path.join(b, 'jvm', 'eco-box-census.jar');
    if (opts.boxAllow === undefined) {
        opts.boxAllow = opts.boxForbid || path.join(opts.repoRoot, 'design_docs', 'jvm-backend', 'box-allowlist.md');
    }
    if (opts.boxCensus && !opts.boxCensusOut) {
        opts.boxCensusOut = opts.perInvocationReport ? path.join(opts.runDir, 'box-census.tsv')
            : path.join(opts.out, opts.tiers.join('+') === 'e2e' ? 'box-census.tsv' : 'box-census-' + opts.tiers.join('+') + '.tsv');
    }
    return opts;
}

function selectionLabel(opts) {
    const parts = [];
    if (opts.tiers.length) parts.push('tier ' + opts.tiers.join(','));
    if (opts.suites.length) parts.push('suite ' + opts.suites.join(','));
    if (opts.gates.length) parts.push('gate ' + opts.gates.join(','));
    if (opts.filters.length) parts.push('filter ' + opts.filters.join(','));
    return parts.join('; ') || 'all';
}

// --- Manifest -------------------------------------------------------------------------------------

// Every row: {suite, name, id, gate, tier, kind, reason}. Reads v2 (suite test gate tier kind reason
// ...) and v1 (suite test gate ...: tier e2e for G1/G2 rows, else out).
function readManifest(file) {
    const lines = fs.readFileSync(file, 'utf8').split('\n').filter((l) => l.trim());
    const header = lines.shift().split('\t');
    const col = (n) => header.indexOf(n);
    const si = col('suite'), ti = col('test'), gi = col('gate'), tri = col('tier'), ki = col('kind'), ri = col('reason');
    if (si < 0 || ti < 0 || gi < 0) throw new Error(file + ': header needs suite, test and gate columns');
    return lines.map((l) => {
        const c = l.split('\t');
        const gate = c[gi] === 'G1' || c[gi] === 'G2' ? c[gi] : '';
        return {
            suite: c[si], name: c[ti], id: c[si] + '/' + c[ti], gate,
            tier: tri >= 0 ? c[tri] : (gate ? 'e2e' : 'out'),
            kind: ki >= 0 ? c[ki] : '',
            reason: ri >= 0 ? (c[ri] || '') : '',
        };
    });
}

function selectTests(opts, rows) {
    const known = new Set(rows.map((r) => r.suite));
    for (const s of opts.suites) if (!known.has(s)) throw new Error('unknown suite ' + s + ' (known: ' + [...known].sort().join(', ') + ')');
    return rows.filter((r) => {
        if (opts.tiers.length) { if (!opts.tiers.includes(r.tier)) return false; }
        else if (opts.suites.length && r.tier === 'out' && !opts.gates.length) return false;
        if (opts.suites.length && !opts.suites.includes(r.suite)) return false;
        if (opts.gates.length && !opts.gates.includes(r.gate)) return false;
        if (opts.filters.length && !opts.filters.some((f) => r.id.includes(f))) return false;
        return true;
    });
}

function suiteTable(tests) {
    const by = new Map();
    for (const t of tests) {
        if (!by.has(t.suite)) by.set(t.suite, { tier: t.tier, run: 0, ce: 0, g1: 0, g2: 0 });
        const s = by.get(t.suite);
        if (t.kind === 'compile-error') s.ce++; else s.run++;
        if (t.gate === 'G1') s.g1++;
        if (t.gate === 'G2') s.g2++;
    }
    const rows = [['suite', 'tier', 'run', 'compile-error', 'total', 'G1', 'G2']];
    const tot = { run: 0, ce: 0, g1: 0, g2: 0 };
    for (const [name, s] of [...by.entries()].sort((a, b) => a[0].localeCompare(b[0]))) {
        rows.push([name, s.tier, s.run, s.ce, s.run + s.ce, s.g1, s.g2]);
        tot.run += s.run; tot.ce += s.ce; tot.g1 += s.g1; tot.g2 += s.g2;
    }
    rows.push(['TOTAL', '', tot.run, tot.ce, tot.run + tot.ce, tot.g1, tot.g2]);
    return formatTable(rows);
}

function formatTable(rows) {
    const w = rows[0].map((_, i) => Math.max(...rows.map((r) => String(r[i]).length)));
    return rows.map((r) => r.map((c, i) => (i === 0 || isNaN(Number(c)) || c === '' ? String(c).padEnd(w[i]) : String(c).padStart(w[i]))).join('  ').trimEnd()).join('\n');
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

// Write to a temporary name in the same directory, then rename: readers never see a partial file.
function writeAtomic(file, s, enc = 'latin1') {
    fs.mkdirSync(path.dirname(file), { recursive: true });
    const tmp = file + '.tmp.' + process.pid + '.' + crypto.randomBytes(4).toString('hex');
    fs.writeFileSync(tmp, s, enc);
    fs.renameSync(tmp, file);
}

function rmQuiet(p) { try { fs.rmSync(p, { recursive: true, force: true }); } catch (e) { /* none */ } }

function isExecutable(file) {
    try { fs.accessSync(file, fs.constants.X_OK); return fs.statSync(file).isFile(); } catch (e) { return false; }
}

// Children alive now (process-group leaders when spawned with `group`), killed on a signal.
const liveChildren = new Set();

function killGroup(child) {
    try { process.kill(-child.pid, 'SIGKILL'); } catch (e) { try { child.kill('SIGKILL'); } catch (e2) { /* gone */ } }
}

// Runs a command; resolves {code, signal, timedOut, outputLimit, output, timeoutSec}. With
// options.outFile the child's stdout and stderr are one file descriptor on that file, so the
// combined output keeps the exact order of the writes (two pipes would interleave them by
// arrival); otherwise both go through pipes. With options.group the child leads its own process
// group, which is killed whole on timeout and once the child has exited (its leftover children).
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
                                       stdio: [stdinSpec, outSpec, outSpec], detached: !!options.group });
        } catch (e) {
            for (const fd of fds) fs.closeSync(fd);
            resolve({ code: -1, signal: null, timedOut: false, outputLimit: 0, output: String(e), timeoutSec });
            return;
        }
        for (const fd of fds) fs.closeSync(fd);
        if (child.pid) liveChildren.add(child);
        const kill = () => (options.group ? killGroup(child) : child.kill('SIGKILL'));
        const chunks = [];
        let size = 0, outputLimit = 0;
        const overLimit = () => { outputLimit = OUTPUT_LIMIT; kill(); };
        let poll = null;
        if (options.outFile) {
            poll = setInterval(() => {
                let sz = -1;
                try { sz = fs.statSync(options.outFile).size; } catch (e) { /* none */ }
                if (!outputLimit && sz > OUTPUT_LIMIT) overLimit();
            }, 250);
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
        const timer = timeoutSec ? setTimeout(() => { timedOut = true; kill(); }, timeoutSec * 1000) : null;
        child.on('close', (code, signal) => {
            liveChildren.delete(child);
            if (options.group && child.pid) { try { process.kill(-child.pid, 'SIGKILL'); } catch (e) { /* none left */ } }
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

function lockDir(opts, ...parts) { return path.join(opts.out, 'locks', ...parts); }

// --- Compile stage --------------------------------------------------------------------------------

function corpusPaths(opts, t) {
    const d = path.join(opts.out, 'corpus', 'jvm', t.suite);
    return { mlir: path.join(d, t.name + '.mlir'), status: path.join(d, t.name + '.status'),
             log: path.join(d, t.name + '.log') };
}

function profilePath(opts) { return path.join(opts.repoRoot, 'test', 'jvm', 'eco-jvm-profile.json'); }

// The compile key and the inputs every test shares (see the header).
function compileKey(opts) {
    const profile = profilePath(opts);
    const guida = process.env.GUIDA_JS_PATH || path.join(opts.buildDir, 'compiler', 'build-xhr', 'bin', 'guida.js');
    const index = path.join(opts.repoRoot, 'compiler', 'bin', 'index.js');
    const profileHash = crypto.createHash('sha256').update(readOr(profile, '')).digest('hex').slice(0, 16);
    const compilerMtime = Math.floor(Math.max(mtimeMs(guida), mtimeMs(index)));
    return { key: 'profile=' + profileHash + ' compiler=' + compilerMtime,
             floorMtime: Math.max(compilerMtime, mtimeMs(profile)), guida };
}

function newestUnder(dir, accept) {
    let newest = -1;
    const walk = (d) => {
        let entries = [];
        try { entries = fs.readdirSync(d, { withFileTypes: true }); } catch (e) { return; }
        for (const e of entries) {
            if (e.name.startsWith('.') || e.name === 'elm-stuff' || e.name === 'eco-stuff' || e.name === 'node_modules') continue;
            const p = path.join(d, e.name);
            if (e.isDirectory()) walk(p);
            else if (accept(e.name, p)) newest = Math.max(newest, mtimeMs(p));
        }
    };
    walk(dir);
    return newest;
}

// Per suite: the newest mtime among elm.json, the helper modules (src/*.elm without `main`) and the
// suite's local packages (their elm.json and src/**/*.{elm,js}).
const suiteInputCache = new Map();
function suiteInputsMtime(opts, suite) {
    if (suiteInputCache.has(suite)) return suiteInputCache.get(suite);
    const dir = path.join(opts.repoRoot, 'test', suite);
    let newest = mtimeMs(path.join(dir, 'elm.json'));
    newest = Math.max(newest, newestUnder(path.join(dir, 'src'), (name, p) => name.endsWith('.elm') &&
        !/^main[ \t:=]/m.test(readOr(p, '')) && !/^-- COMPILE-ERROR:/m.test(readOr(p, ''))));
    for (const pkg of LOCAL_PACKAGES[suite] || []) {
        const root = path.join(opts.repoRoot, pkg);
        newest = Math.max(newest, mtimeMs(path.join(root, 'elm.json')),
            newestUnder(path.join(root, 'src'), (name) => name.endsWith('.elm') || name.endsWith('.js')));
    }
    suiteInputCache.set(suite, newest);
    return newest;
}

function keyFile(opts, t) { return path.join(opts.out, 'jars', t.suite, t.name + '.compile-key'); }

function writeKey(opts, t, ck) {
    const p = corpusPaths(opts, t);
    const status = readOr(p.status, '').trim();
    const outM = status === 'compile-fail' ? mtimeMs(p.status) : mtimeMs(p.mlir);
    writeAtomic(keyFile(opts, t), JSON.stringify({ key: ck.key, mlirMtimeMs: outM }) + '\n', 'utf8');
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
    if (stamp && stamp.mlirMtimeMs === outM) {
        return stamp.key === ck.key ? 'fresh' : 'profile or compiler changed';
    }
    // Made outside this runner (jvm-compile-corpus.sh): adopt it if it postdates profile and compiler.
    return outM >= ck.floorMtime ? 'adopt' : 'older than profile or compiler';
}

// Whether `jvm-compile-corpus.sh setup` must run for these suites: a missing shadow, a shadow
// elm.json that differs from the source's, or configs/jvm.json not equal to the profile.
function setupNeeded(opts, suites) {
    const canon = (text) => {
        const sort = (v) => (Array.isArray(v) ? v.map(sort) : v && typeof v === 'object'
            ? Object.keys(v).sort().reduce((o, k) => { o[k] = sort(v[k]); return o; }, {}) : v);
        try { return JSON.stringify(sort(JSON.parse(text))); } catch (e) { return null; }
    };
    const cfg = canon(readOr(path.join(opts.out, 'configs', 'jvm.json'), ''));
    if (cfg === null || cfg !== canon(readOr(profilePath(opts), ''))) return 'configs/jvm.json differs from the profile';
    if (!fs.existsSync(path.join(opts.out, 'eco-home', '0.2.0'))) return 'no private ECO_HOME';
    for (const s of suites) {
        if (!fs.existsSync(path.join(opts.out, s, 'src'))) return 'no shadow for ' + s;
        if (readOr(path.join(opts.out, s, 'elm.json'), null) !== readOr(path.join(opts.repoRoot, 'test', s, 'elm.json'), '')) {
            return 'shadow elm.json of ' + s + ' differs from the source';
        }
    }
    return null;
}

async function compileStage(opts, tests, results) {
    const ck = compileKey(opts);
    const script = path.join(opts.repoRoot, 'test', 'scripts', 'jvm-compile-corpus.sh');
    if (!fs.existsSync(ck.guida)) throw new Error('missing ' + ck.guida + ' (build the `guida` target first)');
    const env = Object.assign({}, process.env, { BUILD: opts.buildDir, GUIDA_JS_PATH: ck.guida });
    const suites = [...new Set(tests.map((t) => t.suite))];
    const why = setupNeeded(opts, suites);
    if (why) {
        await L.withLock(lockDir(opts, 'setup'), async () => {
            if (!setupNeeded(opts, suites)) return;
            console.log('Compile: setting up (jvm-compile-corpus.sh setup: ' + why + ')');
            const r = await run('bash', [script, 'setup'], { env });
            if (r.code !== 0) throw new Error('jvm-compile-corpus.sh setup failed (exit ' + r.code + '):\n' + r.output.slice(-4000));
        });
        const still = setupNeeded(opts, suites);
        if (still) throw new Error('setup did not take: ' + still);
    }
    const stale = [];
    let adopted = 0, fresh = 0;
    for (const t of tests) {
        const s = staleness(opts, t, ck);
        if (s === 'fresh') fresh++;
        else if (s === 'adopt') { adopted++; writeKey(opts, t, ck); }
        else { t.staleReason = s; stale.push(t); }
    }
    console.log('Compile: ' + fresh + ' up to date, ' + adopted + ' adopted from the corpus, ' +
        stale.length + ' to compile (' + ck.key + '; ' + opts.compileJobs + ' at once)');
    if (!stale.length) return { compiled: 0 };
    let compiled = 0, n = 0;
    const started = Date.now();
    const compileOne = async (t) => {
        await L.withLock(lockDir(opts, 'test', t.suite, t.name), async () => {
            // Another invocation may have compiled it while we waited.
            const s = staleness(opts, t, ck);
            if (s === 'fresh' || s === 'adopt') { if (s === 'adopt') writeKey(opts, t, ck); return; }
            const logDir = path.join(opts.runDir, 'logs', t.suite, t.name);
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
            compiled++;
            n++;
            if (opts.verbose || n % 50 === 0) {
                console.log('  compiled ' + n + '/' + stale.length + ' (' + Math.round((Date.now() - started) / 1000) + ' s; last ' +
                    t.id + ': ' + readOr(p.status, '?').trim() + ')');
            }
        }, () => console.log('  waiting for another runner compiling ' + t.id));
    };
    // The first compile of a suite that was never compiled runs alone, under the suite's lock (it
    // settles the package and project caches, as jvm-compile-corpus.sh's compile_list does).
    const firsts = [], rest = [];
    const seen = new Set();
    for (const t of stale) (seen.has(t.suite) ? rest : firsts).push(t), seen.add(t.suite);
    for (const t of firsts) {
        const warm = path.join(opts.out, t.suite, '.jvm-runner-warm');
        if (fs.existsSync(warm)) { rest.unshift(t); continue; }
        await L.withLock(lockDir(opts, 'suite', t.suite), async () => {
            await compileOne(t);
            writeAtomic(warm, new Date().toISOString() + '\n', 'utf8');
        });
    }
    await pool(rest, opts.compileJobs, compileOne);
    return { compiled };
}

// --- Results --------------------------------------------------------------------------------------

function fail(stage, cls, message, detail) {
    return { status: 'FAIL', stage, cls, message: C.cell(message), detail: detail || '' };
}

// --- Port reservation (ECO_TEST_PORT) ---------------------------------------------------------------

// A port from test-port.js's block that no other runner invocation holds; the reservation (a lock
// under locks/port/) lasts until the test ends. 0 when none is found.
async function reservePort(opts) {
    const { pickFreePort } = require('./test-port');
    for (let i = 0; i < 64; i++) {
        const port = await pickFreePort();
        if (!port) return { port: 0, release: () => {} };
        const dir = lockDir(opts, 'port', String(port));
        if (L.tryLock(dir)) return { port, release: () => L.unlock(dir) };
    }
    return { port: 0, release: () => {} };
}

// --- One test: lower, run, match ------------------------------------------------------------------

function jarPaths(opts, t) {
    const jar = path.join(opts.out, 'jars', t.suite, t.name + '.jar');
    return { jar, stamp: jar + '.jvmc' };
}

async function lowerTest(opts, t, logDir) {
    const p = corpusPaths(opts, t);
    const { jar, stamp } = jarPaths(opts, t);
    fs.mkdirSync(path.dirname(jar), { recursive: true });
    const tool = opts.jvmcStamp;
    const upToDate = () => { const m = mtimeMs(jar); return m >= 0 && m >= mtimeMs(p.mlir) && readOr(stamp, '') === tool; };
    if (upToDate()) { writeText(path.join(logDir, 'lower.log'), '(jar up to date: ' + jar + ')\n'); return null; }
    return L.withLock(lockDir(opts, 'test', t.suite, t.name), async () => {
        if (upToDate()) { writeText(path.join(logDir, 'lower.log'), '(jar up to date: ' + jar + ', lowered by another runner)\n'); return null; }
        const tmp = jar + '.tmp.' + process.pid + '.jar';
        rmQuiet(tmp);
        const r = await run(opts.jvmcRun, [p.mlir, '-o', tmp, ...opts.twinsArgs], { timeoutSec: opts.lowerTimeoutSec });
        writeText(path.join(logDir, 'lower.log'),
            '$ ' + opts.jvmc + ' ' + p.mlir + ' -o ' + jar + ' ' + opts.twinsArgs.join(' ') + '\n(snapshot ' + opts.jvmcRun + ')\n' + r.output +
            '\n(exit ' + r.code + (r.signal ? ', signal ' + r.signal : '') + (r.timedOut ? ', timed out' : '') + ')\n');
        const bad = C.classifyLower(r, fs.existsSync(tmp));
        if (bad) {
            rmQuiet(tmp);
            return fail('lower', bad.cls, bad.message, r.output.slice(0, 8000));
        }
        rmQuiet(stamp);
        fs.renameSync(tmp, jar);
        writeAtomic(stamp, tool);
        return null;
    });
}

async function runTest(opts, t, results, ctx) {
    const started = Date.now();
    const p = corpusPaths(opts, t);
    const logDir = path.join(opts.runDir, 'logs', t.suite, t.name);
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
        const log = readOr(p.log, '');
        return done(fail('compile', 'compile-fail', 'Elm compile failed: ' + C.compileErrorLine(log), log));
    }
    if (status === 'verify-fail') {
        const err = readOr(p.mlir.replace(/\.mlir$/, '.ecoc.mlir'), '');
        return done(fail('compile', 'verify-fail', 'ecoc rejected the MLIR: ' + C.firstLine(err), err.slice(0, 8000)));
    }
    if (status !== 'ok' || !fs.existsSync(p.mlir)) {
        return done(fail('compile', 'no-mlir', 'compile status "' + status + '" without ' + p.mlir));
    }
    // lower
    const lowered = await lowerTest(opts, t, logDir);
    if (lowered) return done(lowered);
    const { jar } = jarPaths(opts, t);

    // run
    const port = await reservePort(opts);
    try {
        let env;
        try {
            const base = Object.assign({}, process.env, ctx.serverEnv);
            if (port.port) base.ECO_TEST_PORT = String(port.port);
            env = Object.assign({}, base);
            for (const [name, value] of t.d.env) env[bin(name)] = bin(D.expandVars(value, (n) => base[bin(n)]));
            for (const name of t.d.unset) delete env[name];
        } catch (e) {
            return done(fail('run', 'directive-error', 'bad test directive: ' + (e.message || e)));
        }
        const sep = process.platform === 'win32' ? ';' : ':';
        // -- FLAGS: (or the stress tier's flags record) goes to the kernel through a UTF-8 file (no
        // locale-dependent argv decoding). A FLAGS directive wins over the suite's flags, as native.
        const flagOpts = [];
        let flagsText = t.d.flags;
        if (flagsText === null && t.tier === 'stress' && ctx.stressFlags) flagsText = ctx.stressFlags;
        if (flagsText !== null) {
            const flagsFile = path.join(logDir, 'flags.json');
            writeText(flagsFile, flagsText);
            flagOpts.push('-Deco.flags.file=' + flagsFile);
        }
        const cp = [...opts.cpPrepend, opts.runtimeJar, ...(ctx.hostsCp ? [ctx.hostsCp] : []), jar].join(sep);
        // The box census: every test with --box-census / --box-forbid, a BOXES test whenever the agent
        // is there (its census file outlives the logs of a passing test).
        const hasBoxes = t.d.boxes !== null;
        const useAgent = ctx.boxAgentOk && (opts.boxCensus || opts.boxForbid || hasBoxes);
        const censusFile = useAgent ? path.join(opts.runDir, 'box-census', t.suite, t.name + '.tsv') : null;
        const agent = [];
        if (useAgent) {
            fs.mkdirSync(path.dirname(censusFile), { recursive: true });
            rmQuiet(censusFile);
            agent.push(...B.agentOpts(opts.boxAgent, censusFile, { forbid: opts.boxForbid, allow: opts.boxAllow,
                stacks: hasBoxes ? 1 : opts.boxStacks }));
        }
        // --strings-check: the check mode and its record file (jvm-e2e/strings.js).
        const scFile = opts.stringsCheck ? path.join(logDir, 'strings-check.log') : null;
        if (scFile) rmQuiet(scFile);
        const scOpts = scFile ? ['-Deco.strings.check=' + opts.stringsCheck, '-Deco.strings.check.file=' + scFile] : [];
        const javaArgv = [opts.java, ...agent, '-Xverify:all', ...nativeAccessOpts(opts), ...gcOpts(opts), ...ctx.hostOpts, ...opts.javaOpts, ...scOpts, ...flagOpts, '-cp', cp, 'eco.program.Main'];
        const argv = t.d.fsize === null ? javaArgv : [findPrlimit(), '--fsize=' + t.d.fsize + ':' + t.d.fsize, ...javaArgv];
        const workDir = path.join(opts.runDir, 'work', t.suite, t.name);
        rmQuiet(workDir);
        fs.mkdirSync(workDir, { recursive: true });
        const timeoutSec = opts.timeoutSec + (t.tier === 'stress' ? Math.ceil(ctx.stressTimeoutMs / 1000) : 0);
        const r = await run(argv[0], argv.slice(1), {
            env, stdin: t.d.stdin, stdinDelay: t.d.stdinDelay, timeoutSec, cwd: workDir, group: true,
            outFile: path.join(logDir, 'run.log'),
        });
        const expectedExit = t.d.exit === null ? 0 : t.d.exit;
        writeText(path.join(logDir, 'run.cmd'), 'cd ' + workDir + '\n' +
            (port.port ? 'ECO_TEST_PORT=' + port.port + ' ' : '') +
            Object.entries(ctx.serverEnv).map(([k, v]) => k + '=' + v).join(' ') + ' \\\n  ' + argv.join(' ') + '\n(exit ' + r.code +
            (r.signal ? ', signal ' + r.signal : '') + (r.timedOut ? ', timed out' : '') + ', expected ' + expectedExit + ')\n');
        const outTail = '--- output (' + path.join(logDir, 'run.log') + ') ---\n' + r.output.slice(0, 4000);

        // The census and the BOXES check (boxes.js verdict: native applyBoxes), made only when the
        // test otherwise passed; enforced with --enforce-boxes, else recorded for the summary.
        const census = useAgent ? B.readCensus(censusFile) : null;
        const boxes = useAgent ? { census, file: censusFile, verdict: null } : null;
        const strings = scFile ? S.check(scFile, jar) : null;
        const finish = (res) => {
            if (boxes) res.boxes = boxes;
            if (strings) res.strings = strings;
            if (useAgent && hasBoxes && res.status === 'PASS' && !r.timedOut && !r.signal) {
                boxes.verdict = B.verdict(t.d.boxes, t.d.xfailBoxes, census, censusFile);
                if (opts.enforceBoxes) {
                    if (!boxes.verdict.ok) {
                        const f = fail('match', 'boxes', boxes.verdict.error.split('\n')[0], boxes.verdict.error + '\n\n' + outTail);
                        f.boxes = boxes;
                        return f;
                    }
                    if (boxes.verdict.note) res.message = boxes.verdict.note;
                }
            }
            return res;
        };
        // forbid mode: a forbidden box ends the program; that is the failure, whatever else broke.
        const forbidden = opts.boxForbid ? B.forbiddenLine(r.output) : null;
        if (forbidden) return done(finish(fail('run', 'box-forbidden', 'forbidden box: ' + forbidden, outTail)));
        // String check: a missed producer fails the test, whatever its output.
        if (strings && strings.produced.length) {
            const p0 = strings.produced[0];
            return done(finish(fail('run', 'strings', strings.produced.length + ' java.lang.String value(s) not from a literal, first ' +
                p0.raw.slice(0, 80) + ' at ' + S.site(p0.frames),
                strings.produced.map((p) => p.raw + '\t' + p.frames).join('\n') + '\n\n' + outTail)));
        }

        // match
        const runBad = C.classifyRun(r, expectedExit, false);
        if (runBad) return done(finish(fail('run', runBad.cls, runBad.message, outTail)));
        const diag = D.verifyPatterns(r.output, t.d.patterns);
        if (diag) {
            const cause = C.classifyRun(r, expectedExit, true);
            if (cause) return done(finish(fail('run', cause.cls, cause.message + ' (and: ' + diag + ')', outTail)));
            return done(finish(fail('match', C.classifyMatch(diag), diag, outTail)));
        }
        return done(finish({ status: 'PASS', stage: 'match', cls: '', message: '' }));
    } finally {
        port.release();
    }
}

// --- Tools: eco-jvmc snapshot, port hosts -----------------------------------------------------------

// The stored (or deflated) entry `name` of the zip file `file`, or null.
function zipEntry(file, name) {
    let b;
    try { b = fs.readFileSync(file); } catch (e) { return null; }
    let eocd = -1;
    for (let i = b.length - 22; i >= Math.max(0, b.length - 22 - 65535); i--) {
        if (b.readUInt32LE(i) === 0x06054b50) { eocd = i; break; }
    }
    if (eocd < 0) return null;
    const n = b.readUInt16LE(eocd + 10);
    let off = b.readUInt32LE(eocd + 16);
    for (let k = 0; k < n && off + 46 <= b.length; k++) {
        if (b.readUInt32LE(off) !== 0x02014b50) return null;
        const method = b.readUInt16LE(off + 10), csize = b.readUInt32LE(off + 20);
        const nlen = b.readUInt16LE(off + 28), xlen = b.readUInt16LE(off + 30), clen = b.readUInt16LE(off + 32);
        const local = b.readUInt32LE(off + 42);
        if (b.toString('utf8', off + 46, off + 46 + nlen) === name) {
            const start = local + 30 + b.readUInt16LE(local + 26) + b.readUInt16LE(local + 28);
            const data = b.subarray(start, start + csize);
            return method === 0 ? Buffer.from(data) : require('zlib').inflateRawSync(data);
        }
        off += 46 + nlen + xlen + clen;
    }
    return null;
}

// The kernel twin table for the run (kernel-twins.md): the runtime jar's resource, else
// <build>/jvm/kernel-twins.tsv, else none; copied under <out>/tools by content. Sets opts.twinsArgs
// and returns the stamp suffix (" twins=<sha256>" or " twins=none").
function kernelTwins(opts) {
    let text = null;
    if (opts.kernelTwins) {
        text = zipEntry(opts.runtimeJar, 'META-INF/eco/kernel-twins.tsv');
        if (!text) {
            try { text = fs.readFileSync(path.join(opts.buildDir, 'jvm', 'kernel-twins.tsv')); } catch (e) { text = null; }
        }
    }
    if (!text) {
        opts.twinsArgs = ['--kernel-twins', 'none'];
        return ' twins=none';
    }
    const sha = crypto.createHash('sha256').update(text).digest('hex');
    const file = path.join(opts.out, 'tools', 'kernel-twins-' + sha.slice(0, 16) + '.tsv');
    if (!fs.existsSync(file)) {
        fs.mkdirSync(path.dirname(file), { recursive: true });
        const tmp = file + '.tmp.' + process.pid;
        fs.writeFileSync(tmp, text);
        fs.renameSync(tmp, file);
    }
    opts.twinsArgs = ['--kernel-twins', file];
    return ' twins=' + sha;
}

// eco-jvmc may be rebuilt while a long run goes on: lower with a copy taken at the start (once per
// tool version), and stamp jars with the original's real path and mtime.
async function snapshotJvmc(opts) {
    const real = fs.realpathSync(opts.jvmc);
    // Wait until the tool has not changed for 2 s (a link in progress writes it for a while).
    for (let i = 0; i < 60; i++) {
        const m = mtimeMs(real);
        if (m >= 0 && Date.now() - m > 2000) break;
        await new Promise((r) => setTimeout(r, 1000));
    }
    const st = fs.statSync(real);
    opts.jvmcStamp = real + ' ' + Math.floor(st.mtimeMs) + kernelTwins(opts);
    const snap = path.join(opts.out, 'tools', 'eco-jvmc-' + Math.floor(st.mtimeMs) + '-' + st.size);
    if (!isExecutable(snap)) {
        fs.mkdirSync(path.dirname(snap), { recursive: true });
        const tmp = snap + '.tmp.' + process.pid;
        fs.copyFileSync(real, tmp);
        fs.chmodSync(tmp, 0o755);
        fs.renameSync(tmp, snap);
    }
    opts.jvmcRun = snap;
}

// The Java port hosts (jvm/test/hosts/**/*.java), compiled against the runtime jar (and any
// --classpath-prepend) into <build>/test-jvm/hosts/<key>/, keyed by the sources and the classpath's
// mtimes; returns {cp, opts: [JVM options]} or null when there are no hosts.
async function hostClasses(opts) {
    if (!opts.hosts) return null;
    const H = require('./jvm-e2e/hosts');
    return H.prepare(opts, { run, writeAtomic, rmQuiet, mtimeMs, isExecutable });
}

// JVM programs run with native access granted (the FFM calls of eco.kernel.io.Posix); --no-native-access
// leaves it off, to test the kernels' documented ProcessBuilder fallback.
function nativeAccessOpts(opts) {
    return opts.nativeAccess ? ['--enable-native-access=ALL-UNNAMED'] : [];
}

// The collector every program runs with (docs/jvm-backend.md, "Run-time settings"): the serial one, which
// suits the single eco thread (E4) and keeps the heap near the live data, as the native collector does;
// the JDK's default (G1 on a large host) lets the heap grow by hundreds of MiB under a stream of
// short-lived Bytes (LargeBytesChurnTest: 870 MiB of RSS with 1 MiB live). A --java-opt that picks a
// collector replaces it (the JVM rejects two).
function gcOpts(opts) {
    return opts.javaOpts.some((o) => /^-XX:\+Use[A-Za-z0-9]*GC$/.test(o)) ? [] : ['-XX:+UseSerialGC'];
}

// StressFlags::toJson (ElmE2ETestBase.hpp), one record per run with startMs set once, when the run
// stage starts (ElmE2EParallelTestSuite::runFiltered refreshes it per run).
function stressFlagsJson(s, startMs) {
    return '{"maxSize":' + s.m + ',"numLoops":' + s.n + ',"seed":' + s.seed + ',"startMs":' + startMs +
        ',"timeoutMs":' + s.timeout * 1000 + ',"verbose":' + (s.verbose ? 'true' : 'false') + '}';
}

// --- Main -----------------------------------------------------------------------------------------

function pruneRuns(opts) {
    const dir = path.join(opts.out, 'runs');
    let entries = [];
    try { entries = fs.readdirSync(dir); } catch (e) { return; }
    const cutoff = Date.now() - 3 * 24 * 3600 * 1000;
    for (const e of entries) {
        const p = path.join(dir, e);
        const pid = Number((/-(\d+)$/.exec(e) || [])[1]);
        let alive = false;
        if (pid) { try { process.kill(pid, 0); alive = true; } catch (x) { alive = x.code === 'EPERM'; } }
        if (!alive && mtimeMs(p) < cutoff) rmQuiet(p);
    }
}

async function main() {
    const opts = parseArgs(process.argv.slice(2));
    const rows = readManifest(opts.manifest);
    if (opts.selfTest) {
        const sel = opts.gates.length || opts.tiers.length || opts.suites.length || opts.filters.length ? selectTests(opts, rows) : rows;
        return require('./jvm-e2e/selftest').run(opts, sel);
    }

    const tests = selectTests(opts, rows);
    const label = selectionLabel(opts);
    if (opts.list) {
        for (const t of tests) console.log(t.id);
        console.log('\n' + suiteTable(tests));
        console.log(tests.length + ' tests selected (' + label + ') of ' + rows.length + ' in ' + opts.manifest);
        return 0;
    }
    console.log('JVM E2E (' + label + '): ' + tests.length + ' of ' + rows.length + ' manifest tests selected from ' + opts.manifest);
    if (!tests.length) throw new Error('no test selected');

    // Tools first: fail clearly before any work.
    const missing = [];
    if (!opts.compileOnly) {
        if (!isExecutable(opts.jvmc)) missing.push('eco-jvmc: ' + opts.jvmc + ' (build target eco-jvmc, or pass --jvmc)');
        if (!isExecutable(opts.java)) missing.push('java: ' + opts.java + ' (build target jvm-jdk, or pass --java)');
        if (!fs.existsSync(opts.runtimeJar)) missing.push('runtime jar: ' + opts.runtimeJar + ' (build target jvm-runtime)');
        for (const d of opts.cpPrepend) if (!fs.existsSync(d)) missing.push('--classpath-prepend: ' + d);
        if ((opts.boxCensus || opts.boxForbid || opts.enforceBoxes) && !fs.existsSync(opts.boxAgent)) {
            missing.push('box census agent: ' + opts.boxAgent + ' (build target jvm-box-census, or pass --box-agent)');
        }
        if (opts.boxForbid && !fs.existsSync(opts.boxForbid.replace(/#[^/]*$/, ''))) missing.push('--box-forbid allow-list: ' + opts.boxForbid);
    }
    if (missing.length) throw new Error('missing tools:\n  ' + missing.join('\n  '));

    pruneRuns(opts);
    fs.mkdirSync(opts.runDir, { recursive: true });
    console.log('Run directory: ' + opts.runDir);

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
        if (!t.kind) t.kind = t.d.compileError !== null ? 'compile-error' : 'run';
        t.usesHttps = /httpsBaseUrl|ECO_TEST_PROXY_URL|ECO_TEST_HTTPS_URL/.test(content);
        if (t.d.skip) results.set(t.id, { status: 'SKIP', stage: 'parse', cls: t.d.skip.cls, message: t.d.skip.reason });
        else if (t.d.fsize !== null && !findPrlimit()) {
            results.set(t.id, { status: 'SKIP', stage: 'parse', cls: 'no-prlimit', message: 'RLIMIT-FSIZE needs prlimit' });
        } else runnable.push(t);
    }

    if (opts.noCompile) console.log('Compile: skipped (--no-compile); using the corpus as it is');
    else await compileStage(opts, runnable.filter((t) => !results.has(t.id)), results);
    if (opts.compileOnly) {
        const counts = new Map();
        for (const t of runnable) {
            const s = results.has(t.id) ? 'compile-tool-error' : (readOr(corpusPaths(opts, t).status, 'none').trim() || 'none') +
                (t.kind === 'compile-error' ? ' (COMPILE-ERROR test)' : '');
            counts.set(s, (counts.get(s) || 0) + 1);
        }
        console.log('Compile outcomes of the ' + runnable.length + ' selected tests:');
        for (const [s, n] of [...counts.entries()].sort()) console.log('  ' + String(n).padStart(5) + '  ' + s);
        // The compiler's own logs stay in the corpus (<Test>.log); the run directory's copies go.
        if (!opts.keep && ![...results.values()].some((r) => r.status === 'FAIL')) rmQuiet(opts.runDir);
        return [...results.values()].some((r) => r.status === 'FAIL') ? 1 : 0;
    }

    // Shared run context: the HTTP test server, the stress flags, the port hosts, eco-jvmc.
    await snapshotJvmc(opts);
    const ctx = { serverEnv: {}, stressFlags: null, stressTimeoutMs: 0, hostsCp: null, hostOpts: [],
                  boxAgentOk: fs.existsSync(opts.boxAgent) };
    if (opts.boxCensus || opts.boxForbid) {
        console.log('Box census: ' + (opts.boxForbid ? 'forbid mode, allow-list ' + opts.boxForbid : 'every test') + ' under ' + opts.boxAgent);
    } else if (!ctx.boxAgentOk && runnable.some((t) => t.d.boxes !== null)) {
        console.log('Box census: no agent at ' + opts.boxAgent + ' (target jvm-box-census): the BOXES tests run unmeasured');
    }
    const todo = runnable.filter((t) => !results.has(t.id));
    let server = null;
    if (todo.some((t) => t.kind !== 'compile-error')) {
        server = await require('./js-e2e-http-server').startTestHttpServer(0);
        ctx.serverEnv = {
            ECO_TEST_HTTP_URL: 'http://127.0.0.1:' + server.port,
            ECO_TEST_HTTPS_URL: 'https://127.0.0.1:' + (server.httpsPort || server.port),
            ECO_TEST_PROXY_URL: 'http://127.0.0.1:' + server.proxyPort,
        };
        if (server.certPath) ctx.serverEnv.CURL_CA_BUNDLE = server.certPath;
        console.log('HTTP test server: http 127.0.0.1:' + server.port + ', https ' +
            (server.httpsPort ? '127.0.0.1:' + server.httpsPort : 'none (no openssl)') + ', proxy 127.0.0.1:' + server.proxyPort);
        const hosts = await hostClasses(opts);
        if (hosts) { ctx.hostsCp = hosts.cp; ctx.hostOpts = hosts.opts; console.log('Port hosts: ' + hosts.describe); }
    }
    if (todo.some((t) => t.tier === 'stress')) {
        const s = opts.stress;
        ctx.stressTimeoutMs = s.timeout * 1000;
        ctx.stressFlags = stressFlagsJson(s, Date.now());
        writeText(path.join(opts.runDir, 'stress-flags.json'), ctx.stressFlags);
        console.log('Stress flags: ' + ctx.stressFlags);
    }
    for (const t of todo) {
        if (server && !server.httpsPort && t.usesHttps && t.kind !== 'compile-error') {
            results.set(t.id, { status: 'SKIP', stage: 'parse', cls: 'no-openssl', message: 'the HTTPS test server needs openssl, not found on this host' });
        }
    }
    const toRun = todo.filter((t) => !results.has(t.id));
    console.log('Lowering and running ' + toRun.length + ' tests (' + opts.jobs + ' at once; jvmc ' + opts.jvmc + ')');
    try {
        await pool(toRun, opts.jobs, async (t) => {
            let res;
            try { res = await runTest(opts, t, results, ctx); } catch (e) {
                res = fail('run', 'runner-error', String(e && e.stack || e));
                results.set(t.id, res);
            }
            console.log(res.status === 'PASS' ? '  PASS ' + t.id + ' (' + res.ms + ' ms)'
                : '  FAIL ' + t.id + ' ' + res.stage + ' [' + res.cls + ']: ' + bin(res.message));
        });
    } finally {
        if (server) await Promise.race([server.close(), new Promise((r) => setTimeout(r, 2000))]);
    }
    for (const t of tests) {
        const r = results.get(t.id);
        if (!toRun.includes(t)) {
            if (r.status === 'SKIP') console.log('  SKIP ' + t.id + ': ' + bin(r.message));
            else console.log('  FAIL ' + t.id + ' ' + r.stage + ' [' + r.cls + ']: ' + bin(r.message));
        }
        // Logs: kept for failures, removed for passes (unless --keep).
        const logDir = path.join(opts.runDir, 'logs', t.suite, t.name);
        if (r.status === 'FAIL' && !fs.existsSync(path.join(logDir, 'failure.txt'))) {
            fs.mkdirSync(logDir, { recursive: true });
            writeText(path.join(logDir, 'failure.txt'), 'FAIL ' + r.stage + ' [' + r.cls + ']: ' + r.message + '\n');
        }
        if (r.status !== 'FAIL' && !opts.keep) {
            rmQuiet(logDir);
            rmQuiet(path.join(opts.runDir, 'work', t.suite, t.name));
        }
    }
    // Empty per-suite directories of passed tests, and the run directory's empty logs/ and work/.
    for (const sub of ['logs', 'work']) {
        const d = path.join(opts.runDir, sub);
        let suites = [];
        try { suites = fs.readdirSync(d); } catch (e) { continue; }
        for (const s of suites) { try { fs.rmdirSync(path.join(d, s)); } catch (e) { /* not empty */ } }
        try { fs.rmdirSync(d); } catch (e) { /* not empty */ }
    }
    const bs = B.boxesSummary(tests, results, opts.enforceBoxes);
    if (bs) {
        console.log(bs.text);
        writeAtomic(opts.report.replace(/\.tsv$/, '') + '.boxes.tsv', bs.tsv, 'utf8');
    }
    if (opts.stringsCheck) {
        const ss = S.summary(opts.stringsCheck, tests, results);
        console.log(ss.text);
        writeAtomic(opts.report.replace(/\.tsv$/, '') + '.strings.tsv', ss.tsv, 'utf8');
    }
    if (opts.boxCensus) console.log(B.tierCensus(tests, results, opts.boxCensusOut, (f, x) => writeAtomic(f, x, 'utf8')).text);
    const R = require('./jvm-e2e/report');
    const failed = R.writeAll(opts, tests, results, { label, corpusPaths, readOr, writeAtomic });
    return failed ? 1 : 0;
}

function onSignal(sig) {
    for (const c of liveChildren) killGroup(c);
    L.releaseAll();
    console.error('run-jvm-e2e: ' + sig + ', stopped');
    process.exit(130);
}

// Exported whether or not this is the main module (the self-test requires it back).
module.exports = { nativeAccessOpts, gcOpts, parseArgs, readManifest, selectTests, compileKey, staleness, corpusPaths, run, suiteTable, stressFlagsJson,
                   LOCAL_PACKAGES };

if (require.main === module) {
    process.on('SIGINT', () => onSignal('SIGINT'));
    process.on('SIGTERM', () => onSignal('SIGTERM'));
    main().then((code) => { L.releaseAll(); process.exit(code); }, (e) => {
        L.releaseAll();
        console.error('run-jvm-e2e: ' + (e && e.message || e));
        if (process.env.RUN_JVM_E2E_DEBUG) console.error(e && e.stack);
        process.exit(2);
    });
}
