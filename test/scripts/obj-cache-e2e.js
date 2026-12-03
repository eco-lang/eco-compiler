#!/usr/bin/env node
// obj-cache-e2e.js: end-to-end gates for the backend unit/object cache (plans/backend-artifact-cache.md).
//
// On one application (default: the econaught app the compile benchmark uses), lowering its MLIR with
// eco-boot-native, it checks:
//   warm == cold      a warm (manifest hit) and a unit-hit lowering give the cold executable's bytes;
//   cache off         ECO_OBJ_CACHE=0 gives the same bytes and the same unit set;
//   workers           unit membership and executable bytes do not depend on the worker count;
//   checks            B4 and the gc-leaf join run over reused side reports equal to fresh ones;
//   poison            corrupted, truncated and half-deleted entries are misses, output unchanged;
//   edits             per edit: units hit / missed (dirty), warm == cold after the edit;
//   concurrency       parallel lowerings into one cache while entries are deleted under them all
//                     produce the cold executable.
// Writes a hit/miss/dirty-unit table and exits 0 only when every gate holds.
//
// Usage:
//   node obj-cache-e2e.js --eco <eco> --ebn <eco-boot-native> [--app DIR] [--eco-home DIR]
//                         [--work DIR] [--opt "-O 0 --parallel-opt=dev"]
// The app is copied into --work; nothing in --app is modified.

'use strict';
const fs = require('fs');
const path = require('path');
const os = require('os');
const crypto = require('crypto');
const { spawnSync, spawn } = require('child_process');

function parseArgs(argv) {
    const o = {
        app: path.join(os.homedir(), 'git/econaught'), work: fs.mkdtempSync(path.join(os.tmpdir(), 'obj-cache-e2e-')),
        opt: '-O 0 --parallel-opt=dev', ecoHome: process.env.ECO_HOME || '',
    };
    for (let i = 0; i < argv.length; i++) {
        const a = argv[i], v = () => argv[++i];
        if (a === '--eco') o.eco = path.resolve(v());
        else if (a === '--ebn') o.ebn = path.resolve(v());
        else if (a === '--app') o.app = path.resolve(v());
        else if (a === '--work') o.work = path.resolve(v());
        else if (a === '--opt') o.opt = v();
        else if (a === '--eco-home') o.ecoHome = path.resolve(v());
        else die(`unknown argument ${a}`);
    }
    if (!o.eco || !o.ebn) die('give --eco and --ebn');
    return o;
}

function die(m) { console.error(`obj-cache-e2e: ${m}`); process.exit(2); }

const opts = parseArgs(process.argv.slice(2));
const failures = [];
function gate(name, ok, detail = '') {
    console.log(`${ok ? 'PASS' : 'FAIL'} ${name}${detail ? `: ${detail}` : ''}`);
    if (!ok) failures.push(name);
}

function run(cmd, args, { env = {}, cwd } = {}) {
    const r = spawnSync(cmd, args, { cwd, env: { ...process.env, ...env }, encoding: 'utf8', maxBuffer: 1 << 30 });
    if (r.error) throw r.error;
    return r;
}

function mustRun(cmd, args, o) {
    const r = run(cmd, args, o);
    if (r.status !== 0) throw new Error(`${cmd} ${args.join(' ')} exited ${r.status}\n${(r.stderr || '').slice(-3000)}`);
    return r;
}

const sha = f => crypto.createHash('sha256').update(fs.readFileSync(f)).digest('hex');
const rmrf = p => fs.rmSync(p, { recursive: true, force: true });

// ---------------------------------------------------------------- setup

const W = opts.work;
const app = path.join(W, 'app');
rmrf(app);
fs.cpSync(opts.app, app, { recursive: true, filter: s => !s.includes(`${path.sep}eco-stuff`) });
fs.mkdirSync(path.join(app, 'build'), { recursive: true });
const ecoEnv = opts.ecoHome ? { ECO_HOME: opts.ecoHome } : {};
const mlir = path.join(app, 'build/app.mlir');

function frontend() {
    mustRun(opts.eco, ['make', 'src/Main.elm', `--output=${mlir}`], { cwd: app, env: ecoEnv });
}

let lowerSeq = 0;
// Lowers the current MLIR. Returns { exe, report: parsed ECO_REPORT_OBJ_CACHE lines, stderr }.
function lower({ cache, extra = [], env = {}, input = mlir } = {}) {
    const n = lowerSeq++;
    const exe = path.join(W, `exe-${n}`);
    const rep = path.join(W, `report-${n}.tsv`);
    rmrf(rep);
    const e = { ECO_REPORT_OBJ_CACHE: rep, ...env };
    if (cache) e.ECO_OBJ_CACHE_DIR = cache; else e.ECO_OBJ_CACHE = '0';
    const r = mustRun(opts.ebn, [input, '-o', exe, ...opts.opt.split(/\s+/).filter(Boolean), ...extra], { env: e, cwd: app });
    return { exe, report: parseReport(rep), stderr: r.stderr };
}

