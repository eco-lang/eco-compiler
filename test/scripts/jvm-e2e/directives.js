// directives.js — the test-directive parser and output matcher of the JVM E2E runner
// (test/scripts/run-jvm-e2e.js; plans/jvm-backend-07-e2e-runner.md).
//
// A second reader of the directive grammar, like the JS runner's (run-js-e2e.js), ported line by
// line from the one authoritative C++ reader, test/CheckPatterns.hpp, with the Elm E2E hosts'
// choices from test/ElmE2ETestBase.hpp:
//   - prefixes "-- CHECK:" / "-- CHECK-NOT:" and the variants derived from them (DAG, SAME, NEXT,
//     LABEL), found ANYWHERE in a line (CheckPatterns.hpp extractCheckPatternsImpl); any other
//     "-- CHECK-<WORD>:" is a parse error except the CHECK-MLIR family;
//   - matching CheckOrder::Unordered (verifyE2EPatterns): every positive pattern only has to occur
//     somewhere; CHECK-DAG and CHECK-LABEL are plain CHECKs; SAME/NEXT chain to the previous positive
//     directive line by line; CHECK-NOT must not occur anywhere; {{regex}} segments are ECMAScript
//     regex, the rest literal; a malformed regex falls back to a substring search of the raw pattern;
//   - the legacy `Expected output: "..."` block when a test has no CHECK line (extractExpectedOutput);
//   - the process directives (EXIT, STDIN, STDIN-DELAY-MS, ENV, UNSETENV, RLIMIT-FSIZE, BOXES,
//     XFAIL-BOXES, XFAIL-NATIVE, COMPILE-ERROR, TEXT-MLIR, CONFIG, JS-ONLY, LINUX-ONLY) at the start of a
//     line, with the C++ reader's validation (a malformed value is an error).
// JVM-specific:
//   - `-- SKIP-JVM: <reason>` skips the test on the JVM; the reason is mandatory.
//   - `-- FLAGS:` (worker flags): as extractFlagsDirective (ElmE2ETestBase.hpp) reads it, the first line
//     starting with the marker, trimmed of spaces, tabs and CR; blank means no flags. The runner passes
//     it to the JVM kernel through a UTF-8 file named by -Deco.flags.file.
//   - Every other line of the form `-- NAME:` with NAME in capitals (a directive by shape) whose
//     NAME this file does not know is a parse error, so a directive added to CheckPatterns.hpp
//     cannot be silently ignored here. Known prose markers (DIVERGENCE, ELM, INTERNAL) and the
//     other runners' markers (SKIP-JS, SKIP-AOT) are known and ignored.
// If CheckPatterns.hpp changes, change this file in the same edit (program-tests.md: one grammar,
// every reader in step).
'use strict';

// ------------------------------------------------------------------------------------------------
// CHECK family (CheckPatterns.hpp)

// trimCheckPattern: leading " \t", trailing " \t\r\n" -- exactly, including its edge cases (an
// all-blank body is left untouched, so "-- CHECK:   " yields the pattern "   ", as in C++).
function trimCheckPattern(p) {
    let start = -1;
    for (let i = 0; i < p.length; i++) if (p[i] !== ' ' && p[i] !== '\t') { start = i; break; }
    if (start >= 0) p = p.slice(start);
    let end = -1;
    for (let i = p.length - 1; i >= 0; i--) {
        const c = p[i];
        if (c !== ' ' && c !== '\t' && c !== '\r' && c !== '\n') { end = i; break; }
    }
    if (end >= 0) p = p.slice(0, end + 1);
    return p;
}

function variantPrefix(checkPrefix, word) {
    let base = checkPrefix;
    if (base.endsWith(':')) base = base.slice(0, -1);
    return base + '-' + word + ':';
}

function family(checkPrefix, notPrefix) {
    const bare = checkPrefix.endsWith(':') ? checkPrefix.slice(0, -1) : checkPrefix;
    return {
        check: checkPrefix, notP: notPrefix,
        dag: variantPrefix(checkPrefix, 'DAG'), same: variantPrefix(checkPrefix, 'SAME'),
        next: variantPrefix(checkPrefix, 'NEXT'), label: variantPrefix(checkPrefix, 'LABEL'),
        bareBase: bare,
    };
}

