// Some end-to-end tests are Elm programs that need a host at the other end of their ports: one that builds its answers
// straight into the program's heap, or lends the program memory to read in place. These are those hosts.
//
// They are written against the C API alone (`eco/eco_embed.h`), so that the harness that runs a program in the JIT and
// the host that loads one compiled ahead of time run the same code. The second finds the API's functions with `dlsym`,
// which is why each call goes through the macro `ECOH_CALL`.
//
// A delivery is one call of a host with the payload a program sent, on the thread that runs the program. A direct
// builder, used inside a delivery, writes the answer into the program's heap, and its calls may run a garbage
// collection. A cursor (`eco_value`) read from the payload before a collection is stale after it. So a host reads what
// it needs first, pins the values it will put, which gives handles that survive a collection, and gets a fresh cursor
// from the handle just before each put. The environment variable `ECO_TEST_DIRECT_COLLECT` makes the runtime force
// collections during direct builds, so that a test can run these hosts with values moving.
//
// The hosts, by the outgoing port each one listens on. The Elm programs depend on these names and shapes:
//
//   directOut { name : String, data : Bytes, items : List Int }
//     answers on directIn with { name : String, reversed : Bytes, items : List Int, size : Size }. `name` and `items`
//     are the payload's own values, shared. `reversed` is `data` backwards. `size` is a custom type's value: `Empty`
//     for no bytes, `Small n` for n up to 8, and `Large n "large <n>"` above.
//   sealNamed { name : String, data : Bytes }
//     answers on sealedNamed with the same shape, each byte of `data` XORed with 0x5A.
//   sealNamedStale { name : String, data : Bytes }
//     answers on sealedNamedStale as sealNamed does, but breaks the rule on purpose: during the build it goes back to
//     the cursor at `data` that it read before. If a collection has made that cursor stale, the answer's name is
//     "stale" and its data comes from the pin.
//   lendOut op, an Int
//     op 0, 1 and 2 lend a 64 KiB buffer to lendIn, a port of Bytes: 0 with `eco_port_send_buffer`, 1 with a direct
//     builder, 2 with a snapshot builder, whose value is made outside the heap and then sent. Op 3 answers 0 on
//     lendCount, an Int port: it gives the program a direct build, and so a collection when those are forced. Op 4
//     answers on lendCount with the number of lent buffers released so far. Op 5 lends a String of 20000 UTF-16 units,
//     "abcdefghij" repeated, to lendText with a direct builder, and its release is counted too. Any other op is
//     answered as 4 is.
//
// The hosts decide no test's result. A failed call that they check, or lent memory found changed at its release, is
// only reported on stderr.

#ifndef ECO_TEST_SUPPORT_DIRECT_HARNESS_HPP
#define ECO_TEST_SUPPORT_DIRECT_HARNESS_HPP

#include <eco/eco_embed.h>

#include <cstdio>
#include <cstring>
#include <string>

/// Names the C API function `f`, to be called. By default that is the function itself. A file that reaches the API in
/// another way, such as a table of function pointers, defines this macro before it includes this header.
#ifndef ECOH_CALL
#define ECOH_CALL(f) f
#endif

