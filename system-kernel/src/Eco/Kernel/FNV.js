/*

*/

// FNV.hash for the JavaScript backend: FNV-1a over a value's content, in [0, 2^32). Equal values must hash
// alike, so a Dict is hashed by its entries in key order, a SeqDict by its entries in insertion order,
// Bytes by their bytes and a record by its fields in name order, not by their trees' shapes, windows or
// property order. The native kernel (src/eco-system/FNV/FNVExports.cpp) gives other numbers; nothing
// compares the two. Its bounds are the native ones (runtime/src/allocator/ValueHash.cpp): 16 levels of
// nesting, a list's elements one level down, and 256 list elements, Dict and SeqDict entries, array
// elements and fields in all; Strings, Bytes and numbers are read whole, and a Hashed is its stored hash.
//
// isSeqDict and seqDictEntryArray are also what compiler/kernel-overrides/SeqDictEquality.js calls (as
// _Eco_FNV_isSeqDict and _Eco_FNV_seqDictEntryArray) to make elm/core's `==` compare SeqDicts by their
// entries, as eco's native `==` does (plans/js-kernel-overrides.md §5). Keep both names.

var _FNV_prime = 16777619;
var _FNV_offset = 2166136261;
var _FNV_maxDepth = 16;
var _FNV_maxItems = 256;

// The items the running hash may still read. A hash calls no Elm code, so one counter serves.
var _FNV_items = 0;

function _FNV_hash(object) {
    // A Hashed is its stored hash, as natively: Hash.hash (Hash.hashed x) == Hash.hash x.
    if (_FNV_isHashed(object)) return object.a;
    _FNV_items = _FNV_maxItems;
    return _FNV_hashHelp(_FNV_offset, object, 0) >>> 0;
}

// eco/system's Hash.Hashed (HEAP_089 natively): a value with its hash, built only here. Its `$` is a string
// in both build modes (it is not compiled from a constructor), which no compiled value has in an --optimize
// build and no constructor is named in a development build (`_elm_builtin` names are reserved), and which
// elm/core's production `==` does not mistake for a Dict (it tests `x.$ < 0`). `==` compares `$`, then the
// hash `a`, then the value `b`; compiler/kernel-overrides/HashedDebug.js prints it as its value.
function _FNV_hashed(value) {
    return { $: 'Hashed_elm_builtin', a: _FNV_hash(value), b: value };
}

function _FNV_value(hashed) {
    return hashed.b;
}

function _FNV_isHashed(value) {
    return typeof value === 'object' && value !== null && value.$ === 'Hashed_elm_builtin';
}

function _FNV_mix(h, x) {
    return Math.imul(h ^ x, _FNV_prime);
}

function _FNV_hashHelp(h, value, depth) {
    switch (typeof value) {
    case 'string':
        h = _FNV_mix(h, 4);
        for (var i = 0, len = value.length; i < len; i++) {
            h = _FNV_mix(h, value.charCodeAt(i));
        }
        return h;
    case 'number':
        // Only the integer part counts (1.5 collides with 1, which `==` sorts out), so -0 and 0 agree.
        return _FNV_mix(_FNV_mix(h, value | 0), (value / 4294967296) | 0);
    case 'boolean':
        return _FNV_mix(h, value ? 2 : 3);
    case 'object':
        if (value === null) return h;
        if (value instanceof String) return _FNV_hashHelp(h, value.valueOf(), depth);
        // A Hashed contributes its stored hash; its value is not walked (as natively, marker 18).
        if (value.$ === 'Hashed_elm_builtin') return _FNV_mix(_FNV_mix(h, 18), value.a);
        // Bytes (a DataView, maybe a window on a larger buffer) by content, as natively (marker 17).
        if (value instanceof DataView) return _FNV_hashBytes(_FNV_mix(h, 17), value);
        if (depth >= _FNV_maxDepth || _FNV_items <= 0) return h;
        if (value.$ === 'RBNode_elm_builtin' || value.$ === -1) {
            return _FNV_hashDict(_FNV_mix(h, 5), value, depth);
        }
        if (_FNV_isSeqDict(value)) {
            var array = value.b.__$array;
            return _FNV_hashSeqDictLeaf(_FNV_hashSeqDictTree(_FNV_mix(h, 6), array.c, depth), array.d, depth);
        }
        if (_FNV_isCons(value)) return _FNV_hashList(_FNV_mix(h, 8), value, depth);
        if (Array.isArray(value)) {
            h = _FNV_mix(h, 12);
            for (var j = 0; j < value.length && _FNV_items > 0; j++) {
                _FNV_items--;
                h = _FNV_hashHelp(h, value[j], depth + 1);
            }
            return h;
        }
        if (value.$ === undefined) return _FNV_hashRecord(_FNV_mix(h, 11), value, depth);
        // A custom type's value: its constructor, then its fields a, b, c, ... in order.
        h = _FNV_hashHelp(_FNV_mix(h, 10), value.$, depth);
        for (var key in value) {
            if (key === '$') continue;
            if (_FNV_items <= 0) break;
            _FNV_items--;
            h = _FNV_hashHelp(h, value[key], depth + 1);
        }
        return h;
    default:
        return h;
    }
}