const SUPPORTED_CHECKS = 'CHECK, CHECK-NOT, CHECK-DAG, CHECK-SAME, CHECK-NEXT, CHECK-LABEL';

// std::getline over a string: split on '\n', no final empty piece.
function getlines(content) {
    const lines = content.split('\n');
    if (lines.length && lines[lines.length - 1] === '') lines.pop();
    return lines;
}

// extractCheckPatterns(content, "-- CHECK:", "-- CHECK-NOT:") -> [{pattern, negated, kind,
// continuations: [{kind: 'same'|'next', pattern}]}]. Throws on an unknown CHECK-* variant.
function extractCheckPatterns(content, checkPrefix = '-- CHECK:', notPrefix = '-- CHECK-NOT:') {
    const f = family(checkPrefix, notPrefix);
    const patterns = [];
    let lastPositive = -1;
    const grab = (line, pos, len) => trimCheckPattern(line.slice(pos + len));
    for (const line of getlines(content)) {
        let d = null, p = '', unknown = '', pos;
        if ((pos = line.indexOf(f.notP)) >= 0) { d = 'not'; p = grab(line, pos, f.notP.length); }
        else if ((pos = line.indexOf(f.same)) >= 0) { d = 'same'; p = grab(line, pos, f.same.length); }
        else if ((pos = line.indexOf(f.next)) >= 0) { d = 'next'; p = grab(line, pos, f.next.length); }
        else if ((pos = line.indexOf(f.dag)) >= 0) { d = 'dag'; p = grab(line, pos, f.dag.length); }
        else if ((pos = line.indexOf(f.label)) >= 0) { d = 'label'; p = grab(line, pos, f.label.length); }
        else if ((pos = line.indexOf(f.check)) >= 0) { d = 'check'; p = grab(line, pos, f.check.length); }
        else if ((pos = line.indexOf(f.bareBase + '-')) >= 0) {
            const after = pos + f.bareBase.length;
            const colon = line.indexOf(':', after);
            let wordEnd = -1;
            for (let i = after; i < line.length; i++) if (line[i] === ' ' || line[i] === '\t') { wordEnd = i; break; }
            if (colon >= 0 && (wordEnd < 0 || colon < wordEnd)) {
                const word = line.slice(after + 1, colon);
                // `-- CHECK-MODE:` is a harness directive, not a CHECK (CheckPatterns.hpp).
                if (!word.startsWith('MLIR') && word !== 'MODE') unknown = line.slice(pos, colon + 1);
            }
        }
        if (d === null) {
            if (unknown) {
                throw new Error('unsupported CHECK variant in test file: ' + unknown +
                    ' (supported: ' + SUPPORTED_CHECKS + ')');
            }
            continue;
        }
        if (!p) continue;
        if (d === 'not') {
            patterns.push({ pattern: p, negated: true, kind: 'check', continuations: [] });
            lastPositive = -1;
        } else if (d === 'same' || d === 'next') {
            if (lastPositive >= 0) patterns[lastPositive].continuations.push({ kind: d, pattern: p });
            else {
                patterns.push({ pattern: p, negated: false, kind: 'check', continuations: [] });
                lastPositive = patterns.length - 1;
            }
        } else {
            patterns.push({ pattern: p, negated: false, kind: d, continuations: [] });
            lastPositive = patterns.length - 1;
        }
    }
    return patterns;
}

// buildCheckRegexStr: null without "{{"; literal segments escaped, {{...}} bodies verbatim; an
// unmatched "{{" makes the rest literal.
const REGEX_SPECIALS = '.^$|?*+()[]{}\\';
function buildCheckRegexStr(pattern) {
    if (pattern.indexOf('{{') < 0) return null;
    let re = '';
    let pos = 0;
    const lit = (end) => {
        for (let i = pos; i < end; i++) {
            const c = pattern[i];
            if (REGEX_SPECIALS.indexOf(c) >= 0) re += '\\';
            re += c;
        }
    };
    while (pos < pattern.length) {
        const open = pattern.indexOf('{{', pos);
        if (open < 0) { lit(pattern.length); break; }
        lit(open);
        const close = pattern.indexOf('}}', open + 2);
        if (close < 0) { pos = open; lit(pattern.length); break; }
        re += pattern.slice(open + 2, close);
        pos = close + 2;
    }
    return re;
}

