#!/usr/bin/env node
// run-jvm-dialect-tests.js — the `jvm` dialect fixtures in this directory (target jvm-dialect-test;
// plans/jvm-phase3-03-dialect-and-emitter.md, runtime/src/codegen/jvm/dialect/README.md).
//
// Each *.mlir carries lit-style `// RUN:` lines (a line ending in `\` continues on the next). A RUN
// line is a bash command after these substitutions:
//   %tool     the jvm-dialect-tool binary          %s   this fixture
//   %java     java -Xverify:all                    %t   a fresh scratch directory for this fixture
//   %javap    javap                                not  `not CMD` succeeds iff CMD fails
//   %S        this directory                       %eco-jvmc  the eco-jvmc binary (--eco-jvmc)
// A line ending in `| %FileCheck %s [--check-prefix=P]` runs the command before the pipe and matches
// its stdout against the fixture's `// P:` directives (default CHECK) with the ordered FileCheck
// port of test/scripts/jvm-fixtures/checks.js (CHECK, -NOT, -DAG, -SAME, -NEXT, -LABEL, {{regex}}).
// Any other line must exit 0. Commands run under `set -o pipefail`.
//
// Usage: run-jvm-dialect-tests.js --tool PATH --java PATH --javap PATH --out DIR [--eco-jvmc PATH] [NAME...]
'use strict';

const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');
const K = require('../../scripts/jvm-fixtures/checks');

function parseArgs(argv) {
    const o = { tool: '', java: '', javap: '', out: '', 'eco-jvmc': '', names: [] };
    for (let i = 2; i < argv.length; i++) {
        const a = argv[i];
        if (a === '--tool' || a === '--java' || a === '--javap' || a === '--out' || a === '--eco-jvmc') o[a.slice(2)] = argv[++i];
        else o.names.push(a.replace(/\.mlir$/, ''));
    }
    if (!o.tool || !o.java || !o.javap || !o.out) {
        console.error('usage: run-jvm-dialect-tests.js --tool PATH --java PATH --javap PATH --out DIR [NAME...]');
        process.exit(2);
    }
    return o;
}

// The RUN lines of a fixture, continuations joined.
function runLines(content) {
    const runs = [];
    let pending = null;
    for (const raw of content.split('\n')) {
        const m = /^\s*\/\/ RUN:(.*)$/.exec(raw);
        if (!m) {
            if (pending !== null) throw new Error('a RUN line ends in \\ but the next line is not a RUN line');
            continue;
        }
        let text = m[1].trim();
        const cont = text.endsWith('\\');
        if (cont) text = text.slice(0, -1).trim();
        pending = pending === null ? text : pending + ' ' + text;
        if (!cont) {
            runs.push(pending);
            pending = null;
        }
    }
    if (pending !== null) throw new Error('the last RUN line ends in \\');
    return runs;
}

function shq(s) { return "'" + s.replace(/'/g, "'\\''") + "'"; }

function runFixture(o, name) {
    const src = path.join(__dirname, name + '.mlir');
    const content = fs.readFileSync(src, 'latin1');
    const tmp = path.join(o.out, name);
    fs.rmSync(tmp, { recursive: true, force: true });
    fs.mkdirSync(tmp, { recursive: true });
    const runs = runLines(content);
    if (!runs.length) return 'no RUN line';
    const subst = (cmd) => cmd
        .replace(/%eco-jvmc\b/g, shq(o['eco-jvmc'] || 'eco-jvmc-not-given'))
        .replace(/%tool\b/g, shq(o.tool))
        .replace(/%javap\b/g, shq(o.javap))
        .replace(/%java\b/g, shq(o.java) + ' -Xverify:all')
        .replace(/%s\b/g, shq(src))
        .replace(/%S\b/g, shq(__dirname))
        .replace(/%t\b/g, shq(tmp));
    for (let i = 0; i < runs.length; i++) {
        let cmd = runs[i];
        let prefix = null;
        const fc = /\|\s*%FileCheck\s+%s(?:\s+--check-prefix=([A-Za-z0-9_-]+))?\s*$/.exec(cmd);
        if (fc) {
            prefix = fc[1] || 'CHECK';
            cmd = cmd.slice(0, fc.index);
        }
        if (cmd.includes('%FileCheck')) return 'RUN ' + (i + 1) + ': %FileCheck must end the line';
        const script = 'set -o pipefail\nnot() { if "$@"; then return 1; else return 0; fi; }\n' + subst(cmd) + '\n';
        const r = spawnSync('bash', ['-c', script], { cwd: tmp, encoding: 'latin1', maxBuffer: 1 << 30 });
        fs.writeFileSync(path.join(tmp, 'run' + (i + 1) + '.out'), r.stdout || '', 'latin1');
        fs.writeFileSync(path.join(tmp, 'run' + (i + 1) + '.err'), r.stderr || '', 'latin1');
        if (r.status !== 0) {
            const err = (r.stderr || '').split('\n').filter((l) => l).slice(0, 3).join(' | ');
            return 'RUN ' + (i + 1) + ' exited ' + r.status + (err ? ': ' + err : '');
        }
        if (prefix) {
            const patterns = K.extractCheckPatternsForPrefixes(content, [prefix]);
            if (!patterns.length) return 'RUN ' + (i + 1) + ': no // ' + prefix + ': directive';
            const d = K.verifyPatternsOrdered(r.stdout || '', patterns);
            if (d) return 'RUN ' + (i + 1) + ' (' + prefix + '): ' + d + ' (output: ' + path.join(tmp, 'run' + (i + 1) + '.out') + ')';
        }
    }
    return '';
}

function main() {
    const o = parseArgs(process.argv);
    fs.mkdirSync(o.out, { recursive: true });
    let names = o.names;
    if (!names.length) {
        names = fs.readdirSync(__dirname).filter((n) => n.endsWith('.mlir')).sort().map((n) => n.slice(0, -5));
    }
    let pass = 0, fail = 0;
    for (const name of names) {
        let why;
        try { why = runFixture(o, name); } catch (e) { why = e.message; }
        if (!why) {
            pass++;
            console.log('PASS ' + name);
        } else {
            fail++;
            console.log('FAIL ' + name + ': ' + why);
        }
    }
    console.log('jvm-dialect-test: ' + pass + ' passed, ' + fail + ' failed');
    process.exit(fail ? 1 : 0);
}

main();
