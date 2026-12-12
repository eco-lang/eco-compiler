// checks.js — FileCheck-order matching of the codegen / span-codegen fixtures, ported line by line
// from test/CheckPatterns.hpp: extractCheckPatternsForPrefixes (the RUN line's --check-prefix(es),
// `// P:` and its variants) and verifyPatternsOrdered (CheckOrder::Ordered, the order the codegen
// harness uses: each directive matches at or after the end of the previous match, CHECK-DAG runs
// in any order between their neighbours, CHECK-LABEL blocks, SAME/NEXT continuations of the first
// base match only, CHECK-NOT absent from the whole output). The E2E runner's matcher
// (jvm-e2e/directives.js) is CheckOrder::Unordered and is NOT used here; only its exact ports of
// trimCheckPattern and buildCheckRegexStr are shared.
//
// Text is a latin1 string (one char per byte), so regex offsets and `.` behave as std::regex on
// bytes. `{{re}}` bodies are ECMAScript regex in both; std::regex's POSIX bracket classes are
// rewritten to ASCII ranges. A regex the JS engine rejects falls back to a substring search of the
// raw pattern, as the C++ does on std::regex_error. `--self-test` compares this file with the C++
// on every fixture (jvm-fixtures/selftest.js).
'use strict';

const { trimCheckPattern, buildCheckRegexStr } = require('../jvm-e2e/directives');
const { getlines } = require('./runlines');

const SUPPORTED = 'CHECK, CHECK-NOT, CHECK-DAG, CHECK-SAME, CHECK-NEXT, CHECK-LABEL';

function variantPrefix(checkPrefix, word) {
    let base = checkPrefix;
    if (base.endsWith(':')) base = base.slice(0, -1);
    return base + '-' + word + ':';
}

function family(checkPrefix, notPrefix) {
    return {
        check: checkPrefix, notP: notPrefix,
        dag: variantPrefix(checkPrefix, 'DAG'), same: variantPrefix(checkPrefix, 'SAME'),
        next: variantPrefix(checkPrefix, 'NEXT'), label: variantPrefix(checkPrefix, 'LABEL'),
        bareBase: checkPrefix.endsWith(':') ? checkPrefix.slice(0, -1) : checkPrefix,
    };
}