// std::regex's ECMAScript grammar has POSIX classes inside brackets ("[[:digit:]]"), JS does not:
// rewrite them to the equivalent ASCII ranges (the "C" locale's classes).
const POSIX_CLASSES = {
    alnum: '0-9A-Za-z', alpha: 'A-Za-z', blank: ' \\t', cntrl: '\\x00-\\x1f\\x7f', digit: '0-9',
    d: '0-9', graph: '\\x21-\\x7e', lower: 'a-z', print: '\\x20-\\x7e',
    punct: '!-\\/:-@\\[-`{-~', space: ' \\t\\n\\r\\f\\v', s: ' \\t\\n\\r\\f\\v', upper: 'A-Z',
    xdigit: '0-9A-Fa-f', w: '0-9A-Za-z_',
};
function posixToJs(re) {
    let out = '', inBracket = false;
    for (let i = 0; i < re.length; i++) {
        const c = re[i];
        if (c === '\\') { out += c + (re[i + 1] || ''); i++; continue; }
        if (!inBracket) {
            if (c === '[') { inBracket = true; out += c; if (re[i + 1] === '^') { out += '^'; i++; } continue; }
            out += c;
            continue;
        }
        if (c === '[' && re[i + 1] === ':') {
            const end = re.indexOf(':]', i + 2);
            const name = end > 0 ? re.slice(i + 2, end) : null;
            if (name !== null && Object.prototype.hasOwnProperty.call(POSIX_CLASSES, name)) {
                out += POSIX_CLASSES[name];
                i = end + 1;
                continue;
            }
        }
        if (c === ']') inBracket = false;
        out += c;
    }
    return out;
}

// Patterns are matched as byte strings (the runner reads sources and output as latin1), so a
// regex sees bytes exactly as std::regex does (`.` is one byte of a UTF-8 sequence, as in C++).
const regexCache = new Map();
function compiled(pattern) {
    if (regexCache.has(pattern)) return regexCache.get(pattern);
    const s = buildCheckRegexStr(pattern);
    let re;
    if (s === null) re = null;
    else { try { re = new RegExp(posixToJs(s)); } catch (e) { re = 'bad'; } }
    regexCache.set(pattern, re);
    return re;
}

// findPatternIn(text, from, pattern) -> [begin, end) or null.
function findPatternIn(text, from, pattern) {
    if (from > text.length) return null;
    const re = compiled(pattern);
    if (re === null || re === 'bad') {
        const p = text.indexOf(pattern, from);
        return p < 0 ? null : [p, p + pattern.length];
    }
    const m = re.exec(text.slice(from));
    return m ? [from + m.index, from + m.index + m[0].length] : null;
}

function patternMatches(output, pattern) {
    return findPatternIn(output, 0, pattern) !== null;
}

function groupMatches(lines, cp) {
    for (let i = 0; i < lines.length; i++) {
        let searchFrom = 0;
        for (;;) {
            const base = findPatternIn(lines[i], searchFrom, cp.pattern);
            if (!base) break;
            let curLine = i, curPos = base[1], ok = true;
            for (const c of cp.continuations) {
                if (c.kind === 'same') {
                    const m = findPatternIn(lines[curLine], curPos, c.pattern);
                    if (!m) { ok = false; break; }
                    curPos = m[1];
                } else {
                    curLine++;
                    if (curLine >= lines.length) { ok = false; break; }
                    const m = findPatternIn(lines[curLine], 0, c.pattern);
                    if (!m) { ok = false; break; }
                    curPos = m[1];
                }
            }
            if (ok) return true;
            searchFrom = base[0] + 1;
        }
    }
    return false;
}

function splitLines(output) {
    return getlines(output).map((l) => (l.endsWith('\r') ? l.slice(0, -1) : l));
}

function describeGroup(cp) {
    let d = cp.pattern;
    if (cp.continuations.length) {
        d += ' (with ' + cp.continuations.length + ' CHECK-SAME/CHECK-NEXT continuation(s))';
    }
    return d;
}

