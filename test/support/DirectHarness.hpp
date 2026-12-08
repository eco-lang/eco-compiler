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

// Subscribes the three hosts; before the program registers its ports is fine.
inline void install() {
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("directOut"), onDirectOut, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("sealNamed"), onSealNamed, nullptr, nullptr);
    ECOH_CALL(eco_port_subscribe_value)(ECOH_CALL(eco_port_get)("sealNamedStale"), onSealNamedStale, nullptr, nullptr);
}

}  // namespace directharness

#endif  // ECO_TEST_SUPPORT_DIRECT_HARNESS_HPP