// extractCheckPatternsImpl over several families: a line belongs to the first family that names
// it; an unknown `<base>-WORD:` variant (not MLIR*) is an error unless a later family claims the line.
function extractWithFamilies(content, families) {
    const patterns = [];
    let lastPositive = -1;
    const grab = (line, pos, len) => trimCheckPattern(line.slice(pos + len));
    for (const line of getlines(content)) {
        let d = null, p = '', unknown = '';
        for (const f of families) {
            let pos;
            if ((pos = line.indexOf(f.notP)) >= 0) { d = 'not'; p = grab(line, pos, f.notP.length); }
            else if ((pos = line.indexOf(f.same)) >= 0) { d = 'same'; p = grab(line, pos, f.same.length); }
            else if ((pos = line.indexOf(f.next)) >= 0) { d = 'next'; p = grab(line, pos, f.next.length); }
            else if ((pos = line.indexOf(f.dag)) >= 0) { d = 'dag'; p = grab(line, pos, f.dag.length); }
            else if ((pos = line.indexOf(f.label)) >= 0) { d = 'label'; p = grab(line, pos, f.label.length); }
            else if ((pos = line.indexOf(f.check)) >= 0) { d = 'check'; p = grab(line, pos, f.check.length); }
            else if ((pos = line.indexOf(f.bareBase + '-')) >= 0 && unknown === '') {
                const after = pos + f.bareBase.length;
                const colon = line.indexOf(':', after);
                let wordEnd = -1;
                for (let i = after; i < line.length; i++) if (line[i] === ' ' || line[i] === '\t') { wordEnd = i; break; }
                if (colon >= 0 && (wordEnd < 0 || colon < wordEnd)) {
                    const word = line.slice(after + 1, colon);
                    if (!word.startsWith('MLIR')) unknown = line.slice(pos, colon + 1);
                }
            }
            if (d !== null) break;
        }
        if (d === null) {
            if (unknown) {
                throw new Error('CheckPatterns: unsupported CHECK variant in test file: ' + unknown +
                    ' (supported: ' + SUPPORTED + ')');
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

// extractCheckPatternsForPrefixes(content, ["CHECK", "JIT"]) -> patterns, in file order.
function extractCheckPatternsForPrefixes(content, prefixes) {
    return extractWithFamilies(content, prefixes.map((n) => family('// ' + n + ':', '// ' + n + '-NOT:')));
}

// std::regex ECMAScript has POSIX classes inside brackets; JS does not (C-locale ASCII ranges).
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

// null: no {{ }} (substring search); 'bad': the regex does not compile (substring fallback).
const regexCache = new Map();
function compiled(pattern) {
    if (regexCache.has(pattern)) return regexCache.get(pattern);
    const s = buildCheckRegexStr(pattern);
    let re;
    if (s === null) re = null;
    else { try { re = new RegExp(posixToJs(s), 'g'); } catch (e) { re = 'bad'; } }
    regexCache.set(pattern, re);
    return re;
}

// findPatternInRange(text, from, to, pattern) -> [begin, end) or null. A regex is searched line
// by line (a match never spans lines; `^` matches only at a line start that is the search start
// or a later line's start; `$` at the end of the line or at `to`; `\b` sees the text before).
function findPatternInRange(text, from, to, pattern) {
    if (to > text.length) to = text.length;
    if (from > to) return null;
    const re = compiled(pattern);
    if (re === null || re === 'bad') {
        const p = text.indexOf(pattern, from);
        if (p < 0 || p + pattern.length > to) return null;
        return [p, p + pattern.length];
    }
    let lineBegin = from;
    while (lineBegin > 0 && text[lineBegin - 1] !== '\n') lineBegin--;
    for (let start = from; start <= to;) {
        const nl = text.indexOf('\n', start);
        const end = Math.min(nl < 0 ? text.length : nl, to);
        // The searched string starts at the line start, so `^` can only match there, i.e. only
        // when start == lineBegin (match_default); otherwise lastIndex > 0 (match_not_bol).
        const s = text.slice(lineBegin, end);
        re.lastIndex = start - lineBegin;
        const m = re.exec(s);
        if (m) {
            const b = lineBegin + m.index;
            return [b, b + m[0].length];
        }
        if (nl < 0 || nl >= to) break;
        start = lineBegin = nl + 1;
    }
    return null;
}

function lineNumberAt(text, pos) {
    let n = 1;
    for (let i = 0; i < pos && i < text.length; i++) if (text[i] === '\n') n++;
    return n;
}

// findGroupInRange: the FIRST base occurrence in [from, to), whose continuations must all hold.
function findGroupInRange(text, from, to, cp) {
    const lineEnd = (pos) => {
        const e = text.indexOf('\n', pos);
        return Math.min(e < 0 ? text.length : e, to);
    };
    const base = findPatternInRange(text, from, to, cp.pattern);
    if (!base) return null;
    let curEnd = base[1];
    for (const c of cp.continuations) {
        let m = null;
        if (c.kind === 'same') {
            m = findPatternInRange(text, curEnd, lineEnd(curEnd), c.pattern);
        } else {
            const nl = text.indexOf('\n', curEnd);
            if (nl >= 0 && nl + 1 < to) m = findPatternInRange(text, nl + 1, lineEnd(nl + 1), c.pattern);
        }
        if (!m) return null;
        curEnd = m[1];
    }
    return [base[0], curEnd];
}

function describeGroup(cp) {
    let d = cp.pattern;
    if (cp.continuations.length) {
        d += ' (with ' + cp.continuations.length + ' CHECK-SAME/CHECK-NEXT continuation(s))';
    }
    return d;
}

// verifyPatternsOrdered(output, patterns) -> '' on success, else the C++ diagnostic.
function verifyPatternsOrdered(output, patterns) {
    for (const cp of patterns) {
        if (cp.negated && findPatternInRange(output, 0, output.length, cp.pattern)) {
            return 'Unexpected pattern (CHECK-NOT): ' + cp.pattern;
        }
    }
    const missing = (cp, from, to, what) => {
        let msg = 'Missing pattern' + what + ': ' + describeGroup(cp);
        const base = findPatternInRange(output, from, to, cp.pattern);
        if (base) {
            msg += ' -- the first match of the base pattern (output line ' + lineNumberAt(output, base[0]) +
                ') fails a CHECK-SAME/CHECK-NEXT continuation';
        } else {
            const any = findGroupInRange(output, 0, output.length, cp);
            if (any) {
                msg += ' -- out of order: it only matches at output line ' + lineNumberAt(output, any[0]) +
                    ', outside the allowed window (output lines ' + lineNumberAt(output, from) + '..' +
                    lineNumberAt(output, to) + ')';
            }
        }
        return msg;
    };

    const labelIdx = [], labelMatch = [];
    let cur = 0;
    for (let i = 0; i < patterns.length; i++) {
        const cp = patterns[i];
        if (cp.negated || cp.kind !== 'label') continue;
        const m = findGroupInRange(output, cur, output.length, cp);
        if (!m) return missing(cp, cur, output.length, ' (CHECK-LABEL)');
        labelIdx.push(i);
        labelMatch.push(m);
        cur = m[1];
    }

    const matchBlock = (first, last, from, to) => {
        let cursor = from;
        for (let i = first; i < last;) {
            const cp = patterns[i];
            if (cp.negated) { i++; continue; }
            if (cp.kind !== 'dag') {
                const m = findGroupInRange(output, cursor, to, cp);
                if (!m) return missing(cp, cursor, to, '');
                cursor = m[1];
                i++;
                continue;
            }
            const taken = [];
            let groupEnd = cursor;
            for (; i < last && (patterns[i].negated || patterns[i].kind === 'dag'); i++) {
                const dag = patterns[i];
                if (dag.negated) continue;
                let s = cursor, m;
                while ((m = findGroupInRange(output, s, to, dag))) {
                    let overlaps = false;
                    for (const t of taken) if (m[0] < t[1] && t[0] < m[1]) overlaps = true;
                    if (!overlaps) break;
                    s = m[0] + 1;
                }
                if (!m) return missing(dag, cursor, to, ' (CHECK-DAG)');
                taken.push(m);
                groupEnd = Math.max(groupEnd, m[1]);
            }
            cursor = groupEnd;
        }
        return '';
    };

    const firstBlockEnd = labelIdx.length ? labelIdx[0] : patterns.length;
    const firstBlockTo = labelMatch.length ? labelMatch[0][0] : output.length;
    let err = matchBlock(0, firstBlockEnd, 0, firstBlockTo);
    if (err) return err;
    for (let k = 0; k < labelIdx.length; k++) {
        const last = k + 1 < labelIdx.length ? labelIdx[k + 1] : patterns.length;
        const to = k + 1 < labelMatch.length ? labelMatch[k + 1][0] : output.length;
        err = matchBlock(labelIdx[k] + 1, last, labelMatch[k][1], to);
        if (err) return err + ' (in the block of CHECK-LABEL: ' + patterns[labelIdx[k]].pattern + ')';
    }
    return '';
}

// checkRunOutput's verdict for one RUN line: '' when the output satisfies the line's prefixes.
// A line without prefixes (the implicit no-RUN-line run) checks nothing; a prefix set with no
// directive in the file is an error, as natively.
function checkRunOutput(run, content, output) {
    if (!run.prefixes.length) return '';
    const patterns = extractCheckPatternsForPrefixes(content, run.prefixes);
    if (!patterns.length) return 'no directive for check prefix(es) of this RUN line';
    return verifyPatternsOrdered(output, patterns);
}

module.exports = {
    extractCheckPatternsForPrefixes, verifyPatternsOrdered, findPatternInRange, findGroupInRange,
    checkRunOutput, describeGroup,
};