// verifyPatternsUnordered -> '' on success, else the diagnostic (the C++ wording).
function verifyPatterns(output, patterns) {
    let lines = null;
    for (const cp of patterns) {
        if (cp.negated) {
            if (patternMatches(output, cp.pattern)) return 'Unexpected pattern (CHECK-NOT): ' + cp.pattern;
            continue;
        }
        if (!cp.continuations.length) {
            if (!patternMatches(output, cp.pattern)) return 'Missing pattern: ' + cp.pattern;
            continue;
        }
        if (lines === null) lines = splitLines(output);
        if (!groupMatches(lines, cp)) return 'Missing pattern: ' + describeGroup(cp);
    }
    return '';
}

// extractExpectedOutput: R"(Expected output:\s*\"([^\"]+)\")" (std::regex ECMAScript).
function extractExpectedOutput(content) {
    const m = /Expected output:\s*"([^"]+)"/.exec(content);
    return m ? m[1] : '';
}

// ------------------------------------------------------------------------------------------------
// Line-start directives (CheckPatterns.hpp forEachDirectiveLine and the extract* functions)

// Every `marker` line's rest, trailing '\r' removed.
function directiveLines(content, marker) {
    const out = [];
    for (const line of content.split('\n')) {
        if (line.startsWith(marker)) {
            let rest = line.slice(marker.length);
            if (rest.endsWith('\r')) rest = rest.slice(0, -1);
            out.push(rest);
        }
    }
    return out;
}

const isBlank = (t) => /^[ \t]*$/.test(t);

// extractExitDirective: first occurrence; std::stoi of the trimmed text must use it all.
function extractExit(content) {
    const lines = directiveLines(content, '-- EXIT:');
    if (!lines.length) return null;
    const t = trimCheckPattern(lines[0]);
    // std::stoi: optional leading whitespace (already trimmed), sign, digits, int range.
    if (!/^[+-]?\d+$/.test(t)) throw new Error("malformed EXIT directive: '" + lines[0] + "'");
    const v = parseInt(t, 10);
    if (v > 2147483647 || v < -2147483648) throw new Error("malformed EXIT directive: '" + lines[0] + "'");
    return v;
}

function extractStdin(content) {
    const lines = directiveLines(content, '-- STDIN:');
    if (!lines.length) return null;
    let out = '';
    for (const rest of lines) {
        const text = rest.startsWith(' ') ? rest.slice(1) : rest;
        for (let i = 0; i < text.length; i++) {
            if (text[i] === '\\' && i + 1 < text.length) {
                const n = text[i + 1];
                if (n === 'n') { out += '\n'; i++; continue; }
                if (n === 't') { out += '\t'; i++; continue; }
                if (n === '\\') { out += '\\'; i++; continue; }
            }
            out += text[i];
        }
    }
    return out;
}

function extractEnv(content) {
    return directiveLines(content, '-- ENV:').map((rest) => {
        const t = trimCheckPattern(rest);
        const eq = t.indexOf('=');
        const name = eq < 0 ? t : t.slice(0, eq);
        if (eq < 0 || !name || /[ \t$]/.test(name)) {
            throw new Error("malformed ENV directive (want NAME=VALUE): '" + rest + "'");
        }
        return [name, t.slice(eq + 1)];
    });
}

function extractUnsetenv(content) {
    const out = [];
    for (const rest of directiveLines(content, '-- UNSETENV:')) {
        const names = rest.split(/[ \t\n\v\f\r]+/).filter(Boolean);
        for (const n of names) {
            if (/[=$]/.test(n)) throw new Error("malformed UNSETENV directive: '" + rest + "'");
            out.push(n);
        }
        if (!names.length) throw new Error('empty UNSETENV directive');
    }
    return out;
}

function extractCount(content, marker) {
    const lines = directiveLines(content, marker);
    if (!lines.length) return null;
    const t = trimCheckPattern(lines[0]);
    if (!/^\d{1,18}$/.test(t)) throw new Error('malformed ' + marker + " directive: '" + lines[0] + "'");
    return Number(t);
}

