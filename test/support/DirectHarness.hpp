// The E2E hosts of plans/native-port-values.md step 8, written against the C API only (eco/eco_embed.h), so that
// the JIT harness (ElmE2ETestBase.hpp) and the AOT port host (aot_port_host.cpp, which reaches the API through a
// dlsym table: it defines ECOH_CALL before including this) serve them alike. Each answers an outgoing payload, inside
// the delivery, with a direct build sent back in:
//
//   directOut { name : String, data : Bytes, items : List Int }
//     -> directIn { name : String, reversed : Bytes, items : List Int, size : Size }
//        name and items shared from the payload (pinned, put_value), reversed written by put_bytes_fill_from from the
//        pinned bytes, size a custom value: Empty | Small Int | Large Int String (PortDirectBuildTest)
//   sealNamed { name : String, data : Bytes } -> sealedNamed, the same shape, data XOR 0x5A (Appendix C)
//   sealNamedStale, the same, but reading the payload's data inside the build, after a builder call: when that call
//     collected, the read is ECO_VALUE_STALE, and the host answers with the name "stale" and the data from its pin
//     (PortDirectBuildNamedTest, run with a collection forced in every direct-builder call)
//   lendOut op (an Int), lent Bytes (plans/native-port-values.md step 9, PortBytesLentTest): op 0, 1 and 2 lend a
//     64 KiB buffer to lendIn through eco_port_send_buffer, a direct builder's eco_put_bytes_lent and a snapshot
//     builder's eco_put_bytes_lent sent as an owned value; op 3 answers on lendCount with 0 (its direct build is the
//     collection, under ECO_TEST_DIRECT_COLLECT); op 4 answers on lendCount with the number of lent buffers released
//     so far. Each release checks its buffer is intact and frees it. Op 5 lends a String of 20000 UTF-16 units
//     ("abcdefghij" repeated) to lendText through a direct builder's eco_put_string_utf16_lent; its release counts
//     too.

#ifndef ECO_TEST_SUPPORT_DIRECT_HARNESS_HPP
#define ECO_TEST_SUPPORT_DIRECT_HARNESS_HPP

#include <eco/eco_embed.h>

#include <cstdio>
#include <cstring>
#include <string>

#ifndef ECOH_CALL
#define ECOH_CALL(f) f
#endif

namespace directharness {

// Reports a failed call on stderr; the program's own checks then fail too.
inline bool check(int rc, const char* what) {
    if (rc != 0) std::fprintf(stderr, "HOST %s failed (%d): %s\n", what, rc, ECOH_CALL(eco_last_error)());
    return rc == 0;
}

inline size_t reverseFill(const uint8_t* in, size_t n, uint8_t* out, size_t cap, void*) {
    if (n > cap) return ECO_FILL_CANCEL;
    for (size_t i = 0; i < n; ++i) out[i] = in[n - 1 - i];
    return n;
}

inline size_t sealFill(const uint8_t* in, size_t n, uint8_t* out, size_t cap, void*) {
    if (n > cap) return ECO_FILL_CANCEL;
    for (size_t i = 0; i < n; ++i) out[i] = in[i] ^ 0x5A;
    return n;
}

// The field `name` of the payload, read fresh from the delivery's payload.
inline bool payloadField(const char* name, eco_value* out) {
    eco_value p;
    return ECOH_CALL(eco_callback_payload)(&p) == 0 && ECOH_CALL(eco_value_field)(&p, name, out) == 0;
}

// Answers `payload` (a directOut-shaped record) with a direct build sent to the incoming port `inPort`.
inline void directBuild(const eco_value* payload, const char* inPort);

inline void onDirectOut(const eco_value* payload, void*) { directBuild(payload, "directIn"); }

inline void directBuild(const eco_value* payload, const char* inPort) {
    // 1. Read and pin, while the cursors are fresh.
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
    // 2. Build: every call may collect, so each pinned value is read again just before it is put.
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

// Appendix C, and (`readLate`) its mistake: reading the payload inside the build.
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
        // `data` was read before the builder calls above, any of which may have collected: the epoch check refuses
        // it then, where a raw read would have read a moved object.
        stale = ECOH_CALL(eco_value_status)(&data) == ECO_VALUE_STALE;
        const char* label = stale ? "stale" : name;
        ECOH_CALL(eco_put_string_utf8)(b, label, std::strlen(label));
    } else {
        ECOH_CALL(eco_put_string_utf8)(b, name, std::strlen(name));
    }
    ECOH_CALL(eco_field)(b, "data");
    // The source, fresh at the call: from the pin (or, for the mistake when nothing collected, the old cursor).
    eco_value src = data;
    if (!readLate || stale) ECOH_CALL(eco_handle_value)(hData, &src);
    ECOH_CALL(eco_put_bytes_fill_from)(b, &src, n, sealFill, nullptr);
    ECOH_CALL(eco_end)(b);
    check(ECOH_CALL(eco_port_send_builder)(in, b), "send sealed");
}

inline void onSealNamed(const eco_value* payload, void*) { sealNamed(payload, "sealedNamed", false); }
inline void onSealNamedStale(const eco_value* payload, void*) { sealNamed(payload, "sealedNamedStale", true); }

// ---- lendOut ----

constexpr size_t kLendBytes = 64 * 1024;
inline int g_lendReleases = 0;   // the eco thread only: releases come from its event loop

inline uint8_t lendByte(size_t i, int op) { return static_cast<uint8_t>(i * 13 + op); }

// The release of a lent buffer: checks the bytes the program read are still the ones lent, counts, frees.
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

// A buffer of kLendBytes for `op`, with `op` kept after the bytes for the release.
inline uint8_t* lendBuffer(int op) {
    auto* p = new uint8_t[kLendBytes + 1];
    for (size_t i = 0; i < kLendBytes; ++i) p[i] = lendByte(i, op);
    p[kLendBytes] = static_cast<uint8_t>(op);
    return p;
}

constexpr size_t kLendTextUnits = 20000;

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

inline void answerCount(int64_t n) {
    eco_port* in = ECOH_CALL(eco_port_get)("lendCount");
    eco_builder* b = ECOH_CALL(eco_builder_new_direct)(in);
    ECOH_CALL(eco_put_int)(b, n);
    check(ECOH_CALL(eco_port_send_builder)(in, b), "send lendCount");
}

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
            delete[] p;   // refused: never released
            ECOH_CALL(eco_builder_free)(b);
            return;
        }
        if (op == 1) {
            check(ECOH_CALL(eco_port_send_builder)(in, b), "send lent (direct)");
        } else {
            // Sending consumes the owned value's reference.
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

// Subscribes the hosts; before the program registers its ports is fine.
inline void install() {
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("lendOut"), onLendOut, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("directOut"), onDirectOut, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("sealNamed"), onSealNamed, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("sealNamedStale"), onSealNamedStale, nullptr, nullptr);
}

}  // namespace directharness

#endif  // ECO_TEST_SUPPORT_DIRECT_HARNESS_HPP
