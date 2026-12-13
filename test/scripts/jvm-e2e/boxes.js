// boxes.js — the JVM E2E runner's box census (test/scripts/run-jvm-e2e.js;
// plans/jvm-phase4-01-box-census.md): reading the census the agent writes
// (jvm/tools/boxcensus, build/jvm/eco-box-census.jar), the `-- BOXES: n` / `-- XFAIL-BOXES:` verdict
// with native semantics (test/ElmE2ETestBase.hpp applyBoxes), and the tier census outputs.
//
// Native semantics, ported: a test with `-- BOXES: n` passes its BOXES check when the boxed Int,
// Float and Char of the whole child process (flags and port echo included) are at most n. The check
// is made only when the test otherwise passed (not interrupted, timed out, signalled or failed). No
// census recorded is a failure. A failure reads
//   BOXES: <total> boxed (Int <i>, Float <f>, Char <c>), at most <n> (-- BOXES:)
//   census: <file>
//   top: <sites>
// `-- XFAIL-BOXES: <reason>` turns that failure into a pass with the note "XFAIL: <reason> -- <first
// line>", and a pass into the failure "XPASS: the test is within its -- BOXES: limit; remove its
// -- XFAIL-BOXES line".
//
// JVM difference (phase 4, ruled by the coordinator): the bound applies to the boxes OUTSIDE the
// run-time allow-list (design_docs/jvm-backend/box-allowlist.md, its `box-allowlist runtime` block:
// causes the JVM cannot avoid, each justified there; the same list forbid mode uses). The agent marks
// each site with the pattern that allows it (the census's `allowed` column, filled whenever it is
// given `allow=`); the verdict counts the rest. The summary shows both numbers and flags a test that
// passes only because of the allow-list.
//
// On the JVM a box is a box operation (Long.valueOf, Double.valueOf, ElmChar.of, Rt.box*, new
// Long/Double), cache hits included: natively every box allocates, so the operation is the analogue;
// the census also reports the allocating ones and their bytes (16 each).
'use strict';

const fs = require('fs');
const path = require('path');

// The census TSV (BoxCensus.HEADER): site kind cause class method line target count allocating bytes allowed.
function parseCensus(text) {
    const lines = text.split('\n').filter((l) => l.length);
    if (!lines.length || !lines[0].startsWith('site\tkind\tcause\t')) return null;
    const c = { total: 0, outside: 0, int: 0, float: 0, char: 0, allocating: 0, bytes: 0, rows: [], events: [] };
    for (const l of lines.slice(1)) {
        const f = l.split('\t');
        const row = { kind: f[1], cause: f[2], cls: f[3], method: f[4], line: Number(f[5]), target: f[6],
                      count: Number(f[7]), allocating: Number(f[8]), bytes: Number(f[9]), allowed: f[10] || '' };
        if (row.kind === 'event') { c.events.push(row); continue; }
        c.rows.push(row);
        c.total += row.count;
        if (!row.allowed) c.outside += row.count;
        c.allocating += row.allocating;
        c.bytes += row.bytes;
        if (row.kind === 'Int') c.int += row.count;
        else if (row.kind === 'Float') c.float += row.count;
        else if (row.kind === 'Char') c.char += row.count;
    }
    return c;
}

function readCensus(file) {
    let text;
    try { text = fs.readFileSync(file, 'utf8'); } catch (e) { return null; }
    return parseCensus(text);
}

function siteName(r) {
    return r.cls + '.' + r.method + (r.line > 0 ? ':' + r.line : '');
}

// The n largest sites, one per line: "<count> <kind> <cause> @ <class.method:line> (<target>)";
// `outsideOnly`: the sites the allow-list does not cover.
function topSites(census, n, outsideOnly = false) {
    return census.rows.filter((r) => !outsideOnly || !r.allowed).slice().sort((a, b) => b.count - a.count).slice(0, n)
        .map((r) => r.count + ' ' + r.kind + ' ' + r.cause + ' @ ' + siteName(r) + ' (' + r.target + ')');
}