function _FNV_hashBytes(h, bytes) {
    var n = bytes.byteLength;
    h = _FNV_mix(h, n);
    for (var i = 0; i < n; i++) {
        h = _FNV_mix(h, bytes.getUint8(i));
    }
    return h;
}

// Whether `value`, an object, is a list cell: '::' in a development build, tag 1 with fields a and b in an
// --optimize build, where a constructor of another type can look the same and is walked as a list too,
// which is as good: equal values look alike.
function _FNV_isCons(value) {
    return value.$ === '::' || (value.$ === 1 && value.b !== undefined && value.c === undefined);
}

// Hashes the elements of the list starting at the cell `node`, each one level down and one item, without
// recursing down the spine, then whatever ends it ([] or, for a look-alike, its last field).
function _FNV_hashList(h, node, depth) {
    while (_FNV_isCons(node) && _FNV_items > 0) {
        _FNV_items--;
        h = _FNV_hashHelp(h, node.a, depth + 1);
        node = node.b;
    }
    if (!_FNV_isCons(node)) h = _FNV_hashHelp(h, node, depth + 1);
    return _FNV_mix(h, 9);
}

// Hashes the fields of a record (an object without `$`) in name order: records built by the compiler
// list their fields in that order, but kernel code builds some in another (elm/http's Metadata), and
// `==` ignores the order. JSON objects come here too.
function _FNV_hashRecord(h, record, depth) {
    var keys = Object.keys(record).sort();
    for (var i = 0; i < keys.length && _FNV_items > 0; i++) {
        _FNV_items--;
        h = _FNV_hashHelp(h, record[keys[i]], depth + 1);
    }
    return h;
}

// Hashes the entries of the Dict tree `node` in key order, one item each. A node's fields are color, key,
// value, left and right, a to e.
function _FNV_hashDict(h, node, depth) {
    while (_FNV_items > 0 && (node.$ === 'RBNode_elm_builtin' || node.$ === -1)) {
        h = _FNV_hashDict(h, node.d, depth);
        if (_FNV_items <= 0) return h;
        _FNV_items--;
        h = _FNV_hashHelp(h, node.b, depth + 1);
        h = _FNV_hashHelp(h, node.c, depth + 1);
        node = node.e;
    }
    return h;
}

// Hash the entries of a SeqDict's order Array in insertion order, one item each, as
// _FNV_seqDictEntryArray lists them (its tree, then its tail; see there).
function _FNV_hashSeqDictTree(h, tree, depth) {
    for (var i = 0; i < tree.length && _FNV_items > 0; i++) {
        var node = tree[i];
        h = node.$ === 'SubTree' || node.$ === 0
            ? _FNV_hashSeqDictTree(h, node.a, depth)
            : _FNV_hashSeqDictLeaf(h, node.a, depth);
    }
    return h;
}

function _FNV_hashSeqDictLeaf(h, leaf, depth) {
    for (var i = 0; i < leaf.length && _FNV_items > 0; i++) {
        var slot = leaf[i];
        if (slot.a !== undefined) {
            _FNV_items--;
            h = _FNV_hashHelp(h, slot.a.c, depth + 1);
            h = _FNV_hashHelp(h, slot.a.d, depth + 1);
        }
    }
    return h;
}

// Whether `value`, an object, is a SeqDict: its one constructor is `SeqDict_elm_builtin` in a development
// build and the reserved tag -3 in an --optimize build (ctorToInt in Compiler/GenerateJs/Expression.elm),
// as Dict's nodes are 'RBNode_elm_builtin' or -1. No other value has either.
function _FNV_isSeqDict(value) {
    return value.$ === 'SeqDict_elm_builtin' || value.$ === -3;
}

// The Entry objects of the SeqDict `seqDict` in insertion order, as a JS array: a walk of the order
// Array's tree (field c: a JS array of SubTree and Leaf nodes, `$` 'SubTree'/0 and 'Leaf'/1, each
// holding a JS array) and its tail (field d), skipping the Nothings (no field a). What
// compiler/kernel-overrides/SeqDictEquality.js compares, as _Eco_FNV_seqDictEntryArray; keep the name.
function _FNV_seqDictEntryArray(seqDict) {
    var out = [];
    var array = seqDict.b.__$array;
    _FNV_collectTree(array.c, out);
    _FNV_collectLeaf(array.d, out);
    return out;
}

function _FNV_collectTree(tree, out) {
    for (var i = 0; i < tree.length; i++) {
        var node = tree[i];
        if (node.$ === 'SubTree' || node.$ === 0) {
            _FNV_collectTree(node.a, out);
        } else {
            _FNV_collectLeaf(node.a, out);
        }
    }
}

function _FNV_collectLeaf(leaf, out) {
    for (var i = 0; i < leaf.length; i++) {
        var slot = leaf[i];
        if (slot.a !== undefined) {
            out.push(slot.a);
        }
    }
}
