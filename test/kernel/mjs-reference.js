#!/usr/bin/env node
// mjs-reference.js - the expected results of test/kernel/MJSKernelTest.cpp, computed by
// elm-explorations/linear-algebra 1.0.3's own src/Elm/Kernel/MJS.js on node.
//
// Usage: node test/kernel/mjs-reference.js [<path to MJS.js>]
//   (default: ~/.eco/*/packages/elm-explorations/linear-algebra/1.0.3/src/Elm/Kernel/MJS.js)
//
// Prints one C++ initializer line per case, `{"<case>", {<result bits>}},`, each double as the hex of
// its IEEE-754 bits, in the order MJSKernelTest.cpp reads the result (a vector or matrix in storage
// order, a record in slot order: field names sorted, so Vec4 is w, x, y, z and Mat4 m11, m12, ..., m44;
// `Nothing` is an empty list). The inputs below are the test's inputs; keep the two in step.
'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');

function findMjs() {
    if (process.argv[2]) return process.argv[2];
    const root = path.join(os.homedir(), '.eco');
    for (const ver of fs.readdirSync(root).sort().reverse()) {
        const p = path.join(root, ver, 'packages/elm-explorations/linear-algebra/1.0.3/src/Elm/Kernel/MJS.js');
        if (fs.existsSync(p)) return p;
    }
    throw new Error('MJS.js not found; pass its path');
}

// The kernel file as elm make links it: `__$x` record fields become `x`, `__Maybe_Just` / `__Maybe_Nothing`
// the Maybe constructors; F2..F6 curry as in elm/core.
function loadMjs(file) {
    let src = fs.readFileSync(file, 'utf8');
    src = src.replace(/__\$/g, '').replace(/__Maybe_Nothing/g, 'Nothing').replace(/__Maybe_Just/g, 'Just');
    const prelude = `
        var Nothing = { $: 'Nothing' };
        function Just(a) { return { $: 'Just', a: a }; }
        function F(n, f) { f.a = n; return f; }
        var F2 = function (f) { return F(2, f); }, F3 = F2, F4 = F2, F6 = F2;
    `;
    const names = [...src.matchAll(/^(?:var|function) (_MJS_[A-Za-z0-9]+)/gm)].map((m) => m[1]);
    // eslint-disable-next-line no-new-func
    return new Function(prelude + src + '\nreturn {' + names.map((n) => `${n.slice(5)}: ${n}`).join(',') + '};')();
}

const MJS = loadMjs(findMjs());

const f64 = new Float64Array(1);
const u64 = new BigUint64Array(f64.buffer);
function bits(x) {
    f64[0] = x;
    return '0x' + u64[0].toString(16).padStart(16, '0') + 'ULL';
}

// Every kernel takes its arguments one at a time (F2..F6 here only mark the arity).
const call = (name, ...args) => MJS[name](...args);
const vec = (xs) => new Float64Array(xs);