// The BOXES check (ElmE2ETestBase.hpp applyBoxes). `limit` the -- BOXES: n (null: none),
// `xfail` the -- XFAIL-BOXES: reason or null, `census` from readCensus (null: none recorded),
// `file` the census path. -> {ok, error, note, total}; ok is the verdict as enforced.
function verdict(limit, xfail, census, file) {
    if (limit === null || limit === undefined) return { ok: true, error: '', note: '', total: null };
    let err = '';
    if (!census) {
        err = 'BOXES: no census recorded';
    } else if (census.outside > limit) {
        err = 'BOXES: ' + census.outside + ' boxed outside the allow-list (' + census.total + ' in all: Int ' + census.int +
            ', Float ' + census.float + ', Char ' + census.char + '), at most ' + limit + ' (-- BOXES:)\ncensus: ' + file;
        const top = topSites(census, 5, true);
        if (top.length) err += '\ntop: ' + top.join('\n     ');
    }
    const total = census ? census.total : null;
    if (!err) {
        if (xfail !== null && xfail !== undefined) {
            return { ok: false, error: 'XPASS: the test is within its -- BOXES: limit; remove its -- XFAIL-BOXES line', note: '', total };
        }
        return { ok: true, error: '', note: '', total };
    }
    if (xfail !== null && xfail !== undefined) {
        return { ok: true, error: '', note: 'XFAIL: ' + xfail + ' -- ' + err.split('\n')[0], total };
    }
    return { ok: false, error: err, note: '', total };
}

// The JVM options that run a program under the agent.
// `allow`: the allow-list that marks the census's allowed sites (forbid mode: also what it forbids).
function agentOpts(agentJar, censusFile, { forbid = null, allow = null, stacks = 0 } = {}) {
    const o = ['census=' + censusFile];
    if (stacks) o.push('stacks=' + stacks);
    if (forbid) o.push('forbid', 'allow=' + forbid);
    else if (allow) o.push('allow=' + allow);
    for (const x of o) if (x.includes(',')) throw new Error('box census option with a comma: ' + x);
    return ['-javaagent:' + agentJar + '=' + o.join(',')];
}

const FORBIDDEN_RE = /^eco box census: forbidden box: (.*)$/m;

function forbiddenLine(output) {
    const m = FORBIDDEN_RE.exec(output);
    return m ? m[1] : null;
}

// --- reports --------------------------------------------------------------------------------------

function pad(s, n) { s = String(s); return s.length >= n ? s : s + ' '.repeat(n - s.length); }
function lpad(s, n) { s = String(s); return s.length >= n ? s : ' '.repeat(n - s.length) + s; }

// The BOXES tests of a run: console text and <report>.boxes.tsv rows.
function boxesSummary(tests, results, enforced) {
    const sel = tests.filter((t) => t.d && t.d.boxes !== null && t.d.boxes !== undefined);
    if (!sel.length) return null;
    const tsv = ['suite\ttest\tlimit\txfail\ttotal\toutside\tint\tfloat\tchar\tallocating\tif_enforced\tby_allowlist\tstatus\ttop'];
    const lines = [];
    let within = 0, over = 0, unmeasured = 0, byAllow = 0;
    for (const t of sel) {
        const r = results.get(t.id) || {};
        const b = r.boxes || null;
        const c = b && b.census;
        let v;
        if (!r.status || r.status === 'SKIP') v = 'skipped';
        else if (b && b.verdict) v = b.verdict.ok ? (b.verdict.note ? 'XFAIL' : 'pass') : (b.verdict.error.startsWith('XPASS') ? 'XPASS' : 'FAIL');
        else v = r.status === 'FAIL' ? 'test-failed' : 'not-measured';
        if (v === 'pass' || v === 'XFAIL') within++;
        else if (v === 'FAIL' || v === 'XPASS') over++;
        else unmeasured++;
        // Passes only because of the allow-list: within the limit, but not with every box counted.
        const viaAllow = v === 'pass' && c && c.total > t.d.boxes;
        if (viaAllow) byAllow++;
        const top = c ? topSites(c, 1, v !== 'pass')[0] || topSites(c, 1)[0] || '' : '';
        tsv.push([t.suite, t.name, t.d.boxes, t.d.xfailBoxes === null ? '' : t.d.xfailBoxes, c ? c.total : '', c ? c.outside : '',
            c ? c.int : '', c ? c.float : '', c ? c.char : '', c ? c.allocating : '', v, viaAllow ? 'yes' : '', r.status || '', top].join('\t'));
        lines.push('  ' + pad(t.id, 52) + ' ' + lpad(c ? c.total : '-', 7) + ' ' + lpad(c ? c.outside : '-', 7) + ' / ' +
            pad(t.d.boxes, 4) + ' ' + pad(v + (viaAllow ? ' (allow-list)' : ''), 20) + ' ' + top);
    }
    const head = '\nBOXES tests (' + (enforced ? 'enforced' : 'report-only: --enforce-boxes makes a failure FAIL [boxes]') +
        '): ' + sel.length + ' carry -- BOXES:, ' + within + ' within the limit, ' + over + ' over, ' + unmeasured +
        ' not measured; ' + byAllow + ' within only because of the run-time allow-list\n  ' + pad('test', 52) + ' ' +
        lpad('total', 7) + ' ' + lpad('outside', 7) + ' / limit if-enforced          top site (outside the allow-list when over)';
    return { text: head + '\n' + lines.join('\n'), tsv: tsv.join('\n') + '\n', within, over, unmeasured, byAllow, n: sel.length };
}