// First occurrence's trimmed text, `blankText` when blank, null when absent.
function extractReason(content, marker, blankText) {
    const lines = directiveLines(content, marker);
    if (!lines.length) return null;
    const t = trimCheckPattern(lines[0]);
    return isBlank(t) ? blankText : t;
}

function expandVars(value, lookup) {
    let out = '';
    for (let i = 0; i < value.length; i++) {
        if (value[i] !== '$') { out += value[i]; continue; }
        if (i + 1 < value.length && value[i + 1] === '$') { out += '$'; i++; continue; }
        if (i + 1 < value.length && value[i + 1] === '{') {
            const close = value.indexOf('}', i + 2);
            if (close < 0) throw new Error("unterminated ${ in ENV value '" + value + "'");
            const name = value.slice(i + 2, close);
            const v = lookup(name);
            if (v === undefined || v === null) {
                throw new Error("ENV value '" + value + "': ${" + name + '} is not known to this harness');
            }
            out += v;
            i = close;
            continue;
        }
        out += '$';
    }
    return out;
}

// ------------------------------------------------------------------------------------------------
// Directive census and the unknown-directive guard

// Every directive name the grammar has (CheckPatterns.hpp header, R2-e2e.md §1), and what the JVM
// runner does with it.
const KNOWN = {
    'CHECK': 'match', 'CHECK-NOT': 'match', 'CHECK-NEXT': 'match', 'CHECK-SAME': 'match',
    'CHECK-DAG': 'match', 'CHECK-LABEL': 'match',
    'CHECK-MLIR': 'ignored (native MLIR shape)', 'CHECK-MLIR-NOT': 'ignored (native MLIR shape)',
    'CHECK-MLIR-DAG': 'ignored (native MLIR shape)', 'CHECK-MLIR-SAME': 'ignored (native MLIR shape)',
    'CHECK-MLIR-NEXT': 'ignored (native MLIR shape)', 'CHECK-MLIR-LABEL': 'ignored (native MLIR shape)',
    'EXIT': 'applied', 'STDIN': 'applied', 'STDIN-DELAY-MS': 'applied', 'ENV': 'applied',
    'UNSETENV': 'applied', 'RLIMIT-FSIZE': 'applied',
    'COMPILE-ERROR': 'applied (compile must fail; CHECKs match the compiler output)',
    'SKIP-JVM': 'applied (skip; reason mandatory)', 'JS-ONLY': 'applied (skip, as native)',
    'LINUX-ONLY': 'applied (skip off Linux)',
    'FLAGS': 'applied (JSON through -Deco.flags.file)',
    'BOXES': 'applied (box census agent; report-only unless --enforce-boxes)',
    'XFAIL-BOXES': 'applied (with BOXES)',
    'XFAIL-NATIVE': 'ignored (native only)', 'TEXT-MLIR': 'ignored (JIT only)',
    'CONFIG': 'ignored (JIT only; the JVM runs have their own profile)',
    'CHECK-MODE': 'ignored (JIT dev-mode harness)',
    'SKIP-JS': 'ignored (JS runner)', 'SKIP-AOT': 'ignored (AOT runner)',
    'LEVEL-DEPENDENT': 'ignored (eco-run engine of the AOT runner)',
    'DIVERGENCE': 'ignored (prose)', 'ELM': 'ignored (prose)', 'INTERNAL': 'ignored (prose)',
};

const DIRECTIVE_SHAPE = /^-- ([A-Z][A-Z0-9]*(?:-[A-Z0-9]+)*):/;

// Names of the line-start directives in file order (with repeats).
function directiveNames(content) {
    const out = [];
    for (const line of content.split('\n')) {
        const m = DIRECTIVE_SHAPE.exec(line);
        if (m) out.push(m[1]);
    }
    return out;
}

// ------------------------------------------------------------------------------------------------
// One test's directives, everything the runner needs. Throws on any parse error.