// ---- The test's inputs (MJSKernelTest.cpp `Inputs`)
const A2 = vec([1.5, -2.25]), B2 = vec([0.1, 0.7]);
const A3 = vec([1.5, -2.25, 3.125]), B3 = vec([0.1, 0.7, -0.3]), C3 = vec([0.2, 1, 0.1]);
const A4 = vec([1.5, -2.25, 3.125, 0.2]), B4 = vec([0.1, 0.7, -0.3, 1.1]);
const M = vec([2, 0.3, -1.1, 0.05, 0.7, 1.9, 0.4, -0.2, -0.6, 0.25, 2.3, 0.15, 1.2, -3.4, 0.8, 1]);
const N = vec([0.9, -0.1, 0.33, 0, 0.2, 1.1, -0.7, 0, 0.45, 0.6, 1.3, 0, -2.5, 0.75, 3.1, 1]);
const SINGULAR = vec([1, 2, 3, 4, 2, 4, 6, 8, 0.5, 0.25, 0.125, 1, 3, 1, 4, 1]);
const NEG_ZERO_DET = vec([-1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
const k = 0.3, x = 0.7, y = -1.3, z = 2.9, w = 0.11;
const FR = [-1.1, 1.3, -0.7, 0.9, 0.5, 100.25];
const REC2 = { x: 0.1, y: -0.2 };
const REC3 = { x: 0.1, y: -0.2, z: 0.3 };
const REC4 = { w: 0.4, x: 0.1, y: -0.2, z: 0.3 };
// Mat4 record: field m<r><c> holds 10*r + c + 0.5 (slot 4*(r-1)+(c-1) in sorted order).
const REC16 = {};
for (let r = 1; r <= 4; r++) for (let c = 1; c <= 4; c++) REC16[`m${r}${c}`] = 10 * r + c + 0.5;

// ---- Results
function flat(v) {
    if (typeof v === 'number') return [v];
    if (v && v.$ === 'Nothing') return [];
    if (v && v.$ === 'Just') return flat(v.a);
    if (v instanceof Float64Array) return Array.from(v);
    return Object.keys(v).sort().map((key) => v[key]); // a record, in slot order
}

const cases = [
    ['v2', call('v2', x, y)],
    ['v2getX', call('v2getX', A2)],
    ['v2getY', call('v2getY', A2)],
    ['v2setX', call('v2setX', x, A2)],
    ['v2setY', call('v2setY', y, A2)],
    ['v2toRecord', call('v2toRecord', A2)],
    ['v2fromRecord', call('v2fromRecord', REC2)],
    ['v2add', call('v2add', A2, B2)],
    ['v2sub', call('v2sub', A2, B2)],
    ['v2negate', call('v2negate', A2)],
    ['v2direction', call('v2direction', A2, B2)],
    ['v2length', call('v2length', A2)],
    ['v2lengthSquared', call('v2lengthSquared', A2)],
    ['v2distance', call('v2distance', A2, B2)],
    ['v2distanceSquared', call('v2distanceSquared', A2, B2)],
    ['v2normalize', call('v2normalize', A2)],
    ['v2scale', call('v2scale', k, A2)],
    ['v2dot', call('v2dot', A2, B2)],

    ['v3', call('v3', x, y, z)],
    ['v3getX', call('v3getX', A3)],
    ['v3getY', call('v3getY', A3)],
    ['v3getZ', call('v3getZ', A3)],
    ['v3setX', call('v3setX', x, A3)],
    ['v3setY', call('v3setY', y, A3)],
    ['v3setZ', call('v3setZ', z, A3)],
    ['v3toRecord', call('v3toRecord', A3)],
    ['v3fromRecord', call('v3fromRecord', REC3)],
    ['v3add', call('v3add', A3, B3)],
    ['v3sub', call('v3sub', A3, B3)],
    ['v3negate', call('v3negate', A3)],
    ['v3direction', call('v3direction', A3, B3)],
    ['v3length', call('v3length', A3)],
    ['v3lengthSquared', call('v3lengthSquared', A3)],
    ['v3distance', call('v3distance', A3, B3)],
    ['v3distanceSquared', call('v3distanceSquared', A3, B3)],
    ['v3normalize', call('v3normalize', A3)],
    ['v3scale', call('v3scale', k, A3)],
    ['v3dot', call('v3dot', A3, B3)],
    ['v3cross', call('v3cross', A3, B3)],
    ['v3mul4x4', call('v3mul4x4', M, A3)],

    ['v4', call('v4', x, y, z, w)],
    ['v4getX', call('v4getX', A4)],
    ['v4getY', call('v4getY', A4)],
    ['v4getZ', call('v4getZ', A4)],
    ['v4getW', call('v4getW', A4)],
    ['v4setX', call('v4setX', x, A4)],
    ['v4setY', call('v4setY', y, A4)],
    ['v4setZ', call('v4setZ', z, A4)],
    ['v4setW', call('v4setW', w, A4)],
    ['v4toRecord', call('v4toRecord', A4)],
    ['v4fromRecord', call('v4fromRecord', REC4)],
    ['v4add', call('v4add', A4, B4)],
    ['v4sub', call('v4sub', A4, B4)],
    ['v4negate', call('v4negate', A4)],
    ['v4direction', call('v4direction', A4, B4)],
    ['v4length', call('v4length', A4)],
    ['v4lengthSquared', call('v4lengthSquared', A4)],
    ['v4distance', call('v4distance', A4, B4)],
    ['v4distanceSquared', call('v4distanceSquared', A4, B4)],
    ['v4normalize', call('v4normalize', A4)],
    ['v4scale', call('v4scale', k, A4)],
    ['v4dot', call('v4dot', A4, B4)],

    ['m4x4identity', MJS.m4x4identity],
    ['m4x4fromRecord', call('m4x4fromRecord', REC16)],
    ['m4x4toRecord', call('m4x4toRecord', M)],
    ['m4x4inverse', call('m4x4inverse', M)],
    ['m4x4inverseSingular', call('m4x4inverse', SINGULAR)],
    ['m4x4inverseNegZeroDet', call('m4x4inverse', NEG_ZERO_DET)],
    ['m4x4inverseOrthonormal', call('m4x4inverseOrthonormal', M)],
    ['m4x4makeFrustum', call('m4x4makeFrustum', ...FR)],
    ['m4x4makePerspective', call('m4x4makePerspective', 45, 1.333, 0.1, 100)],
    ['m4x4makeOrtho', call('m4x4makeOrtho', ...FR)],
    ['m4x4makeOrtho2D', call('m4x4makeOrtho2D', FR[0], FR[1], FR[2], FR[3])],
    ['m4x4mul', call('m4x4mul', M, N)],
    ['m4x4mulAffine', call('m4x4mulAffine', M, N)],
    ['m4x4makeRotate', call('m4x4makeRotate', 0.7, A3)],
    ['m4x4rotate', call('m4x4rotate', 0.7, A3, M)],
    ['m4x4makeScale3', call('m4x4makeScale3', x, y, z)],
    ['m4x4makeScale', call('m4x4makeScale', A3)],
    ['m4x4scale3', call('m4x4scale3', x, y, z, M)],
    ['m4x4scale', call('m4x4scale', A3, M)],
    ['m4x4makeTranslate3', call('m4x4makeTranslate3', x, y, z)],
    ['m4x4makeTranslate', call('m4x4makeTranslate', A3)],
    ['m4x4translate3', call('m4x4translate3', x, y, z, M)],
    ['m4x4translate', call('m4x4translate', A3, M)],
    ['m4x4makeLookAt', call('m4x4makeLookAt', A3, B3, C3)],
    ['m4x4transpose', call('m4x4transpose', M)],
    ['m4x4makeBasis', call('m4x4makeBasis', A3, B3, C3)],
];

for (const [name, result] of cases) {
    console.log(`    {"${name}", {${flat(result).map(bits).join(', ')}}},`);
}