// The tier census (--box-census): per-test totals, per cause, per site. -> {text}; writes the files.
function tierCensus(tests, results, outFile, writeAtomic) {
    const per = ['suite\ttest\tstatus\ttotal\tint\tfloat\tchar\tallocating\tbytes'];
    const causes = new Map(), sites = new Map();
    const totals = [];
    let missing = 0;
    const sum = { total: 0, int: 0, float: 0, char: 0, allocating: 0, bytes: 0 };
    for (const t of tests) {
        const r = results.get(t.id);
        if (!r || r.status === 'SKIP' || t.kind === 'compile-error') continue;
        const c = r.boxes && r.boxes.census;
        if (!c) { missing++; per.push([t.suite, t.name, r.status, '', '', '', '', '', ''].join('\t')); continue; }
        per.push([t.suite, t.name, r.status, c.total, c.int, c.float, c.char, c.allocating, c.bytes].join('\t'));
        totals.push(c.total);
        for (const k of Object.keys(sum)) sum[k] += c[k];
        const seenCause = new Set();
        for (const row of c.rows) {
            const ce = causes.get(row.cause) || { boxes: 0, allocating: 0, bytes: 0, programs: 0 };
            ce.boxes += row.count; ce.allocating += row.allocating; ce.bytes += row.bytes;
            if (!seenCause.has(row.cause)) { ce.programs++; seenCause.add(row.cause); }
            causes.set(row.cause, ce);
            const sk = [row.cause, row.cls, row.method, row.line, row.target, row.kind].join('\t');
            const se = sites.get(sk) || { boxes: 0, allocating: 0, programs: 0 };
            se.boxes += row.count; se.allocating += row.allocating; se.programs++;
            sites.set(sk, se);
        }
    }
    const base = outFile.replace(/\.tsv$/, '');
    writeAtomic(outFile, per.join('\n') + '\n');
    const cl = [...causes.entries()].sort((a, b) => b[1].boxes - a[1].boxes);
    writeAtomic(base + '.causes.tsv', 'cause\tboxes\tallocating\tbytes\tprograms\tshare\n' + cl.map(([k, v]) =>
        [k, v.boxes, v.allocating, v.bytes, v.programs, sum.total ? (100 * v.boxes / sum.total).toFixed(2) : '0'].join('\t')).join('\n') + '\n');
    const sl = [...sites.entries()].sort((a, b) => b[1].boxes - a[1].boxes);
    writeAtomic(base + '.sites.tsv', 'cause\tclass\tmethod\tline\ttarget\tkind\tboxes\tallocating\tprograms\n' +
        sl.map(([k, v]) => [k, v.boxes, v.allocating, v.programs].join('\t')).join('\n') + '\n');
    totals.sort((a, b) => a - b);
    const q = (p) => (totals.length ? totals[Math.min(totals.length - 1, Math.floor(p * (totals.length - 1) + 0.5))] : 0);
    const zero = totals.filter((x) => x === 0).length;
    const out = ['', 'Box census (' + totals.length + ' programs measured, ' + missing + ' without a census): ' + sum.total +
        ' boxes (Int ' + sum.int + ', Float ' + sum.float + ', Char ' + sum.char + '), ' + sum.allocating + ' allocating (' +
        sum.bytes + ' bytes); ' + zero + ' programs with no box; median ' + q(0.5) + ', 90th percentile ' + q(0.9) + ', max ' +
        (totals.length ? totals[totals.length - 1] : 0)];
    out.push('  by cause (boxes, share, programs):');
    for (const [k, v] of cl.slice(0, 15)) {
        out.push('    ' + lpad(v.boxes, 12) + ' ' + lpad(sum.total ? (100 * v.boxes / sum.total).toFixed(1) + '%' : '-', 6) + ' ' +
            lpad(v.programs, 5) + '  ' + k);
    }
    out.push('  top sites:');
    for (const [k, v] of sl.slice(0, 10)) {
        const f = k.split('\t');
        out.push('    ' + lpad(v.boxes, 12) + '  ' + f[0] + ' @ ' + f[1] + '.' + f[2] + (Number(f[3]) > 0 ? ':' + f[3] : '') + ' (' + f[5] + ')');
    }
    out.push('  files: ' + outFile + ' (+ .causes.tsv, .sites.tsv)');
    return { text: out.join('\n'), sum, programs: totals.length, zero, median: q(0.5) };
}

module.exports = { parseCensus, readCensus, topSites, verdict, agentOpts, forbiddenLine, boxesSummary, tierCensus, siteName };
