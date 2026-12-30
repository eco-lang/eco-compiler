/*
*/

// Hash — native string hashing.
//
// The JS twin of eco-kernel/Hash.cpp, used by the JS bootstrap stages. The mix must
// match the C++ and the pure-Elm twins exactly, so all three agree bit for
// bit: base 2^26 keeps every intermediate inside the exact-integer range of a
// JS double (h < 2^26, so h * 33 < 2^31).

var _Hash_stringWithSeed = F2(function(seed, str) {
    // Reduced like Elm's `modBy`: JS `%` keeps the sign of a negative seed.
    var h = ((seed % 67108864) + 67108864) % 67108864;
    for (var i = 0; i < str.length; i++) {
        h = (h * 33 + (str.charCodeAt(i) % 67108864) + 7) % 67108864;
    }
    return h;
});

// The wide variant. JS has no 64-bit integers, so this is NOT the same value
// the native kernel computes -- deliberately. Nothing compares hashes across
// builds: `Data.HashMap` never serializes, and a hash only chooses a bucket.
// 2^31 keeps every intermediate exact in a double.
var _Hash_string64 = F2(function(seed, str) {
    var h = (seed ^ 2166136261) % 2147483648;
    for (var i = 0; i < str.length; i++) {
        h = (h ^ str.charCodeAt(i)) % 2147483648;
        h = (h * 16777619) % 2147483648;
    }
    return h;
});

// The 128-bit content hash of a Bytes value (a DataView), as 32 lowercase hex
// digits: MurmurHash3_x86_128 with seed 0, lanes h1..h4 each as 8 digits. Only
// 32-bit arithmetic (Math.imul, >>> 0), so it is the same value the native
// kernel computes (Hash.cpp bytes128Hex), digit for digit.
function _Hash_rotl(x, r) {
    return ((x << r) | (x >>> (32 - r))) >>> 0;
}

function _Hash_fmix(h) {
    h ^= h >>> 16;
    h = Math.imul(h, 0x85ebca6b);
    h ^= h >>> 13;
    h = Math.imul(h, 0xc2b2ae35);
    h ^= h >>> 16;
    return h >>> 0;
}

var _Hash_bytes128 = function(bytes) {
    var c1 = 0x239b961b, c2 = 0xab0e9789, c3 = 0x38b34ae5, c4 = 0xa1e38b93;
    var h1 = 0, h2 = 0, h3 = 0, h4 = 0;
    var len = bytes.byteLength;
    var nblocks = Math.floor(len / 16);
    for (var i = 0; i < nblocks; i++) {
        var o = i * 16;
        var k1 = bytes.getUint32(o, true), k2 = bytes.getUint32(o + 4, true);
        var k3 = bytes.getUint32(o + 8, true), k4 = bytes.getUint32(o + 12, true);
        k1 = Math.imul(k1, c1); k1 = _Hash_rotl(k1, 15); k1 = Math.imul(k1, c2); h1 = (h1 ^ k1) >>> 0;
        h1 = _Hash_rotl(h1, 19); h1 = (h1 + h2) >>> 0; h1 = (Math.imul(h1, 5) + 0x561ccd1b) >>> 0;
        k2 = Math.imul(k2, c2); k2 = _Hash_rotl(k2, 16); k2 = Math.imul(k2, c3); h2 = (h2 ^ k2) >>> 0;
        h2 = _Hash_rotl(h2, 17); h2 = (h2 + h3) >>> 0; h2 = (Math.imul(h2, 5) + 0x0bcaa747) >>> 0;
        k3 = Math.imul(k3, c3); k3 = _Hash_rotl(k3, 17); k3 = Math.imul(k3, c4); h3 = (h3 ^ k3) >>> 0;
        h3 = _Hash_rotl(h3, 15); h3 = (h3 + h4) >>> 0; h3 = (Math.imul(h3, 5) + 0x96cd1c35) >>> 0;
        k4 = Math.imul(k4, c4); k4 = _Hash_rotl(k4, 18); k4 = Math.imul(k4, c1); h4 = (h4 ^ k4) >>> 0;
        h4 = _Hash_rotl(h4, 13); h4 = (h4 + h1) >>> 0; h4 = (Math.imul(h4, 5) + 0x32ac3b17) >>> 0;
    }
    var t = nblocks * 16;
    var rest = len & 15;
    var tk1 = 0, tk2 = 0, tk3 = 0, tk4 = 0;
    function at(j) { return bytes.getUint8(t + j); }
    if (rest >= 13) {
        if (rest >= 15) { tk4 ^= at(14) << 16; }
        if (rest >= 14) { tk4 ^= at(13) << 8; }
        tk4 ^= at(12);
        tk4 = Math.imul(tk4, c4); tk4 = _Hash_rotl(tk4 >>> 0, 18); tk4 = Math.imul(tk4, c1); h4 = (h4 ^ tk4) >>> 0;
    }
    if (rest >= 9) {
        if (rest >= 12) { tk3 ^= at(11) << 24; }
        if (rest >= 11) { tk3 ^= at(10) << 16; }
        if (rest >= 10) { tk3 ^= at(9) << 8; }
        tk3 ^= at(8);
        tk3 = Math.imul(tk3, c3); tk3 = _Hash_rotl(tk3 >>> 0, 17); tk3 = Math.imul(tk3, c4); h3 = (h3 ^ tk3) >>> 0;
    }
    if (rest >= 5) {
        if (rest >= 8) { tk2 ^= at(7) << 24; }
        if (rest >= 7) { tk2 ^= at(6) << 16; }
        if (rest >= 6) { tk2 ^= at(5) << 8; }
        tk2 ^= at(4);
        tk2 = Math.imul(tk2, c2); tk2 = _Hash_rotl(tk2 >>> 0, 16); tk2 = Math.imul(tk2, c3); h2 = (h2 ^ tk2) >>> 0;
    }
    if (rest >= 1) {
        if (rest >= 4) { tk1 ^= at(3) << 24; }
        if (rest >= 3) { tk1 ^= at(2) << 16; }
        if (rest >= 2) { tk1 ^= at(1) << 8; }
        tk1 ^= at(0);
        tk1 = Math.imul(tk1, c1); tk1 = _Hash_rotl(tk1 >>> 0, 15); tk1 = Math.imul(tk1, c2); h1 = (h1 ^ tk1) >>> 0;
    }
    h1 = (h1 ^ len) >>> 0; h2 = (h2 ^ len) >>> 0; h3 = (h3 ^ len) >>> 0; h4 = (h4 ^ len) >>> 0;
    h1 = (h1 + h2) >>> 0; h1 = (h1 + h3) >>> 0; h1 = (h1 + h4) >>> 0;
    h2 = (h2 + h1) >>> 0; h3 = (h3 + h1) >>> 0; h4 = (h4 + h1) >>> 0;
    h1 = _Hash_fmix(h1); h2 = _Hash_fmix(h2); h3 = _Hash_fmix(h3); h4 = _Hash_fmix(h4);
    h1 = (h1 + h2) >>> 0; h1 = (h1 + h3) >>> 0; h1 = (h1 + h4) >>> 0;
    h2 = (h2 + h1) >>> 0; h3 = (h3 + h1) >>> 0; h4 = (h4 + h1) >>> 0;
    function hex(x) { var s = x.toString(16); return "00000000".slice(s.length) + s; }
    return hex(h1) + hex(h2) + hex(h3) + hex(h4);
};

// The JS host has no executable to hash: the empty build id, which turns the
// fragment cache off (plans/incremental-front-end-04-mlir-fragment-cache.md).
var _Hash_executableHash = "";