function parseTest(content, opts = {}) {
    const platform = opts.platform || process.platform;
    const names = directiveNames(content);
    for (const n of names) {
        if (!Object.prototype.hasOwnProperty.call(KNOWN, n)) {
            throw new Error('unknown directive -- ' + n + ': (the JVM runner knows: ' +
                Object.keys(KNOWN).join(', ') + '; add it to test/scripts/jvm-e2e/directives.js' +
                ' together with test/CheckPatterns.hpp)');
        }
    }
    const t = {};
    t.patterns = extractCheckPatterns(content);
    // The CHECK-MLIR family is parsed (so a malformed one is still an error) and dropped.
    extractCheckPatterns(content, '-- CHECK-MLIR:', '-- CHECK-MLIR-NOT:');
    if (!t.patterns.length) {
        const expected = extractExpectedOutput(content);
        if (expected) t.patterns.push({ pattern: expected, negated: false, kind: 'check', continuations: [] });
    }
    t.exit = extractExit(content);
    t.stdin = extractStdin(content);
    t.stdinDelay = extractCount(content, '-- STDIN-DELAY-MS:');
    t.fsize = extractCount(content, '-- RLIMIT-FSIZE:');
    t.env = extractEnv(content);
    t.unset = extractUnsetenv(content);
    for (const [name] of t.env) {
        if (t.unset.includes(name)) throw new Error('ENV and UNSETENV both name ' + name);
    }
    // -- BOXES: n and -- XFAIL-BOXES: (CheckPatterns.hpp extractBoxesDirective, xfailBoxesReason) and
    // the JIT harness's checks on them (ElmE2ETestBase.hpp: XFAIL-BOXES needs BOXES; a BOXES test may
    // not set or unset the census's variables).
    t.boxes = extractCount(content, '-- BOXES:');
    t.xfailBoxes = extractReason(content, '-- XFAIL-BOXES:', 'no reason given');
    if (t.xfailBoxes !== null && t.boxes === null) throw new Error('-- XFAIL-BOXES: without -- BOXES:');
    if (t.boxes !== null) {
        const reserved = (n) => n === 'ECO_INLINE_ALLOC' || n === 'ECO_BOX_CENSUS_OUT';
        for (const [name] of t.env) {
            if (reserved(name)) throw new Error('-- ENV: may not set ' + name + ' in a -- BOXES: test');
        }
        for (const name of t.unset) {
            if (reserved(name)) throw new Error('-- UNSETENV: may not name ' + name + ' in a -- BOXES: test');
        }
    }
    t.compileError = extractReason(content, '-- COMPILE-ERROR:', 'no description given');
    if (t.compileError !== null && !t.patterns.length) {
        throw new Error('a COMPILE-ERROR test needs CHECK lines describing the error report');
    }
    // First FLAGS line only, trimmed; blank is no flags (extractFlagsDirective).
    const flagLines = directiveLines(content, '-- FLAGS:');
    const flagText = flagLines.length ? flagLines[0].replace(/^[ \t\r]+|[ \t\r]+$/g, '') : '';
    t.flags = flagText === '' ? null : flagText;
    t.skip = null;
    const skipJvm = directiveLines(content, '-- SKIP-JVM:');
    if (skipJvm.length) {
        const r = trimCheckPattern(skipJvm[0]);
        if (isBlank(r)) throw new Error('-- SKIP-JVM: needs a reason');
        t.skip = { cls: 'skip-jvm', reason: 'SKIP-JVM: ' + r };
    }
    const jsOnly = extractReason(content, '-- JS-ONLY:', 'no reason given');
    if (!t.skip && jsOnly !== null) t.skip = { cls: 'js-only', reason: 'JS-ONLY: ' + jsOnly };
    const linuxOnly = extractReason(content, '-- LINUX-ONLY:', 'no reason given');
    if (!t.skip && linuxOnly !== null && platform !== 'linux') {
        t.skip = { cls: 'linux-only', reason: 'LINUX-ONLY: ' + linuxOnly };
    }
    t.directiveNames = names;
    return t;
}

module.exports = {
    trimCheckPattern, extractCheckPatterns, buildCheckRegexStr, findPatternIn, patternMatches,
    verifyPatterns, splitLines, extractExpectedOutput, directiveLines, extractExit, extractStdin,
    extractEnv, extractUnsetenv, extractCount, extractReason, expandVars, directiveNames, parseTest,
    KNOWN,
};