function parseReport(file) {
    const out = { units: [], manifest: [], checks: [] };
    if (!fs.existsSync(file)) return out;
    for (const line of fs.readFileSync(file, 'utf8').split('\n').filter(Boolean)) {
        const f = line.split('\t');
        if (f[0] === 'manifest') out.manifest.push({ outcome: f[1] });
        else if (f[0] === 'checks') out.checks.push({ units: +f[1], reused: +f[2], digest: f[3], policy: f[4] });
        else out.units.push({ id: f[0], outcome: f[1], key: f[2], ops: +f[3], secs: +f[4] });
    }
    return out;
}

const unitSet = r => r.report.units.map(u => u.id).sort().join('\n');
const count = (r, o) => r.report.units.filter(u => u.outcome === o).length;
const manifestHit = r => r.report.manifest.some(m => m.outcome === 'hit');

function cacheFiles(cache, kind, ext) {
    const dir = path.join(cache, 'v3', kind);
    if (!fs.existsSync(dir)) return [];
    const out = [];
    for (const shard of fs.readdirSync(dir))
        for (const f of fs.readdirSync(path.join(dir, shard)))
            if (f.endsWith(ext)) out.push(path.join(dir, shard, f));
    return out.sort();
}
const dropManifests = cache => cacheFiles(cache, 'man', '.rec').forEach(f => fs.rmSync(f));

// ---------------------------------------------------------------- gates

frontend();
const cacheA = path.join(W, 'cache-A');
rmrf(cacheA);

const cold = lower({ cache: cacheA });
const coldSha = sha(cold.exe);
gate('cold build splits into units', cold.report.units.length > 1,
    `${cold.report.units.length} units, policy ${cold.report.checks[0]?.policy}, all ${[...new Set(cold.report.units.map(u => u.outcome))]}`);

const warm = lower({ cache: cacheA });
gate('warm no-op is a manifest hit', manifestHit(warm));
gate('warm no-op == cold', sha(warm.exe) === coldSha);

dropManifests(cacheA);
const unitWarm = lower({ cache: cacheA });
gate('unit hits: every unit reused', count(unitWarm, 'hit') === cold.report.units.length,
    `${count(unitWarm, 'hit')}/${cold.report.units.length}`);
gate('unit hits == cold', sha(unitWarm.exe) === coldSha);
gate('B4/gc-leaf checks ran over reused reports equal to fresh ones',
    unitWarm.report.checks.length === 1 && cold.report.checks.length === 1 &&
    unitWarm.report.checks[0].reused === cold.report.units.length &&
    unitWarm.report.checks[0].digest === cold.report.checks[0].digest);

const off = lower({});
gate('cache off == cold', sha(off.exe) === coldSha);
gate('cache off has the same units', unitSet(off) === unitSet(cold));

for (const w of [2, 3, 8, 16]) {
    const r = lower({ extra: [`--split-codegen=${w}`] });
    gate(`workers=${w}: same units and bytes`, unitSet(r) === unitSet(cold) && sha(r.exe) === coldSha);
}

// Poison: flip a byte in some objects, truncate some, garble some records, delete some halves.
{
    dropManifests(cacheA);
    const objs = cacheFiles(cacheA, 'obj', '.o');
    const recs = cacheFiles(cacheA, 'obj', '.rec');
    let poisoned = 0;
    objs.forEach((f, i) => {
        if (i % 4 === 0) { const b = fs.readFileSync(f); b[b.length >> 1] ^= 0x5a; fs.writeFileSync(f + '.x', b); fs.renameSync(f + '.x', f); poisoned++; }
        else if (i % 4 === 1) { const b = fs.readFileSync(f); fs.writeFileSync(f + '.x', b.subarray(0, b.length - 7)); fs.renameSync(f + '.x', f); poisoned++; }
    });
    recs.forEach((f, i) => {
        if (i % 4 === 2) { const b = fs.readFileSync(f); b[9] ^= 0x01; fs.writeFileSync(f + '.x', b); fs.renameSync(f + '.x', f); poisoned++; }
        else if (i % 4 === 3 && i % 8 === 3) { fs.rmSync(f.replace(/\.rec$/, '.o')); poisoned++; }
    });
    const p = lower({ cache: cacheA });
    const rejectedOrMissed = p.report.units.filter(u => u.outcome !== 'hit').length;
    gate('poisoned cache == cold', sha(p.exe) === coldSha);
    gate('poisoned entries are misses', rejectedOrMissed >= poisoned && count(p, 'rejected') > 0,
        `${poisoned} poisoned, ${count(p, 'rejected')} rejected, ${rejectedOrMissed} not hit`);
    const again = lower({ cache: cacheA });
    gate('poisoned entries were replaced', manifestHit(again) && sha(again.exe) === coldSha);
}

