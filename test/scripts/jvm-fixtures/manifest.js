// manifest.js — test/jvm/fixtures-manifest.tsv: one row per `.mlir` file under test/codegen,
// test/span-codegen, test/jvm/lowering, test/jvm/dialect and test/max (plans/jvm-phase2-07-mlir-fixtures.md).
//
// Columns (tab-separated; `#` lines are comments; the first non-comment line is the header):
//   suite    directory below test/ (codegen, span-codegen, jvm/lowering, jvm/dialect, max)
//   file     the fixture's file name
//   kind     A executable (a `-emit=jit` RUN line), B verifier-negative (every line `not`, rejected
//            by the shared verifier), C native IR shape (IR-shape lines, late native rejections,
//            no-RUN probes), D other (parse/print round trips, MAX graphs, the JVM's own fixtures)
//   subkind  jit | jit+ir | verifier | ir-shape | late-rejection | probe | parse-print | max |
//            jvm-lowering | jvm-dialect
//   tier     the research tier (design_docs/jvm-backend/research2/RC-mlir-tests.tsv jvm_tier), or
//            the tier assigned since
//   status   run | out
//   reason   `-` for run rows; for out rows one of REASONS below
//   runs     the 1-based RUN lines the JVM runs (comma-separated), `-` for out rows
//   emits    every RUN line's shape (runlines.js shape), comma-separated
//   note     free text: what an out row would need, which RUN lines of a mixed fixture are not run
'use strict';

const fs = require('fs');
const path = require('path');

const COLUMNS = ['suite', 'file', 'kind', 'subkind', 'tier', 'status', 'reason', 'runs', 'emits', 'note'];
const KINDS = ['A', 'B', 'C', 'D'];
const SUBKINDS = ['jit', 'jit+ir', 'verifier', 'ir-shape', 'late-rejection', 'probe', 'parse-print', 'max', 'jvm-lowering', 'jvm-dialect'];
const REASONS = {
    'native-ir': 'asserts the shape of native IR (eco/LLVM dialect, LLVM IR): no JVM meaning',
    'late-rejection': 'rejected by a native pass or the LLVM lowering, not by the shared verifier',
    'native-probe': 'no RUN line: a native statepoint/LLVM lowering probe (must lower to LLVM)',
    'llvm-dialect': 'hand-written llvm.* ops (raw heap words, runtime C symbols): no JVM meaning',
    'native-repr': 'tests native object layout or pointer bits (eco.allocate*, embedded constants)',
    'native-flag': 'the JIT line needs a native ecoc flag (-forbid-primitive-boxes, --exe-reachability)',
    'native-crash': '`not --crash`: expects a native fatal signal',
    'span': 'span/cursor model (elm/bytes machinery), out of the JVM backend for this phase',
    'own-runner': 'the JVM lowering fixtures: run by jvm-lowering-test (run-lowering-tests.sh)',
    'dialect-runner': 'the jvm dialect fixtures: run by jvm-dialect-test (test/jvm/dialect/run-jvm-dialect-tests.js)',
    'not-eco': 'not an eco-dialect module (MAX graph)',
    'parse-print': 'prints ecoc\'s parsed MLIR (-emit=mlir): backend-independent, not a JVM test',
    'lowering-gap': 'needs an op or shape eco-jvmc does not lower yet (see note; lowering list)',
    'divergence': 'JVM output differs from native for a documented reason (see note)',
};

function readManifest(file) {
    const text = fs.readFileSync(file, 'utf8');
    const rows = [];
    let header = null;
    const errors = [];
    text.split('\n').forEach((line, i) => {
        if (!line || line.startsWith('#')) return;
        const cells = line.split('\t');
        if (!header) {
            header = cells;
            if (header.join('\t') !== COLUMNS.join('\t')) errors.push('header is not ' + COLUMNS.join(','));
            return;
        }
        if (cells.length !== COLUMNS.length) { errors.push('line ' + (i + 1) + ': ' + cells.length + ' cells'); return; }
        const r = { line: i + 1 };
        COLUMNS.forEach((c, k) => { r[c] = cells[k]; });
        rows.push(r);
    });
    return { rows, errors };
}

// Static checks of one row (the content-dependent checks are in selftest.js).
function rowErrors(r) {
    const e = [];
    if (!KINDS.includes(r.kind)) e.push('kind ' + r.kind);
    if (!SUBKINDS.includes(r.subkind)) e.push('subkind ' + r.subkind);
    if (r.status !== 'run' && r.status !== 'out') e.push('status ' + r.status);
    if (r.status === 'run') {
        if (r.reason !== '-') e.push('a run row has reason ' + r.reason);
        if (!/^[0-9]+(,[0-9]+)*$/.test(r.runs)) e.push('a run row needs RUN line numbers, not ' + r.runs);
        if (r.kind !== 'A' && r.kind !== 'B') e.push('only kinds A and B run on the JVM');
    } else {
        if (!Object.prototype.hasOwnProperty.call(REASONS, r.reason)) e.push('unknown reason ' + r.reason);
        if (r.runs !== '-') e.push('an out row has runs ' + r.runs);
        if ((r.reason === 'lowering-gap' || r.reason === 'divergence') && !r.note) e.push(r.reason + ' needs a note');
    }
    return e;
}

// Every .mlir file of the fixture directories, as "<suite>/<file>".
const SUITE_DIRS = ['codegen', 'span-codegen', 'jvm/lowering', 'jvm/dialect', 'max'];
function fixtureFiles(repoRoot) {
    const out = [];
    for (const s of SUITE_DIRS) {
        const dir = path.join(repoRoot, 'test', s);
        let names = [];
        try { names = fs.readdirSync(dir); } catch (e) { continue; }
        for (const n of names.sort()) if (n.endsWith('.mlir')) out.push(s + '/' + n);
    }
    return out;
}

module.exports = { COLUMNS, KINDS, SUBKINDS, REASONS, SUITE_DIRS, readManifest, rowErrors, fixtureFiles };
