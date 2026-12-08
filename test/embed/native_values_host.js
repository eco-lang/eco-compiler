/* A host for the payload types only native ports carry (plans/native-port-values.md, decision 10), against
 * test/embed/NativeValuesService.elm built as a Node addon. The JS backend rejects these types, so there is no
 * parity run: the expected values are written here.
 *
 *   node test/embed/native_values_host.js <shim.js>
 *
 * Conventions checked, out and in: a Char is a one-code-point string; a custom value is `{ $: "Ctor", a: [...] }`
 * (no `a` for a constructor without arguments), recursive ones included; a Dict is a Map (keys in Dict order); a
 * Set is a Set (an Array is accepted in); a Dynamic is `{ type: "<printed type>", value }`; Bytes anywhere in a
 * payload are a Uint8Array out and a Uint8Array, ArrayBuffer or DataView in. A value of the wrong shape throws at
 * the send with the JS backend's wording.
 */

'use strict';

const path = require('path');
const assert = require('assert');

const SHIM = process.argv[2];
process.exitCode = 1;

const guard = setTimeout(function () {
    console.error('HOST error: timeout');
    process.exit(1);
}, 60000);
guard.unref();

function plain(v) {
    /* Maps, Sets and Uint8Arrays as plain values, for deepStrictEqual and printing. */
    if (v instanceof Map) return { Map: Array.from(v, function (e) { return [plain(e[0]), plain(e[1])]; }) };
    if (v instanceof Set) return { Set: Array.from(v, plain) };
    if (v instanceof Uint8Array) return { Bytes: Array.from(v) };
    if (Array.isArray(v)) return v.map(plain);
    if (v !== null && typeof v === 'object') {
        const o = {};
        for (const k of Object.keys(v)) o[k] = plain(v[k]);
        return o;
    }
    return v;
}

function collector(port) {
    const queue = [];
    let waiter = null;
    port.subscribe(function (v) {
        if (waiter) {
            const w = waiter;
            waiter = null;
            w(v);
        } else {
            queue.push(v);
        }
    });
    return function next() {
        return queue.length > 0 ? Promise.resolve(queue.shift()) : new Promise(function (r) { waiter = r; });
    };
}

async function main() {
    const mod = require(path.resolve(SHIM));
    const root = mod.Elm[Object.keys(mod.Elm)[0]];
    const app = root.init({ flags: null });
    const p = app.ports;
    const next = {};
    for (const t of ['char', 'shape', 'tree', 'dict', 'set', 'dyn', 'frame']) next[t] = collector(p[t + 'Out']);

    /* What the program sent at start. */
    const startUp = {
        char: 'é',
        shape: { $: 'Rect', a: [2, 3] },
        tree: { $: 'Node', a: [{ $: 'Node', a: [{ $: 'Leaf' }, 1, { $: 'Leaf' }] }, 2, { $: 'Leaf' }] },
        dict: { Map: [['a', 1], ['b', 2]] },
        set: { Set: [1, 2, 3] },
        dyn: { type: 'List Int', value: [1, 2, 3] },
        frame: { name: 'f', data: { Bytes: [1, 2, 3] }, parts: [{ Bytes: [] }, { Bytes: [255] }] },
    };
    for (const t of Object.keys(startUp)) {
        const got = plain(await next[t]());
        assert.deepStrictEqual(got, startUp[t], t + ' start-up value');
        console.log('HOST start ' + t + ': ' + JSON.stringify(got));
    }

    /* Round trips: [port, value sent, value expected back (plain)]. */
    const trips = [
        ['char', 'x', 'x'],
        ['char', '🙂', '🙂'],
        ['shape', { $: 'Circle', a: [1.5] }, { $: 'Circle', a: [1.5] }],
        ['shape', { $: 'Empty' }, { $: 'Empty' }],
        ['shape', { $: 'Empty', a: [] }, { $: 'Empty' }],
        ['tree', { $: 'Node', a: [{ $: 'Leaf' }, 7, { $: 'Node', a: [{ $: 'Leaf' }, 8, { $: 'Leaf' }] }] },
         { $: 'Node', a: [{ $: 'Leaf' }, 7, { $: 'Node', a: [{ $: 'Leaf' }, 8, { $: 'Leaf' }] }] }],
        ['dict', new Map([['z', 26], ['a', 1], ['m', 13]]), { Map: [['a', 1], ['m', 13], ['z', 26]] }],
        ['dict', new Map(), { Map: [] }],
        ['set', new Set([5, 3, 5, 1]), { Set: [1, 3, 5] }],
        ['set', [9, 8], { Set: [8, 9] }],
        ['dyn', { type: 'Int', value: 42 }, { type: 'Int', value: 42 }],
        ['dyn', { type: 'List Int', value: [4, 5] }, { type: 'List Int', value: [4, 5] }],
        ['frame', { name: 'g', data: new Uint8Array([9, 8]), parts: [new Uint8Array([1]).buffer] },
         { name: 'g', data: { Bytes: [9, 8] }, parts: [{ Bytes: [1] }] }],
        ['frame', { name: 'h', data: new DataView(new Uint8Array([7, 6, 5]).buffer, 1), parts: [] },
         { name: 'h', data: { Bytes: [6, 5] }, parts: [] }],
    ];
    for (const [t, sent, want] of trips) {
        p[t + 'In'].send(sent);
        const got = plain(await next[t]());
        assert.deepStrictEqual(got, want, t + ' round trip of ' + JSON.stringify(plain(sent)));
        console.log('HOST trip ' + t + ': ' + JSON.stringify(got));
    }

    /* Refusals: each throws at the send, with the JS backend's wording. */
    const bad = [
        ['char', 'ab', 'Expecting a CHAR'],
        ['char', 5, 'Expecting a CHAR'],
        ['shape', { $: 'Triangle' }, 'Expecting a constructor of'],
        ['shape', { $: 'Circle' }, 'an ARRAY of 1 arguments'],
        ['shape', { $: 'Circle', a: ['x'] }, 'Expecting a FLOAT'],
        ['dict', [['a', 1]], 'Expecting a DICT'],
        ['dict', new Map([['a', 'one']]), 'Expecting an INT'],
        ['set', 'abc', 'Expecting a SET'],
        ['dyn', { type: 'Nope.Nope', value: 1 }, 'a type the program has'],
        ['dyn', { type: 'Int', value: 'x' }, 'Expecting an INT'],
        ['frame', { name: 'x', data: [1, 2], parts: [] }, 'Expecting BYTES'],
    ];
    for (const [t, sent, want] of bad) {
        let err = null;
        try {
            p[t + 'In'].send(sent);
        } catch (e) {
            err = e;
        }
        if (!err) throw new Error(t + ' accepted ' + JSON.stringify(plain(sent)));
        const msg = String(err.message);
        if (!msg.startsWith('Trying to send an unexpected type of value through port `' + t + 'In`:') ||
            !msg.includes(want))
            throw new Error(t + ' refusal of ' + JSON.stringify(plain(sent)) + ' said: ' + msg);
        console.log('HOST refused ' + t + ': ' + JSON.stringify(plain(sent)));
    }

    const code = await app.stop();
    if (code !== 0) throw new Error('app.stop() resolved to ' + code);
    clearTimeout(guard);
    console.log('HOST done');
    process.exitCode = 0;
}

main().catch(function (e) {
    console.error('HOST error: ' + (e && e.stack ? e.stack : e));
    process.exit(1);
});