// Edits: warm (cache A) vs cold (fresh cache) after each edit.
const edits = [
    { name: 'types-comment', file: 'src/Types.elm', apply: s => `${s}\n-- obj-cache-e2e edit\n` },
    { name: 'main-string', file: 'src/Main.elm', apply: s => replaceOnce(s, '"econaught: extract failed: "', '"econaught: extract failed (e2e): "') },
    { name: 'provider-string', file: 'src/Provider.elm', apply: s => replaceOnce(s, '"/v1/messages"', '"/v1/messages/"') },
    { name: 'shell-new-unused-fn', file: 'src/Shell.elm', apply: s => `${s}\n\nobjCacheE2eUnused : Int -> Int\nobjCacheE2eUnused n =\n    n * 7 + 1\n` },
];
function replaceOnce(s, find, rep) {
    if (!s.includes(find)) throw new Error(`edit marker not found: ${find}`);
    return s.replace(find, rep);
}
const table = [['Edit', 'Units', 'Hit', 'Dirty (miss)', 'Dirty ops %', 'Warm == cold', 'Dirty units']];
const totalOps = cold.report.units.reduce((a, u) => a + u.ops, 0);
for (const e of edits) {
    const file = path.join(app, e.file);
    const orig = fs.readFileSync(file, 'utf8');
    try {
        fs.writeFileSync(file, e.apply(orig));
        frontend();
        const w = lower({ cache: cacheA });
        const c = lower({ cache: path.join(W, `cache-cold-${e.name}`) });
        const same = sha(w.exe) === sha(c.exe);
        gate(`edit ${e.name}: warm == cold`, same);
        const dirty = w.report.units.filter(u => u.outcome !== 'hit');
        const dirtyOps = dirty.reduce((a, u) => a + u.ops, 0);
        table.push([e.name, String(w.report.units.length), String(count(w, 'hit')), String(dirty.length),
            (100 * dirtyOps / Math.max(1, totalOps)).toFixed(1), same ? 'yes' : 'NO',
            dirty.map(u => u.id.replace(/^eco\.units\.legacy:|^eco\.unit\.v1:/, '')).join(' ').slice(0, 60) || '-']);
    } finally {
        fs.writeFileSync(file, orig);
    }
}
frontend();

// Concurrency: four lowerings into one fresh cache while a chaos loop deletes entries under them.
{
    const cacheC = path.join(W, 'cache-C');
    rmrf(cacheC);
    const runs = [0, 1, 2, 3].map(k => new Promise(resolve => {
        const exe = path.join(W, `exe-conc-${k}`);
        const env = { ...process.env, ECO_OBJ_CACHE_DIR: cacheC };
        const p = spawn(opts.ebn, [mlir, '-o', exe, ...opts.opt.split(/\s+/).filter(Boolean)], { env, cwd: app, stdio: ['ignore', 'ignore', 'pipe'] });
        let err = '';
        p.stderr.on('data', d => { err += d; });
        p.on('close', code => resolve({ code, exe, err }));
    }));
    let chaos = true, deleted = 0;
    const chaosLoop = setInterval(() => {
        if (!chaos) return;
        for (const f of cacheFiles(cacheC, 'obj', '.rec').concat(cacheFiles(cacheC, 'obj', '.o'), cacheFiles(cacheC, 'man', '.rec')))
            if (Math.random() < 0.3) { try { fs.rmSync(f); deleted++; } catch { /* raced */ } }
    }, 5);
    Promise.all(runs).then(results => {
        chaos = false;
        clearInterval(chaosLoop);
        const ok = results.every(r => r.code === 0 && sha(r.exe) === coldSha);
        gate('concurrent builds with entries deleted under them == cold', ok,
            `${deleted} deletions; exits ${results.map(r => r.code).join(',')}`);
        if (!ok) results.forEach(r => r.code && console.error(r.err.slice(-2000)));
        finish();
    });
}

function finish() {
    console.log('\nHit/miss/dirty-unit report (warm cache after each edit):');
    console.log(boxTable(table));
    if (failures.length) {
        console.log(`\nobj-cache-e2e: ${failures.length} gate(s) FAILED: ${failures.join(', ')}  (work: ${W})`);
        process.exit(1);
    }
    console.log(`\nobj-cache-e2e: all gates passed  (work: ${W})`);
    rmrf(W);
}

function boxTable(rows) {
    const w = rows[0].map((_, c) => Math.max(...rows.map(r => r[c].length)));
    const line = (l, m, r) => l + w.map(n => '─'.repeat(n + 2)).join(m) + r;
    const row = r => '│' + r.map((s, c) => ` ${s.padEnd(w[c])} `).join('│') + '│';
    const out = [line('┌', '┬', '┐')];
    rows.forEach((r, i) => { out.push(row(r)); out.push(i === rows.length - 1 ? line('└', '┴', '┘') : line('├', '┼', '┤')); });
    return out.join('\n');
}
