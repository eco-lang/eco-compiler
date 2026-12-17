// runlines.js — the `// RUN:` grammar of the codegen / span-codegen fixture suites, ported line by
// line from CodegenIsolatedTest::parseRunLines, unsetEnvNames and isExpectedFail
// (test/codegen/CodegenIsolatedTest.hpp), for test/scripts/run-jvm-fixtures.js.
//
//   // RUN: [not [--crash]] [env NAME=VALUE...] %ecoc %s [-emit=MODE] [ARGS...] [2>&1]
//   //        | %FileCheck %s [--check-prefix=P | --check-prefixes=P,Q]
//
// Anything else is an error, with the C++ message. A fixture without RUN lines yields one implicit
// line `%ecoc %s` with no FileCheck (prefixes empty). Sources are read as latin1 (one char per
// byte), as the C++ reads bytes. `--self-test` compares this file with the C++ on every fixture
// (jvm-fixtures/selftest.js); if the C++ changes, change this file in the same edit.
'use strict';

const ECOC_DEFAULT_EMIT = 'mlir-llvm';  // kEcocDefaultEmit (ecoc.cpp's default -emit)

// std::getline over a string: split on '\n', no final empty piece.
function getlines(content) {
    const lines = content.split('\n');
    if (lines.length && lines[lines.length - 1] === '') lines.pop();
    return lines;
}

// `istream >> std::string` tokens: split on the C locale's isspace characters.
function tokens(s) {
    return s.split(/[ \t\n\v\f\r]+/).filter((t) => t.length > 0);
}

// std::getline(names, n, ','): pieces between commas; a trailing comma gives no last empty piece.
function commaPieces(list) {
    if (list === '') return [];
    const parts = list.split(',');
    if (parts[parts.length - 1] === '') parts.pop();
    return parts;
}

// parseRunLines(content) -> [{text, index (1-based), expectFail, expectCrash, env: [..],
// emitMode, ecocArgs: [..], prefixes: [..], implicit}]. Throws Error on an unsupported line.
function parseRunLines(content) {
    const runs = [];
    const tag = '// RUN:';
    for (let line of getlines(content)) {
        if (line.endsWith('\r')) line = line.slice(0, -1);
        let start = -1;
        for (let i = 0; i < line.length; i++) if (line[i] !== ' ' && line[i] !== '\t') { start = i; break; }
        if (start < 0 || !line.startsWith(tag, start)) continue;
        const run = {
            text: line.slice(start), index: runs.length + 1, expectFail: false, expectCrash: false,
            env: [], emitMode: ECOC_DEFAULT_EMIT, ecocArgs: [], prefixes: [], implicit: false,
        };
        const fail = (why) => { throw new Error('unsupported RUN line (' + why + '): ' + run.text); };
        const body = line.slice(start + tag.length);
        const bar = body.indexOf('|');
        if (bar < 0) fail('no `| %FileCheck %s`');
        if (body.indexOf('|', bar + 1) >= 0) fail('more than one pipe');

        const toks = tokens(body.slice(0, bar));
        let i = 0;
        if (i < toks.length && toks[i] === 'not') {
            run.expectFail = true;
            i++;
            if (i < toks.length && toks[i] === '--crash') { run.expectCrash = true; i++; }
            else if (i < toks.length && /^--status=[0-9]+$/.test(toks[i])) {
                run.expectStatus = parseInt(toks[i].slice(9), 10); i++;
            }
        }
        if (i < toks.length && toks[i] === 'env') {
            for (i++; i < toks.length && toks[i].indexOf('=') >= 0 && toks[i][0] !== '-' && toks[i][0] !== '%'; i++) {
                run.env.push(toks[i]);
            }
        }
        if (i >= toks.length || toks[i] !== '%ecoc') fail('expected %ecoc');
        let sawInput = false;
        for (i++; i < toks.length; i++) {
            const t = toks[i];
            if (t === '%s') sawInput = true;
            else if (t === '2>&1') continue;
            else if (t.startsWith('-emit=')) run.emitMode = t.slice(6);
            else if (t[0] === '%' || t[0] === '<' || t[0] === '>' || t.indexOf('>') >= 0) fail('unknown token `' + t + '`');
            else run.ecocArgs.push(t);
        }
        if (!sawInput) fail('ecoc input is not %s');

        const fc = tokens(body.slice(bar + 1));
        if (fc.length < 2 || fc[0] !== '%FileCheck' || fc[1] !== '%s') fail('expected `%FileCheck %s`');
        for (let j = 2; j < fc.length; j++) {
            const t = fc[j];
            let list;
            if (t.startsWith('--check-prefix=')) list = t.slice(15);
            else if (t.startsWith('--check-prefixes=')) list = t.slice(17);
            else fail('unsupported FileCheck option `' + t + '`');
            for (const n of commaPieces(list)) {
                if (n === '') fail('empty check prefix');
                run.prefixes.push(n);
            }
        }
        if (!run.prefixes.length) run.prefixes.push('CHECK');
        runs.push(run);
    }
    if (!runs.length) {
        runs.push({
            text: '(no RUN line: %ecoc %s must exit 0)', index: 1, expectFail: false, expectCrash: false,
            env: [], emitMode: ECOC_DEFAULT_EMIT, ecocArgs: [], prefixes: [], implicit: true,
        });
    }
    return runs;
}

// isExpectedFail: the fixture has a `// XFAIL:` line (anywhere in the text).
function isExpectedFail(content) {
    return content.indexOf('// XFAIL:') >= 0;
}

// unsetEnvNames: the names after `// UNSETENV:` (found anywhere in a line), whitespace-separated.
function unsetEnvNames(content) {
    const out = [];
    const tag = '// UNSETENV:';
    for (const line of getlines(content)) {
        const pos = line.indexOf(tag);
        if (pos < 0) continue;
        out.push(...tokens(line.slice(pos + tag.length)));
    }
    return out;
}

// runsInProcess: whether the native harness runs this line in-process (EcoRunner) rather than as
// an ecoc subprocess (informational on the JVM: every JVM run is a subprocess).
function runsInProcess(run, content) {
    return run.emitMode === 'jit' && !run.expectFail && run.env.length === 0 &&
        run.ecocArgs.length === 0 && unsetEnvNames(content).length === 0 &&
        content.indexOf('eco.crash') < 0;
}

// A short spelling of a RUN line's shape, as in the manifest's `emits` column: `jit`, `!jit`
// (not), `!!jit` (not --crash), with `+env`/`+args` when present.
function shape(run) {
    if (run.implicit) return 'none';
    let s = (run.expectCrash ? '!!' : run.expectFail ? '!' : '') + run.emitMode;
    if (run.env.length) s += '+env';
    if (run.ecocArgs.length) s += '+args';
    return s;
}

module.exports = { ECOC_DEFAULT_EMIT, getlines, parseRunLines, isExpectedFail, unsetEnvNames, runsInProcess, shape };