namespace directharness {

/// Returns whether `rc`, the result of a C API call, is 0, which is success. If it is not, prints a line to stderr with
/// `what`, the code and the thread's last error text. Not every failing call records a text, so the one printed may be
/// empty or left from an earlier failure.
inline bool check(int rc, const char* what) {
    if (rc != 0) std::fprintf(stderr, "HOST %s failed (%d): %s\n", what, rc, ECOH_CALL(eco_last_error)());
    return rc == 0;
}

/// Writes the `n` bytes at `in` to `out` in reverse order, and returns `n`. Returns `ECO_FILL_CANCEL`, writing nothing,
/// if they do not fit in `cap`. It is an `eco_bytes_fill_from`, and does not use its last argument.
inline size_t reverseFill(const uint8_t* in, size_t n, uint8_t* out, size_t cap, void*) {
    if (n > cap) return ECO_FILL_CANCEL;
    for (size_t i = 0; i < n; ++i) out[i] = in[n - 1 - i];
    return n;
}

/// Writes the `n` bytes at `in` to `out`, each XORed with 0x5A, and is otherwise as `reverseFill`.
inline size_t sealFill(const uint8_t* in, size_t n, uint8_t* out, size_t cap, void*) {
    if (n > cap) return ECO_FILL_CANCEL;
    for (size_t i = 0; i < n; ++i) out[i] = in[i] ^ 0x5A;
    return n;
}

/// Sets `out` to a fresh cursor at the field `name` of the current delivery's payload, and returns whether it could.
/// `out` is left as it was if not. The cursor is valid until the next collection or the end of the delivery.
inline bool payloadField(const char* name, eco_value* out) {
    eco_value p;
    return ECOH_CALL(eco_callback_payload)(&p) == 0 && ECOH_CALL(eco_value_field)(&p, name, out) == 0;
}

/// Answers `payload`, a record of the shape directOut takes, on the incoming port `inPort`. The answer is the record
/// that the file comment gives for directIn, made by a direct builder.
///
/// Must be called inside the delivery of `payload`. If a field cannot be read or pinned, that is reported and nothing
/// is sent. A failure during the build is reported once, at the send, which then sends nothing.
inline void directBuild(const eco_value* payload, const char* inPort);

/// Answers a payload of directOut on directIn, as `directBuild` does.
inline void onDirectOut(const eco_value* payload, void*) { directBuild(payload, "directIn"); }

inline void directBuild(const eco_value* payload, const char* inPort) {
    // Read and pin while the cursors are fresh. Only the length `n` is used after this, never `bytes`.
    eco_value name, data, items;
    eco_handle hName = 0, hData = 0, hItems = 0;
    if (!check(ECOH_CALL(eco_value_field)(payload, "name", &name), "field name") ||
        !check(ECOH_CALL(eco_value_field)(payload, "data", &data), "field data") ||
        !check(ECOH_CALL(eco_value_field)(payload, "items", &items), "field items") ||
        !check(ECOH_CALL(eco_value_pin)(&name, &hName), "pin name") ||
        !check(ECOH_CALL(eco_value_pin)(&data, &hData), "pin data") ||
        !check(ECOH_CALL(eco_value_pin)(&items, &hItems), "pin items"))
        return;
    const uint8_t* bytes = nullptr;
    size_t n = 0;
    ECOH_CALL(eco_value_bytes)(&data, &bytes, &n);
    // A builder call may collect, so each pinned value gets a fresh cursor just before it is put.
    eco_port* in = ECOH_CALL(eco_port_get)(inPort);
    eco_builder* b = ECOH_CALL(eco_builder_new_direct)(in);
    eco_value v;
    ECOH_CALL(eco_begin_record)(b);
    ECOH_CALL(eco_field)(b, "name");
    ECOH_CALL(eco_handle_value)(hName, &v);
    ECOH_CALL(eco_put_value)(b, &v);
    ECOH_CALL(eco_field)(b, "reversed");
    ECOH_CALL(eco_handle_value)(hData, &v);
    ECOH_CALL(eco_put_bytes_fill_from)(b, &v, n, reverseFill, nullptr);
    ECOH_CALL(eco_field)(b, "items");
    ECOH_CALL(eco_handle_value)(hItems, &v);
    ECOH_CALL(eco_put_value)(b, &v);
    ECOH_CALL(eco_field)(b, "size");
    if (n == 0) {
        ECOH_CALL(eco_put_ctor)(b, "Empty");
    } else if (n <= 8) {
        ECOH_CALL(eco_begin_ctor)(b, "Small");
        ECOH_CALL(eco_put_int)(b, static_cast<int64_t>(n));
        ECOH_CALL(eco_end)(b);
    } else {
        ECOH_CALL(eco_begin_ctor)(b, "Large");
        ECOH_CALL(eco_put_int)(b, static_cast<int64_t>(n));
        const std::string label = "large " + std::to_string(n);
        ECOH_CALL(eco_put_string_utf8)(b, label.data(), label.size());
        ECOH_CALL(eco_end)(b);
    }
    ECOH_CALL(eco_end)(b);
    check(ECOH_CALL(eco_port_send_builder)(in, b), "send directIn");
}

/// Answers `payload`, a `{ name : String, data : Bytes }` record, on the incoming port `inPort`. The answer is a record
/// of the same shape made by a direct builder, with each byte of `data` XORed with 0x5A. The name is sent only up to
/// its first NUL character, and at most 255 bytes of its UTF-8. If that limit cuts a character, the name sent may end
/// in a different one.
///
/// With `readLate` it uses the cursor at `data` again during the build, which is the mistake the file comment
/// describes. If the cursor is stale by then, the name sent is "stale" and the bytes come from the pinned value. If it
/// is not, the name is the payload's and the bytes are read through the old cursor, which fails the build if a
/// collection has come in between.
///
/// Must be called inside the delivery of `payload`. Failures are handled as in `directBuild`.
inline void sealNamed(const eco_value* payload, const char* inPort, bool readLate) {
    eco_value nameV, data;
    if (!check(ECOH_CALL(eco_value_field)(payload, "name", &nameV), "field name") ||
        !check(ECOH_CALL(eco_value_field)(payload, "data", &data), "field data"))
        return;
    char name[256];
    ECOH_CALL(eco_value_string_utf8)(&nameV, name, sizeof name);
    eco_handle hData = 0;
    if (!check(ECOH_CALL(eco_value_pin)(&data, &hData), "pin data")) return;
    const uint8_t* bytes = nullptr;
    size_t n = 0;
    ECOH_CALL(eco_value_bytes)(&data, &bytes, &n);

    eco_port* in = ECOH_CALL(eco_port_get)(inPort);
    eco_builder* b = ECOH_CALL(eco_builder_new_direct)(in);
    ECOH_CALL(eco_begin_record)(b);
    ECOH_CALL(eco_field)(b, "name");
    bool stale = false;
    if (readLate) {
        // `data` was read before the builder calls above. If one of them collected, the cursor is refused as stale,
        // where a pointer kept from `eco_value_bytes` would silently point at memory the object may have left.
        stale = ECOH_CALL(eco_value_status)(&data) == ECO_VALUE_STALE;
        const char* label = stale ? "stale" : name;
        ECOH_CALL(eco_put_string_utf8)(b, label, std::strlen(label));
    } else {
        ECOH_CALL(eco_put_string_utf8)(b, name, std::strlen(name));
    }
    ECOH_CALL(eco_field)(b, "data");
    // The source comes from the pin, except when `readLate` found the old cursor still good.
    eco_value src = data;
    if (!readLate || stale) ECOH_CALL(eco_handle_value)(hData, &src);
    ECOH_CALL(eco_put_bytes_fill_from)(b, &src, n, sealFill, nullptr);
    ECOH_CALL(eco_end)(b);
    check(ECOH_CALL(eco_port_send_builder)(in, b), "send sealed");
}

/// Answers a payload of sealNamed on sealedNamed, as `sealNamed` does without `readLate`.
inline void onSealNamed(const eco_value* payload, void*) { sealNamed(payload, "sealedNamed", false); }
/// Answers a payload of sealNamedStale on sealedNamedStale, as `sealNamed` does with `readLate`.
inline void onSealNamedStale(const eco_value* payload, void*) { sealNamed(payload, "sealedNamedStale", true); }

// ---- lendOut ----

/// The number of bytes in a lent buffer. It is above the size from which the runtime, by default, reads lent memory in
/// place instead of copying it (8 KiB).
constexpr size_t kLendBytes = 64 * 1024;
/// The number of lent buffers and texts released so far in this process.
///
/// It has no lock and is not atomic. The hosts read it on the thread that runs the program, and the releases of what
/// the program lets go of while it runs raise it on that thread too, from its event loop.
inline int g_lendReleases = 0;

/// Returns the byte at index `i` of the buffer lent for `op`. The byte at 0 is `op`, for an `op` from 0 to 255.
inline uint8_t lendByte(size_t i, int op) { return static_cast<uint8_t>(i * 13 + op); }

/// Takes back the buffer `ctx`, made by `lendBuffer`: counts it in `g_lendReleases` and frees it. If its bytes are not
/// the ones `lendBuffer` wrote, it first reports on stderr where they begin to differ. It is an `eco_port_release`.
inline void lendRelease(void* ctx) {
    auto* p = static_cast<uint8_t*>(ctx);
    const int op = p[kLendBytes];
    for (size_t i = 0; i < kLendBytes; ++i) {
        if (p[i] != lendByte(i, op)) {
            std::fprintf(stderr, "HOST lent buffer %d changed at %zu\n", op, i);
            break;
        }
    }
    ++g_lendReleases;
    delete[] p;
}

/// Allocates a buffer of `kLendBytes` bytes filled by `lendByte` for `op`, and returns it.
///
/// One more byte after those holds the low 8 bits of `op`, for `lendRelease`, and is not to be lent. The caller lends
/// the buffer with `lendRelease` as its release and itself as the context, or frees it with `delete[]`.
inline uint8_t* lendBuffer(int op) {
    auto* p = new uint8_t[kLendBytes + 1];
    for (size_t i = 0; i < kLendBytes; ++i) p[i] = lendByte(i, op);
    p[kLendBytes] = static_cast<uint8_t>(op);
    return p;
}

/// The number of UTF-16 code units in the lent text. At two bytes each they too are above the default size from which
/// lent memory is read in place.
constexpr size_t kLendTextUnits = 20000;

/// Takes back the lent text `ctx`, an array of `kLendTextUnits` units from `new[]`: counts it in `g_lendReleases` and
/// frees it. If it is not "abcdefghij" repeated, it first reports on stderr where it begins to differ. It is an
/// `eco_port_release`.
inline void lendTextRelease(void* ctx) {
    auto* t = static_cast<uint16_t*>(ctx);
    for (size_t i = 0; i < kLendTextUnits; ++i) {
        if (t[i] != static_cast<uint16_t>(u'a' + i % 10)) {
            std::fprintf(stderr, "HOST lent text changed at %zu\n", i);
            break;
        }
    }
    ++g_lendReleases;
    delete[] t;
}

/// Sends `n` on the incoming port lendCount with a direct builder. Must be called inside a delivery. A failure is only
/// reported on stderr.
inline void answerCount(int64_t n) {
    eco_port* in = ECOH_CALL(eco_port_get)("lendCount");
    eco_builder* b = ECOH_CALL(eco_builder_new_direct)(in);
    ECOH_CALL(eco_put_int)(b, n);
    check(ECOH_CALL(eco_port_send_builder)(in, b), "send lendCount");
}

/// Carries out the op that a payload of lendOut holds, as the file comment lists them.
///
/// Memory whose lend is refused is freed here, and nothing is sent. Memory whose lend is accepted belongs to the
/// runtime until its release function is called.
inline void onLendOut(const eco_value* payload, void*) {
    const int op = static_cast<int>(ECOH_CALL(eco_value_int)(payload));
    eco_port* in = ECOH_CALL(eco_port_get)("lendIn");
    if (op == 0) {
        uint8_t* p = lendBuffer(op);
        if (!check(ECOH_CALL(eco_port_send_buffer)(in, p, kLendBytes, lendRelease, p), "send_buffer")) delete[] p;
    } else if (op == 1 || op == 2) {
        uint8_t* p = lendBuffer(op);
        eco_builder* b = op == 1 ? ECOH_CALL(eco_builder_new_direct)(in) : ECOH_CALL(eco_builder_for_port)(in);
        if (!check(ECOH_CALL(eco_put_bytes_lent)(b, p, kLendBytes, lendRelease, p), "put_bytes_lent")) {
            delete[] p;   // A refused lend is not released.
            ECOH_CALL(eco_builder_free)(b);
            return;
        }
        if (op == 1) {
            check(ECOH_CALL(eco_port_send_builder)(in, b), "send lent (direct)");
        } else {
            // Sending takes over the reference to the owned value, so there is none to drop.
            eco_owned_value* v = ECOH_CALL(eco_builder_finish)(b);
            check(v ? ECOH_CALL(eco_port_send_value)(in, v) : 1, "send lent (owned)");
        }
    } else if (op == 5) {
        auto* text = new uint16_t[kLendTextUnits];
        for (size_t i = 0; i < kLendTextUnits; ++i) text[i] = static_cast<uint16_t>(u'a' + i % 10);
        eco_port* port = ECOH_CALL(eco_port_get)("lendText");
        eco_builder* b = ECOH_CALL(eco_builder_new_direct)(port);
        if (!check(ECOH_CALL(eco_put_string_utf16_lent)(b, text, kLendTextUnits, lendTextRelease, text),
                   "put_string_utf16_lent")) {
            delete[] text;
            ECOH_CALL(eco_builder_free)(b);
            return;
        }
        check(ECOH_CALL(eco_port_send_builder)(port, b), "send lent text");
    } else if (op == 3) {
        answerCount(0);
    } else {
        answerCount(g_lendReleases);
    }
}

/// Subscribes the hosts to their outgoing ports.
///
/// It may be called before the program has registered its ports, and should be called before the program sends on them:
/// values sent earlier are handed over outside a delivery, where nothing can be pinned and no direct builder works.
/// Call it once, since a second call subscribes every host again and each payload is then answered twice.
inline void install() {
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("lendOut"), onLendOut, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("directOut"), onDirectOut, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("sealNamed"), onSealNamed, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("sealNamedStale"), onSealNamedStale, nullptr, nullptr);
}

}  // namespace directharness

#endif  // ECO_TEST_SUPPORT_DIRECT_HARNESS_HPP
