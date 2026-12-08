//===- eco_node_addon.cpp - N-API glue for .node output --------------------===//
//
// A program compiled by Eco can be built as a Node.js native addon, a `.node` file, and this file is what lets
// JavaScript load and drive it with the same calls it would use on the program compiled to JavaScript:
//
//     const { Elm } = require("./main.node");
//     const app = Elm.Main.init({ flags: null });
//     app.ports.logPort.subscribe(msg => console.log(msg));
//     app.ports.onP2PSend.send({ subjectId: 1, messageId: 2 });
//     await app.stop();   // stops the program; resolves to its exit code once it has finished
//
// It is written against Node's C API, N-API, and against the embedding interface in `eco_embed.h`. The program
// runs on its own eco thread, as `eco_app_start` describes; JavaScript runs on Node's main thread. Values cross
// between the two with no JSON text (plans/native-port-values.md): flags and incoming values are converted on the
// main thread from JavaScript values into builder calls, typed by the program's own types; each payload an outgoing
// port sends is kept as an owned value on the eco thread and converted to a JavaScript value on the main thread.
// Bytes, anywhere in a payload, are a `Uint8Array` out (over the owned value's memory) and a `Uint8Array`,
// `ArrayBuffer` or `DataView` in.
//
// The eco thread may not call JavaScript, so it hands work to the main thread through N-API thread-safe
// functions (TSFNs): a TSFN wraps a function to be run on the main thread and lets any thread queue a call to
// it. A TSFN is either referenced, in which case it keeps Node's event loop from exiting, or unreferenced, in
// which case it does not. Most of this file is about which TSFNs are referenced, and when:
//
// - Each outgoing-port subscription has its own TSFN, unreferenced, so a subscription alone does not keep the
//   process running.
// - One keepalive TSFN, `g_keepalive`, is referenced from its creation and while the program reports itself
//   busy through the idle hook (`eco_set_idle_hook`), and from each port send until the next idle report; an
//   idle report unreferences it, unless a payload queued for a subscriber has not been delivered yet. Once
//   `app.stop()` has been called it is never referenced again, and it is unreferenced when the stop completes;
//   a failed start releases it.
//
//===----------------------------------------------------------------------===//

#define NAPI_VERSION 8
#include <node_api.h>

#include <eco/eco_embed.h>

#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Event-loop liveness
//
// The eco thread reports busy and idle through `ecoActivity`, which records the state in `g_ecoBusy` and queues a
// call to `keepaliveTrampoline`; that call, on the main thread, references or unreferences `g_keepalive` to match
// the state it reads then. `portSend` also references it directly, so that the loop is held from the moment a
// value is sent rather than from the moment the eco thread picks it up.
//
// An idle report must not unreference the keepalive while the program still has something on its way to
// JavaScript, or Node exits with it undelivered, where the JS backend would have called the subscriber at once.
// Two cases (found 2026-11-06 by test/embed/embed_host.js, whose hosts do not pin the loop themselves):
//
// - A payload the program sends a subscriber is queued on the subscription's TSFN, which is unreferenced, and
//   the program then reports itself idle; the two calls reach the main thread in either order.
//   `g_pendingDeliveries` counts the queued payloads.
// - An idle report the eco thread made just before a `send` can reach the main thread after it, and would undo
//   the send's reference. `eco_app_is_busy` reads the program's busy holds as they are now, and a send's hold
//   is taken before the send returns.
//
// `settleKeepalive` holds the loop while the last report was busy, the program has busy holds, or a payload is
// queued.

// The keepalive TSFN, set by `elmInit` and released by `ecoEnvCleanup`; null until `elmInit` creates it.
napi_threadsafe_function g_keepalive = nullptr;
// Whether the program last reported itself busy; true until the first report. Written on the eco thread, read
// on the main thread.
std::atomic<bool> g_ecoBusy{true};
// Whether `app.stop()` has been called. Used on the main thread only. Once set, nothing references
// `g_keepalive` again, so a stopped program never holds Node's event loop.
bool g_stopped = false;
// Whether `elmInit` has started the program.
bool g_inited = false;
// The payloads queued on a subscription TSFN and not yet delivered: incremented on the queuing thread, before
// the call is queued, and decremented on the main thread once the call has run.
std::atomic<int> g_pendingDeliveries{0};

// References `g_keepalive` if the app has not been stopped and the program last reported itself busy, has busy
// holds now or has a payload still to be delivered, and unreferences it otherwise. Main thread only; does
// nothing before `elmInit` creates it.
void settleKeepalive(napi_env env) {
    if (env == nullptr || g_keepalive == nullptr) return;
    const bool busy = g_ecoBusy.load() || g_pendingDeliveries.load() > 0 || (g_inited && eco_app_is_busy());
    if (busy && !g_stopped)
        napi_ref_threadsafe_function(env, g_keepalive);
    else
        napi_unref_threadsafe_function(env, g_keepalive);
}

/**
 * Marks one queued payload delivered when it goes out of scope, in a subscription TSFN's call, and settles the
 * keepalive once none is left.
 */
struct DeliveryDone {
    napi_env env;
    ~DeliveryDone() {
        if (g_pendingDeliveries.fetch_sub(1) == 1) settleKeepalive(env);
    }
};

// Queues `payload` on the subscription TSFN `tsfn`, counting it in `g_pendingDeliveries`; returns whether it
// was queued.
bool queueDelivery(napi_threadsafe_function tsfn, void* payload) {
    g_pendingDeliveries.fetch_add(1);
    if (napi_call_threadsafe_function(tsfn, payload, napi_tsfn_blocking) == napi_ok) return true;
    g_pendingDeliveries.fetch_sub(1);
    return false;
}

// Tries to throw a JavaScript `Error` carrying N-API's last error message for `env`. If a JavaScript exception is
// already pending, that exception is what propagates.
void throwLastNapiError(napi_env env) {
    const napi_extended_error_info* info = nullptr;
    napi_get_last_error_info(env, &info);
    napi_throw_error(env, nullptr,
                     info && info->error_message ? info->error_message
                                                 : "eco: N-API call failed");
}

// Evaluates the N-API call `call` and, if it does not return `napi_ok`, tries to throw a JavaScript `Error`
// carrying N-API's last error message for `env` and returns `ret` from the enclosing function. If a JavaScript
// exception is already pending, as when a called JavaScript function threw, that exception is what propagates.
//
// It is a macro because it returns from its caller. It expands to a statement and evaluates `env` more than
// once.

#define NAPI_CALL_RET(env, call, ret)                                       \
    do {                                                                     \
        napi_status status_ = (call);                                        \
        if (status_ != napi_ok) {                                            \
            throwLastNapiError(env);                                         \
            return (ret);                                                    \
        }                                                                    \
    } while (0)

// `NAPI_CALL_RET` returning a null `napi_value`, which N-API treats as `undefined`.
#define NAPI_CALL(env, call) NAPI_CALL_RET(env, call, nullptr)

// The name of the program's root Elm module, as a C string, defined by the compiler in the program object.
// The declaration is weak, so the address is null when the program does not define it.
extern "C" __attribute__((weak)) const char* __eco_root_module;

// Returns `__eco_root_module`, or `"Main"` if it is undefined or null.
const char* rootModuleName() {
    return (&__eco_root_module != nullptr && __eco_root_module != nullptr)
               ? __eco_root_module
               : "Main";
}

// ---------------------------------------------------------------------------
// Values to JavaScript (main thread)
// ---------------------------------------------------------------------------
//
// An outgoing payload reaches JavaScript as the JS backend would hand it over, for the types Elm's ports allow, and
// by the conventions of plans/native-port-values.md (decision 10) for the native-only ones: a custom value is
// `{ $: "Ctor", a: [args] }` (no `a` for a constructor without arguments), a Char a one-code-point string, a Dict a
// `Map`, a Set a `Set`, a Dynamic `{ type: "<printed type>", value }`. Bytes become a `Uint8Array` over the owned
// value's own memory, which the array keeps alive.

// Calls `global[ctorName]` as a constructor with `arg` (or none), for `Map` and `Set`.
napi_value newGlobal(napi_env env, const char* ctorName, napi_value arg) {
    napi_value global, ctor, out = nullptr;
    if (napi_get_global(env, &global) != napi_ok || napi_get_named_property(env, global, ctorName, &ctor) != napi_ok)
        return nullptr;
    if (napi_new_instance(env, ctor, arg ? 1 : 0, arg ? &arg : nullptr, &out) != napi_ok) return nullptr;
    return out;
}

// Appends the UTF-16 code units of the string at `v` to `out`, whatever form it is stored in.
void stringUnits(const eco_value* v, std::u16string& out) {
    eco_value_string_segments(
        v,
        [](const void* p, size_t n, int enc, void* u) {
            auto* o = static_cast<std::u16string*>(u);
            if (enc == ECO_ENC_UTF16) {
                o->append(static_cast<const char16_t*>(p), n);
            } else if (enc == ECO_ENC_ASCII) {
                for (size_t i = 0; i < n; ++i) *o += static_cast<char16_t>(static_cast<const uint8_t*>(p)[i]);
            } else {
                const uint8_t* b = static_cast<const uint8_t*>(p);
                for (size_t i = 0; i < n;) {
                    uint32_t cp = b[i];
                    const int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
                    if (extra) cp &= (0x3F >> extra);
                    ++i;
                    for (int k = 0; k < extra && i < n; ++k) cp = (cp << 6) | (b[i++] & 0x3F);
                    if (cp >= 0x10000) {
                        *o += static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10));
                        *o += static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
                    } else {
                        *o += static_cast<char16_t>(cp);
                    }
                }
            }
            return 0;
        },
        &out);
}

napi_value jsString(napi_env env, const std::u16string& s) {
    napi_value out = nullptr;
    napi_create_string_utf16(env, s.data(), s.size(), &out);
    return out;
}

napi_value jsNull(napi_env env) {
    napi_value out = nullptr;
    napi_get_null(env, &out);
    return out;
}

napi_value toJs(napi_env env, const eco_value* v, eco_owned_value* owner);

// An Array of the elements of `v` (a List, Array, Set or JSON array), or of `[key, value]` pairs (a Dict).
napi_value iterToJs(napi_env env, const eco_value* v, eco_owned_value* owner, bool pairs) {
    napi_value arr;
    if (napi_create_array(env, &arr) != napi_ok) return nullptr;
    eco_iter* it = eco_iter_new(v);
    if (!it) return arr;
    eco_value e, val;
    uint32_t i = 0;
    while (eco_iter_next(it, &e, pairs ? &val : nullptr) == 1) {
        napi_value item;
        if (pairs) {
            napi_create_array_with_length(env, 2, &item);
            napi_set_element(env, item, 0, toJs(env, &e, owner));
            napi_set_element(env, item, 1, toJs(env, &val, owner));
        } else {
            item = toJs(env, &e, owner);
        }
        napi_set_element(env, arr, i++, item);
    }
    eco_iter_free(it);
    return arr;
}

// Appends `units` to `out` as a JSON string literal; every unit outside printable ASCII is escaped, so lone
// surrogates survive JSON.parse.
void quoteUnits(const std::u16string& units, std::string& out) {
    static const char* hex = "0123456789abcdef";
    out += '"';
    for (char16_t u : units) {
        if (u == '"') {
            out += "\\\"";
        } else if (u == '\\') {
            out += "\\\\";
        } else if (u >= 0x20 && u < 0x7F) {
            out += static_cast<char>(u);
        } else {
            out += "\\u";
            out += hex[(u >> 12) & 0xF];
            out += hex[(u >> 8) & 0xF];
            out += hex[(u >> 4) & 0xF];
            out += hex[u & 0xF];
        }
    }
    out += '"';
}

// The text of each array and object already rendered in one conversion, by its cursor: a value shared in the
// program (a DAG) is rendered once and copied after that.
struct CursorKey {
    uint64_t w[8];
    bool operator==(const CursorKey& o) const { return std::memcmp(w, o.w, sizeof w) == 0; }
};
struct CursorKeyHash {
    size_t operator()(const CursorKey& k) const {
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint64_t x : k.w) h = (h ^ x) * 0x100000001b3ull;
        return static_cast<size_t>(h);
    }
};
using RenderedJson = std::unordered_map<CursorKey, std::pair<size_t, size_t>, CursorKeyHash>;

// Appends the JSON text of the Json.Value at `v` to `out`; `seen` maps each array or object rendered so far to
// where its text is in `out`.
void jsonText(const eco_value* v, std::string& out, RenderedJson& seen) {
    switch (eco_value_json_kind(v)) {
        case ECO_JSON_BOOL: out += eco_value_bool(v) ? "true" : "false"; return;
        case ECO_JSON_INT: {
            char buf[32];
            const auto r = std::to_chars(buf, buf + sizeof buf, eco_value_int(v));
            out.append(buf, r.ptr);
            return;
        }
        case ECO_JSON_FLOAT: {
            const double d = eco_value_float(v);
            if (!std::isfinite(d)) {
                out += "null";
                return;
            }
            char buf[40];
            const auto r = std::to_chars(buf, buf + sizeof buf, d);
            out.append(buf, r.ptr);
            return;
        }
        case ECO_JSON_STRING: {
            std::u16string s;
            stringUnits(v, s);
            quoteUnits(s, out);
            return;
        }
        case ECO_JSON_ARRAY:
        case ECO_JSON_OBJECT: {
            CursorKey key;
            std::memcpy(key.w, v->w, sizeof key.w);
            key.w[6] = key.w[7] = 0;   // the epoch and delivery id of a borrowed cursor say nothing of the value
            if (auto hit = seen.find(key); hit != seen.end()) {
                const auto [at, len] = hit->second;
                out.append(out, at, len);
                return;
            }
            const size_t start = out.size();
            const bool object = eco_value_json_kind(v) == ECO_JSON_OBJECT;
            out += object ? '{' : '[';
            eco_iter* it = eco_iter_new(v);
            eco_value k, val;
            bool first = true;
            while (it && eco_iter_next(it, &k, object ? &val : nullptr) == 1) {
                if (!first) out += ',';
                first = false;
                if (object) {
                    std::u16string name;
                    stringUnits(&k, name);
                    quoteUnits(name, out);
                    out += ':';
                    jsonText(&val, out, seen);
                } else {
                    jsonText(&k, out, seen);
                }
            }
            if (it) eco_iter_free(it);
            out += object ? '}' : ']';
            seen.emplace(key, std::make_pair(start, out.size() - start));
            return;
        }
        default: out += "null"; return;
    }
}

// The JavaScript value of the Json.Value at `v`: its JSON text, rendered here and parsed by `JSON.parse`, which
// for a large or shared tree costs far less than one N-API call per node.
napi_value jsonToJs(napi_env env, const eco_value* v, eco_owned_value* /*owner*/) {
    std::string text;
    RenderedJson seen;
    jsonText(v, text, seen);
    napi_value global, json, parse, str, out = nullptr;
    if (napi_get_global(env, &global) != napi_ok || napi_get_named_property(env, global, "JSON", &json) != napi_ok ||
        napi_get_named_property(env, json, "parse", &parse) != napi_ok ||
        napi_create_string_utf8(env, text.data(), text.size(), &str) != napi_ok ||
        napi_call_function(env, json, parse, 1, &str, &out) != napi_ok)
        return nullptr;
    return out;
}

// Unrefs the owned value an external ArrayBuffer was made over; the buffer's finalizer.
void unrefOwned(napi_env /*env*/, void* /*data*/, void* hint) {
    eco_value_unref(static_cast<eco_owned_value*>(hint));
}

napi_value bytesToJs(napi_env env, const eco_value* v, eco_owned_value* owner) {
    const uint8_t* data = nullptr;
    size_t length = 0;
    eco_value_bytes(v, &data, &length);
    napi_value buffer = nullptr;
    if (length > 0) {
        // Over the owned value's own memory, which the buffer keeps alive with a reference of its own.
        eco_value_ref(owner);
        if (napi_create_external_arraybuffer(env, const_cast<uint8_t*>(data), length, unrefOwned, owner, &buffer) !=
            napi_ok) {
            eco_value_unref(owner);
            buffer = nullptr;
        }
    }
    if (buffer == nullptr) {
        // An empty payload, or a runtime that refuses external buffers: a copy.
        void* copy = nullptr;
        if (napi_create_arraybuffer(env, length, &copy, &buffer) != napi_ok) return nullptr;
        if (length > 0) std::memcpy(copy, data, length);
    }
    napi_value array = nullptr;
    napi_create_typedarray(env, napi_uint8_array, length, buffer, 0, &array);
    return array;
}

// The JavaScript value of `v`, a cursor into the owned value `owner`.
napi_value toJs(napi_env env, const eco_value* v, eco_owned_value* owner) {
    napi_value out = nullptr;
    eco_value c;
    switch (eco_value_kind(v)) {
        case ECO_INT: napi_create_double(env, static_cast<double>(eco_value_int(v)), &out); return out;
        case ECO_FLOAT: napi_create_double(env, eco_value_float(v), &out); return out;
        case ECO_BOOL: napi_get_boolean(env, eco_value_bool(v) != 0, &out); return out;
        case ECO_UNIT: return jsNull(env);
        case ECO_CHAR: {
            std::u16string s;
            const uint32_t cp = eco_value_char(v);
            if (cp >= 0x10000) {
                s += static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10));
                s += static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
            } else {
                s += static_cast<char16_t>(cp);
            }
            return jsString(env, s);
        }
        case ECO_STRING: {
            std::u16string s;
            stringUnits(v, s);
            return jsString(env, s);
        }
        case ECO_BYTES: return bytesToJs(env, v, owner);
        case ECO_MAYBE:
            return eco_value_just(v, &c) == ECO_VALUE_OK ? toJs(env, &c, owner) : jsNull(env);
        case ECO_LIST:
        case ECO_ARRAY: return iterToJs(env, v, owner, false);
        case ECO_SET: return newGlobal(env, "Set", iterToJs(env, v, owner, false));
        case ECO_DICT: return newGlobal(env, "Map", iterToJs(env, v, owner, true));
        case ECO_TUPLE: {
            const uint32_t n = eco_value_count(v);
            napi_create_array_with_length(env, n, &out);
            for (uint32_t i = 0; i < n; ++i) {
                eco_value_at(v, i, &c);
                napi_set_element(env, out, i, toJs(env, &c, owner));
            }
            return out;
        }
        case ECO_RECORD: {
            const eco_type t = eco_value_type(v);
            napi_create_object(env, &out);
            const uint32_t n = eco_value_count(v);
            for (uint32_t i = 0; i < n; ++i) {
                eco_value_at(v, i, &c);
                napi_set_named_property(env, out, eco_type_field_name(t, i), toJs(env, &c, owner));
            }
            return out;
        }
        case ECO_CUSTOM: {
            napi_create_object(env, &out);
            napi_value tag;
            napi_create_string_utf8(env, eco_value_ctor_name(v), NAPI_AUTO_LENGTH, &tag);
            napi_set_named_property(env, out, "$", tag);
            const uint32_t n = eco_value_count(v);
            if (n) {
                napi_value args;
                napi_create_array_with_length(env, n, &args);
                for (uint32_t i = 0; i < n; ++i) {
                    eco_value_at(v, i, &c);
                    napi_set_element(env, args, i, toJs(env, &c, owner));
                }
                napi_set_named_property(env, out, "a", args);
            }
            return out;
        }
        case ECO_DYNAMIC: {
            eco_value_dynamic(v, &c);
            const eco_type inner = eco_value_type(&c);
            std::string printed(eco_type_print(inner, nullptr, 0), '\0');
            eco_type_print(inner, printed.data(), printed.size() + 1);
            napi_create_object(env, &out);
            napi_value tn;
            napi_create_string_utf8(env, printed.data(), printed.size(), &tn);
            napi_set_named_property(env, out, "type", tn);
            napi_set_named_property(env, out, "value", toJs(env, &c, owner));
            return out;
        }
        case ECO_JSON: return jsonToJs(env, v, owner);
        default: {
            napi_value undef = nullptr;
            napi_get_undefined(env, &undef);
            return undef;
        }
    }
}

// ---------------------------------------------------------------------------
// JavaScript values to builder calls (main thread)
// ---------------------------------------------------------------------------
//
// The rules of plans/native-port-values.md, "Host-value conversion rules", which match the JS backend's port
// decoders for Elm's types: the same values are accepted and the same refusal text is given.

class FromJs {
public:
    FromJs(napi_env env, eco_builder* b) : env_(env), b_(b) {}

    // Builds the value of type `t` from `v`. False with `problem()` set on a refusal, or with a JavaScript exception
    // pending (`threw()`) when a conversion threw.
    bool build(eco_type t, napi_value v, bool flagsRoot) { return go(t, v, flagsRoot); }
    const std::string& problem() const { return problem_; }
    bool threw() const { return threw_; }

private:
    napi_valuetype typeOf(napi_value v) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env_, v, &t);
        return t;
    }
    bool isNullish(napi_value v) {
        const napi_valuetype t = typeOf(v);
        return t == napi_null || t == napi_undefined;
    }
    bool isArray(napi_value v) {
        bool is = false;
        napi_is_array(env_, v, &is);
        return is;
    }
    bool isInstance(napi_value v, const char* ctorName) {
        napi_value global, ctor;
        bool is = false;
        if (typeOf(v) != napi_object) return false;
        if (napi_get_global(env_, &global) != napi_ok || napi_get_named_property(env_, global, ctorName, &ctor) != napi_ok)
            return false;
        napi_instanceof(env_, v, ctor, &is);
        return is;
    }
    uint32_t length(napi_value arr) {
        uint32_t n = 0;
        napi_get_array_length(env_, arr, &n);
        return n;
    }
    napi_value at(napi_value arr, uint32_t i) {
        napi_value out = nullptr;
        napi_get_element(env_, arr, i, &out);
        return out;
    }
    // The property `name` of `obj`, or null when it is missing (or `undefined`, which JSON drops).
    napi_value member(napi_value obj, const char* name) {
        if (typeOf(obj) != napi_object || isArray(obj)) return nullptr;
        bool has = false;
        if (napi_has_named_property(env_, obj, name, &has) != napi_ok || !has) return nullptr;
        napi_value out = nullptr;
        napi_get_named_property(env_, obj, name, &out);
        return typeOf(out) == napi_undefined ? nullptr : out;
    }
    std::u16string units(napi_value s) {
        size_t n = 0;
        napi_get_value_string_utf16(env_, s, nullptr, 0, &n);
        std::u16string out(n, u'\0');
        napi_get_value_string_utf16(env_, s, out.data(), n + 1, &n);
        out.resize(n);
        return out;
    }
    std::string utf8(napi_value s) {
        size_t n = 0;
        napi_get_value_string_utf8(env_, s, nullptr, 0, &n);
        std::string out(n, '\0');
        napi_get_value_string_utf8(env_, s, out.data(), n + 1, &n);
        out.resize(n);
        return out;
    }
    // `Array.from(v)`, for a Map's entries and a Set's elements.
    napi_value arrayFrom(napi_value v) {
        napi_value global, arrayCtor, from, out = nullptr;
        napi_get_global(env_, &global);
        napi_get_named_property(env_, global, "Array", &arrayCtor);
        napi_get_named_property(env_, arrayCtor, "from", &from);
        if (napi_call_function(env_, arrayCtor, from, 1, &v, &out) != napi_ok) threw_ = true;
        return out;
    }
    // `v` as `JSON.stringify(v, null, 4)` renders it, as the JS backend shows a value it refuses.
    std::string shown(napi_value v) {
        napi_value global, json, stringify, out = nullptr, nul, four;
        napi_get_global(env_, &global);
        napi_get_named_property(env_, global, "JSON", &json);
        napi_get_named_property(env_, json, "stringify", &stringify);
        napi_get_null(env_, &nul);
        napi_create_int32(env_, 4, &four);
        napi_value args[3] = {v, nul, four};
        if (napi_call_function(env_, json, stringify, 3, args, &out) != napi_ok) {
            napi_value ignored;
            napi_get_and_clear_last_exception(env_, &ignored);
            return "undefined";
        }
        return typeOf(out) == napi_string ? utf8(out) : std::string("undefined");
    }

    bool fail(napi_value v, const std::string& expecting) {
        std::string text = shown(v);
        if (text.size() > 500) text = text.substr(0, 500) + "...";
        std::string indented = "    ";
        for (char ch : text) {
            indented += ch;
            if (ch == '\n') indented += "    ";
        }
        std::string where = "json";
        for (const auto& step : path_) where += step;
        problem_ = (path_.empty() ? std::string("Problem with the given value:")
                                  : "Problem with the value at " + where + ":") +
                   "\n\n" + indented + "\n\nExpecting " + expecting;
        return false;
    }
    bool ok(int rc, napi_value v) {
        if (rc == ECO_BUILD_OK) return true;
        return fail(v, std::string("a value the program can take: ") + eco_builder_error(b_));
    }

    // A JSON value, as `JSON.stringify` sees it (`toJSON` applied, `undefined` and functions skipped in objects and
    // null in arrays, non-finite numbers null, a BigInt thrown): the text `JSON.stringify` makes, parsed here into
    // builder calls, which for a large or shared tree costs far less than N-API calls per node. A value that
    // stringifies to nothing (`undefined`, a function) is null.
    bool json(napi_value v) {
        napi_value global, jsonObj, stringify, text = nullptr;
        napi_get_global(env_, &global);
        napi_get_named_property(env_, global, "JSON", &jsonObj);
        napi_get_named_property(env_, jsonObj, "stringify", &stringify);
        if (napi_call_function(env_, jsonObj, stringify, 1, &v, &text) != napi_ok) {
            threw_ = true;
            return false;
        }
        if (typeOf(text) != napi_string) return ok(eco_json_null(b_), v);
        const std::u16string t = units(text);
        JsonTextParser parser{t.data(), t.data() + t.size(), b_};
        if (!parser.value()) return ok(parser.rc == ECO_BUILD_OK ? ECO_BUILD_TYPE : parser.rc, v);
        return true;
    }

    // Builder calls from JSON text `JSON.stringify` made, so well formed: no error recovery beyond stopping.
    struct JsonTextParser {
        const char16_t* p;
        const char16_t* end;
        eco_builder* b;
        int rc = ECO_BUILD_OK;
        bool call(int r) {
            rc = r;
            return r == ECO_BUILD_OK;
        }
        std::u16string str() {
            std::u16string out;
            ++p;  // "
            while (p < end && *p != u'"') {
                if (*p == u'\\') {
                    ++p;
                    switch (*p++) {
                        case u'n': out += u'\n'; break;
                        case u't': out += u'\t'; break;
                        case u'r': out += u'\r'; break;
                        case u'b': out += u'\b'; break;
                        case u'f': out += u'\f'; break;
                        case u'u': {
                            char16_t unit = 0;
                            for (int i = 0; i < 4 && p < end; ++i, ++p) {
                                const char16_t c = *p;
                                unit = static_cast<char16_t>(unit * 16 + (c <= u'9' ? c - u'0' : (c | 0x20) - u'a' + 10));
                            }
                            out += unit;
                            break;
                        }
                        default: out += p[-1];
                    }
                } else {
                    out += *p++;
                }
            }
            ++p;  // "
            return out;
        }
        bool value() {
            switch (*p) {
                case u'n': p += 4; return call(eco_json_null(b));
                case u't': p += 4; return call(eco_json_bool(b, 1));
                case u'f': p += 5; return call(eco_json_bool(b, 0));
                case u'"': {
                    const std::u16string s = str();
                    return call(eco_json_string_utf16(b, reinterpret_cast<const uint16_t*>(s.data()), s.size()));
                }
                case u'[': {
                    ++p;
                    if (!call(eco_json_begin_array(b))) return false;
                    if (*p == u']') {
                        ++p;
                        return call(eco_end(b));
                    }
                    for (;;) {
                        if (!value()) return false;
                        if (*p++ == u']') return call(eco_end(b));
                    }
                }
                case u'{': {
                    ++p;
                    if (!call(eco_json_begin_object(b))) return false;
                    if (*p == u'}') {
                        ++p;
                        return call(eco_end(b));
                    }
                    for (;;) {
                        const std::u16string k = str();
                        if (!call(eco_json_key_utf16(b, reinterpret_cast<const uint16_t*>(k.data()), k.size())))
                            return false;
                        ++p;  // :
                        if (!value()) return false;
                        if (*p++ == u'}') return call(eco_end(b));
                    }
                }
                default: {
                    // A number: an integer literal that fits an Int is one, as the Json kernel's lexer reads it.
                    char buf[64];
                    size_t n = 0;
                    bool integral = true;
                    while (p < end && n < sizeof buf - 1 &&
                           ((*p >= u'0' && *p <= u'9') || *p == u'-' || *p == u'+' || *p == u'.' || *p == u'e' ||
                            *p == u'E')) {
                        if (*p == u'.' || *p == u'e' || *p == u'E') integral = false;
                        buf[n++] = static_cast<char>(*p++);
                    }
                    if (integral) {
                        int64_t i = 0;
                        const auto r = std::from_chars(buf, buf + n, i);
                        if (r.ec == std::errc() && r.ptr == buf + n) return call(eco_json_int(b, i));
                    }
                    // strtod, not std::from_chars: the libc++ in Xcode 16 and in the static musl build has no
                    // floating-point from_chars. The JSON lexer (JsonLex.hpp) reads numbers the same way.
                    buf[n] = '\0';
                    const double d = std::strtod(buf, nullptr);
                    return call(eco_json_float(b, d));
                }
            }
        }
    };

    // The bytes of a `Uint8Array`, `ArrayBuffer` or `DataView`; false for anything else.
    bool bytesOf(napi_value v, const uint8_t** data, size_t* len) {
        bool is = false;
        napi_is_typedarray(env_, v, &is);
        if (is) {
            napi_typedarray_type type;
            size_t count = 0, offset = 0;
            void* p = nullptr;
            napi_value buffer;
            napi_get_typedarray_info(env_, v, &type, &count, &p, &buffer, &offset);
            if (type != napi_uint8_array) return false;
            *data = static_cast<const uint8_t*>(p);
            *len = count;
            return true;
        }
        napi_is_arraybuffer(env_, v, &is);
        if (is) {
            void* p = nullptr;
            napi_get_arraybuffer_info(env_, v, &p, len);
            *data = static_cast<const uint8_t*>(p);
            return true;
        }
        napi_is_dataview(env_, v, &is);
        if (is) {
            void* p = nullptr;
            napi_value buffer;
            size_t offset = 0;
            napi_get_dataview_info(env_, v, len, &p, &buffer, &offset);
            *data = static_cast<const uint8_t*>(p);
            return true;
        }
        return false;
    }

    bool elements(eco_type elem, napi_value arr) {
        const uint32_t n = length(arr);
        for (uint32_t i = 0; i < n; ++i) {
            path_.push_back("[" + std::to_string(i) + "]");
            if (!go(elem, at(arr, i))) return false;
            path_.pop_back();
        }
        return true;
    }

    bool go(eco_type t, napi_value v, bool flagsRoot = false) {
        const napi_valuetype vt = typeOf(v);
        switch (eco_type_kind(t)) {
            case ECO_INT: {
                double d = 0;
                if (vt != napi_number || (napi_get_value_double(env_, v, &d), std::trunc(d) != d) ||
                    d < -9223372036854775808.0 || d >= 9223372036854775808.0)
                    return fail(v, "an INT");
                return ok(eco_put_int(b_, static_cast<int64_t>(d)), v);
            }
            case ECO_FLOAT: {
                double d = 0;
                if (vt != napi_number || (napi_get_value_double(env_, v, &d), !std::isfinite(d)))
                    return fail(v, "a FLOAT");
                return ok(eco_put_float(b_, d), v);
            }
            case ECO_BOOL: {
                bool b = false;
                if (vt != napi_boolean) return fail(v, "a BOOL");
                napi_get_value_bool(env_, v, &b);
                return ok(eco_put_bool(b_, b), v);
            }
            case ECO_STRING: {
                if (vt != napi_string) return fail(v, "a STRING");
                const std::u16string s = units(v);
                return ok(eco_put_string_utf16(b_, reinterpret_cast<const uint16_t*>(s.data()), s.size()), v);
            }
            case ECO_UNIT:
                if (!flagsRoot && vt != napi_null) return fail(v, "null");
                return ok(eco_put_unit(b_), v);
            case ECO_CHAR: {
                const std::u16string s = vt == napi_string ? units(v) : std::u16string();
                if (s.size() == 1 || (s.size() == 2 && s[0] >= 0xD800 && s[0] < 0xDC00)) {
                    const uint32_t cp =
                        s.size() == 1 ? s[0] : 0x10000 + ((s[0] - 0xD800u) << 10) + (s[1] - 0xDC00u);
                    return ok(eco_put_char(b_, cp), v);
                }
                return fail(v, "a CHAR (a string of one character)");
            }
            case ECO_BYTES: {
                const uint8_t* data = nullptr;
                size_t len = 0;
                if (!bytesOf(v, &data, &len)) return fail(v, "BYTES (a Uint8Array, ArrayBuffer or DataView)");
                return ok(eco_put_bytes(b_, data, len), v);
            }
            case ECO_MAYBE:
                if (isNullish(v)) return ok(eco_put_nothing(b_), v);
                if (!ok(eco_begin_just(b_), v)) return false;
                if (!go(eco_type_ctor_arg(t, eco_type_ctor_index(t, "Just"), 0), v)) return false;
                return ok(eco_end(b_), v);
            case ECO_LIST:
            case ECO_ARRAY: {
                const bool list = eco_type_kind(t) == ECO_LIST;
                if (!isArray(v)) return fail(v, list ? "a LIST" : "an ARRAY");
                if (!ok(list ? eco_begin_list(b_) : eco_begin_array(b_), v)) return false;
                if (!elements(eco_type_arg(t, 0), v)) return false;
                return ok(eco_end(b_), v);
            }
            case ECO_SET: {
                napi_value arr = isArray(v) ? v : isInstance(v, "Set") ? arrayFrom(v) : nullptr;
                if (threw_) return false;
                if (!arr) return fail(v, "a SET (a Set or an Array)");
                if (!ok(eco_begin_set(b_), v)) return false;
                if (!elements(eco_type_arg(t, 0), arr)) return false;
                return ok(eco_end(b_), v);
            }
            case ECO_DICT: {
                if (!isInstance(v, "Map")) return fail(v, "a DICT (a Map)");
                napi_value entries = arrayFrom(v);
                if (threw_) return false;
                const eco_type kt = eco_type_arg(t, 0), valT = eco_type_arg(t, 1);
                if (!ok(eco_begin_dict(b_), v)) return false;
                const uint32_t n = length(entries);
                for (uint32_t i = 0; i < n; ++i) {
                    napi_value pr = at(entries, i);
                    path_.push_back("[" + std::to_string(i) + "]");
                    if (!go(kt, at(pr, 0)) || !go(valT, at(pr, 1))) return false;
                    path_.pop_back();
                }
                return ok(eco_end(b_), v);
            }
            case ECO_TUPLE: {
                const uint32_t arity = eco_type_arg_count(t);
                if (!isArray(v)) return fail(v, "an ARRAY");
                const uint32_t n = length(v);
                if (!ok(eco_begin_tuple(b_), v)) return false;
                for (uint32_t i = 0; i < arity; ++i) {
                    if (i >= n)
                        return fail(v, "a LONGER array. Need index " + std::to_string(i) + " but only see " +
                                           std::to_string(n) + " entries");
                    path_.push_back("[" + std::to_string(i) + "]");
                    if (!go(eco_type_arg(t, i), at(v, i))) return false;
                    path_.pop_back();
                }
                return ok(eco_end(b_), v);
            }
            case ECO_RECORD: {
                const uint32_t n = eco_type_field_count(t);
                for (uint32_t i = 0; i < n; ++i) {
                    const char* name = eco_type_field_name(t, i);
                    if (!member(v, name)) return fail(v, std::string("an OBJECT with a field named `") + name + "`");
                }
                if (n == 0 && (vt != napi_object || isArray(v))) return fail(v, "an OBJECT");
                if (!ok(eco_begin_record(b_), v)) return false;
                for (uint32_t i = 0; i < n; ++i) {
                    const char* name = eco_type_field_name(t, i);
                    if (!ok(eco_field(b_, name), v)) return false;
                    path_.push_back(std::string(".") + name);
                    if (!go(eco_type_field(t, i), member(v, name))) return false;
                    path_.pop_back();
                }
                return ok(eco_end(b_), v);
            }
            case ECO_JSON: return json(v);
            case ECO_CUSTOM: {
                napi_value tag = member(v, "$");
                if (!tag || typeOf(tag) != napi_string) return fail(v, "an OBJECT with a field named `$`");
                const std::string name = utf8(tag);
                const uint32_t c = eco_type_ctor_index(t, name.c_str());
                if (c == 0xFFFFFFFFu) {
                    const char* tn = eco_type_name(t);
                    return fail(v, std::string("a constructor of ") + (tn ? tn : "the type"));
                }
                const uint32_t arity = eco_type_ctor_arity(t, c);
                if (arity == 0) return ok(eco_put_ctor(b_, name.c_str()), v);
                napi_value args = member(v, "a");
                if (!args || !isArray(args) || length(args) < arity)
                    return fail(v, "an OBJECT with a field named `a`, an ARRAY of " + std::to_string(arity) +
                                       " arguments");
                if (!ok(eco_begin_ctor(b_, name.c_str()), v)) return false;
                for (uint32_t i = 0; i < arity; ++i) {
                    path_.push_back(".a[" + std::to_string(i) + "]");
                    if (!go(eco_type_ctor_arg(t, c, i), at(args, i))) return false;
                    path_.pop_back();
                }
                return ok(eco_end(b_), v);
            }
            case ECO_DYNAMIC: {
                napi_value ty = member(v, "type");
                napi_value val = member(v, "value");
                if (!ty || typeOf(ty) != napi_string || !val) return fail(v, "an OBJECT with fields `type` and `value`");
                const std::string tn = utf8(ty);
                const eco_type inner = eco_type_lookup_n(tn.data(), tn.size());
                if (inner == ECO_TYPE_NONE) return fail(v, "a type the program has, not `" + tn + "`");
                if (!ok(eco_begin_dynamic(b_, inner), v)) return false;
                if (!go(inner, val)) return false;
                return ok(eco_end(b_), v);
            }
            default: return fail(v, "a value of a type JavaScript cannot describe");
        }
    }

    napi_env env_;
    eco_builder* b_;
    std::vector<std::string> path_;
    std::string problem_;
    bool threw_ = false;
};

// Builds the value of type `t` from the JavaScript value `v` as an owned value. On a refusal, throws a JavaScript
// `Error` whose message is `head` and the problem, and returns null; a conversion that threw leaves its exception
// pending.
eco_owned_value* buildFromJs(napi_env env, eco_type t, napi_value v, bool flagsRoot, const std::string& head) {
    eco_builder* b = eco_builder_new(t);
    FromJs from(env, b);
    if (!from.build(t, v, flagsRoot)) {
        eco_builder_free(b);
        if (!from.threw()) napi_throw_error(env, nullptr, (head + from.problem()).c_str());
        return nullptr;
    }
    eco_owned_value* o = eco_builder_finish(b);
    if (!o) napi_throw_error(env, nullptr, (head + eco_last_error()).c_str());
    return o;
}

// ---------------------------------------------------------------------------
// Outgoing subscriptions: one TSFN per call to subscribe
// ---------------------------------------------------------------------------

/**
 * One JavaScript function subscribed to one outgoing port. Its address is the `user` pointer given to
 * `eco_port_subscribe_value`, so it is never freed: see `portUnsubscribe`.
 */
struct SubEntry {
    eco_port* port = nullptr;
    napi_threadsafe_function tsfn = nullptr;  // Calls the subscriber on the main thread; never released.
    napi_ref fnRef = nullptr;                 // The subscriber, held to find this entry on unsubscribe.
};

// Returns the subscriptions not yet unsubscribed, in the order they were made. Used on the main thread only.
std::vector<SubEntry*>& subEntries() {
    static std::vector<SubEntry*> v;
    return v;
}

// Converts the owned value `data` (a payload `nodeSink` kept) to JavaScript, calls the subscriber `jsCb` with it
// and drops the value, on the main thread. If `env` or `jsCb` is null, as when the TSFN is being torn down, the
// subscriber is not called.
void callJsTrampoline(napi_env env, napi_value jsCb, void* /*ctx*/, void* data) {
    DeliveryDone done{env};
    auto* owned = static_cast<eco_owned_value*>(data);
    if (env != nullptr && jsCb != nullptr) {
        eco_value root;
        eco_value_root(owned, &root);
        napi_value arg = toJs(env, &root, owned);
        if (arg != nullptr) {
            napi_value undef = nullptr;
            napi_get_undefined(env, &undef);
            napi_call_function(env, undef, jsCb, 1, &arg, nullptr);
        }
    }
    eco_value_unref(owned);
}

// Keeps the payload (an owned copy, since the cursor is valid only during the call) and queues it on the TSFN of
// the `SubEntry` that `user` points to, for `callJsTrampoline` to deliver. This is the `eco_value_callback` every
// subscription is made with. The TSFN's queue is unbounded, so the call does not wait. The payload is dropped if
// `user` or its TSFN is null, if it cannot be kept, or if the TSFN refuses it.
void nodeSink(const eco_value* payload, void* user) {
    auto* entry = static_cast<SubEntry*>(user);
    if (entry == nullptr || entry->tsfn == nullptr) return;
    eco_owned_value* owned = eco_value_retain(payload);
    if (owned == nullptr) return;
    if (!queueDelivery(entry->tsfn, owned)) eco_value_unref(owned);
}

// Settles `g_keepalive` with `settleKeepalive`; the call queued by `ecoActivity`.
//
// It reads the state when it runs, not when it was queued, so after a burst of reports the TSFN matches the
// latest. It does nothing when `env` is null, as when the TSFN is being torn down.
void keepaliveTrampoline(napi_env env, napi_value /*jsCb*/, void* /*ctx*/,
                         void* /*data*/) {
    settleKeepalive(env);
}

// Records `busy` in `g_ecoBusy` and queues a call to `keepaliveTrampoline`; the idle hook `elmInit` installs.
//
// It runs on the eco thread, possibly with the scheduler's lock held, as `eco_set_idle_hook` describes. It does
// not call into the scheduler, and the queue is unbounded, so it does not wait.
void ecoActivity(int busy, void* /*user*/) {
    g_ecoBusy.store(busy != 0);
    if (g_keepalive != nullptr)
        napi_call_threadsafe_function(g_keepalive, nullptr,
                                      napi_tsfn_nonblocking);
}

// ---------------------------------------------------------------------------
// ports.<name>.subscribe / unsubscribe / send
// ---------------------------------------------------------------------------
//
// Each port function's data pointer is the port's `eco_port` handle.

// Implements `ports.<name>.subscribe(fn)`: subscribes the JavaScript function `fn` to the outgoing port that is the
// function's data, so that it is called on the main thread with each payload, converted to JavaScript.
//
// Throws a `TypeError` if `fn` is not a function. The subscription does not keep Node's event loop alive.
// Subscribing the same function twice subscribes it twice.
napi_value portSubscribe(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    void* data = nullptr;
    NAPI_CALL(env, napi_get_cb_info(env, info, &argc, argv, nullptr, &data));
    auto* port = static_cast<eco_port*>(data);

    napi_valuetype type = napi_undefined;
    if (argc >= 1) NAPI_CALL(env, napi_typeof(env, argv[0], &type));
    if (type != napi_function) {
        napi_throw_type_error(env, nullptr, "port.subscribe expects a function");
        return nullptr;
    }

    // Owned here until every N-API call has succeeded, so a failure leaks neither the entry nor its TSFN.
    auto entry = std::make_unique<SubEntry>();
    entry->port = port;

    napi_value resourceName;
    NAPI_CALL(env, napi_create_string_utf8(env, "eco_port", NAPI_AUTO_LENGTH, &resourceName));
    NAPI_CALL(env, napi_create_threadsafe_function(env, argv[0], nullptr, resourceName, /*max_queue=*/0,
                                                   /*initial_thread_count=*/1, nullptr, nullptr, nullptr,
                                                   callJsTrampoline, &entry->tsfn));
    napi_status st = napi_unref_threadsafe_function(env, entry->tsfn);
    if (st == napi_ok) st = napi_create_reference(env, argv[0], 1, &entry->fnRef);
    if (st != napi_ok) {
        // No other thread has the TSFN yet, so it can be released here.
        throwLastNapiError(env);
        napi_release_threadsafe_function(entry->tsfn, napi_tsfn_release);
        return nullptr;
    }

    SubEntry* subscribed = entry.release();
    subEntries().push_back(subscribed);
    eco_port_subscribe_value(port, nodeSink, subscribed, nullptr);
    // A first subscriber is handed the payloads kept before it, queued here; the loop holds until they are
    // delivered.
    settleKeepalive(env);
    return nullptr;
}

// Implements `ports.<name>.unsubscribe(fn)`: removes the earliest subscription of `fn` to the port that is the
// function's data, or does nothing if there is none.
//
// `fn` may still be called afterwards, once for each payload already queued on its TSFN, which is kept.
napi_value portUnsubscribe(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    void* data = nullptr;
    NAPI_CALL(env, napi_get_cb_info(env, info, &argc, argv, nullptr, &data));
    auto* port = static_cast<eco_port*>(data);

    auto& entries = subEntries();
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        SubEntry* entry = *it;
        if (entry->port != port) continue;
        napi_value fn;
        if (napi_get_reference_value(env, entry->fnRef, &fn) != napi_ok) continue;
        bool same = false;
        if (napi_strict_equals(env, fn, argv[0], &same) != napi_ok || !same) continue;

        eco_port_unsubscribe_value(port, nodeSink, entry);
        napi_delete_reference(env, entry->fnRef);
        entries.erase(it);
        // The entry and its TSFN are leaked: a delivery in progress may still be using the entry, and N-API
        // forbids releasing a TSFN while another thread may call it. The TSFN is unreferenced, so it does not hold
        // the loop.
        return nullptr;
    }
    return nullptr;
}

// Implements `ports.<name>.send(value)`: converts `value` to the incoming port's payload type and sends it. A port
// whose payload type is `Bytes` takes a `Uint8Array`, an `ArrayBuffer` or a `DataView`, as on the JS backend, and
// the bytes are copied once and lent to the port.
//
// Throws an `Error` with the JS backend's message when the value is not of the port's payload type, and when the
// send is refused; an exception thrown while converting (a `toJSON`, a BigInt in a `Json.Value`) propagates. On
// success, unless `app.stop()` has been called, it references `g_keepalive` before returning, so that Node's event
// loop is held until the program next reports itself idle.
napi_value portSend(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    void* data = nullptr;
    NAPI_CALL(env, napi_get_cb_info(env, info, &argc, argv, nullptr, &data));
    auto* port = static_cast<eco_port*>(data);
    napi_value value = argv[0];
    if (argc < 1 || value == nullptr) NAPI_CALL(env, napi_get_undefined(env, &value));

    const eco_type t = eco_port_type(port);
    const std::string head =
        std::string("Trying to send an unexpected type of value through port `") + eco_port_get_name(port) + "`:\n";
    int sent;
    if (eco_type_kind(t) == ECO_BYTES) {
        const void* bytes = nullptr;
        size_t length = 0;
        bool known = false, is = false;
        NAPI_CALL(env, napi_is_typedarray(env, value, &is));
        if (is) {
            napi_typedarray_type type;
            size_t count = 0, offset = 0;
            void* p = nullptr;
            napi_value buffer;
            NAPI_CALL(env, napi_get_typedarray_info(env, value, &type, &count, &p, &buffer, &offset));
            // Only a Uint8Array, as on the JS backend.
            if (type == napi_uint8_array) {
                bytes = p;
                length = count;
                known = true;
            }
        }
        if (!known) {
            NAPI_CALL(env, napi_is_arraybuffer(env, value, &is));
            if (is) {
                void* p = nullptr;
                NAPI_CALL(env, napi_get_arraybuffer_info(env, value, &p, &length));
                bytes = p;
                known = true;
            }
        }
        if (!known) {
            NAPI_CALL(env, napi_is_dataview(env, value, &is));
            if (is) {
                void* p = nullptr;
                napi_value buffer;
                size_t offset = 0;
                NAPI_CALL(env, napi_get_dataview_info(env, value, &length, &p, &buffer, &offset));
                bytes = p;
                known = true;
            }
        }
        if (!known) {
            napi_throw_type_error(env, nullptr, "eco: a Bytes port's send expects a Uint8Array, ArrayBuffer or DataView");
            return nullptr;
        }
        // The eco thread copies the bytes later, by when JavaScript may have changed or dropped the buffer, so the
        // port gets a copy of its own.
        uint8_t* copy = nullptr;
        if (length > 0) {
            copy = static_cast<uint8_t*>(std::malloc(length));
            if (copy == nullptr) {
                napi_throw_error(env, nullptr, "eco: out of memory copying a Bytes port payload");
                return nullptr;
            }
            std::memcpy(copy, bytes, length);
        }
        sent = eco_port_send_buffer(port, copy, length, copy ? std::free : nullptr, copy);
        if (sent != 0) std::free(copy);
    } else {
        eco_owned_value* owned = buildFromJs(env, t, value, /*flagsRoot=*/false, head);
        if (owned == nullptr) return nullptr;
        sent = eco_port_send_value(port, owned);
        if (sent == 2) {
            napi_throw_error(env, nullptr, eco_last_error());
            return nullptr;
        }
    }
    if (sent != 0) {
        std::string msg = std::string("eco: unknown incoming port '") + eco_port_get_name(port) + "'";
        napi_throw_error(env, nullptr, msg.c_str());
        return nullptr;
    }
    // Referenced here, not left to the idle hook, so that the loop is held before the eco thread has seen the
    // value and reported itself busy.
    if (g_keepalive != nullptr && !g_stopped) napi_ref_threadsafe_function(env, g_keepalive);
    return nullptr;
}

/**
 * One `app.stop()` in progress: the async work that waits for the eco thread off the main thread, the
 * deferred of the Promise it settles, and the program's exit code once it has finished.
 */
struct StopWork {
    napi_async_work work = nullptr;
    napi_deferred deferred = nullptr;
    int exitCode = 0;
};

// Waits for the eco thread to finish, with `eco_app_join`; runs on a libuv worker thread.
void stopExecute(napi_env /*env*/, void* data) {
    static_cast<StopWork*>(data)->exitCode = eco_app_join();
}

// Unreferences `g_keepalive`, resolves the stop's Promise with the exit code and frees the work; runs on the
// main thread once `stopExecute` has returned.
void stopComplete(napi_env env, napi_status /*status*/, void* data) {
    auto* sw = static_cast<StopWork*>(data);
    if (g_keepalive != nullptr) napi_unref_threadsafe_function(env, g_keepalive);
    napi_value code;
    if (napi_create_int32(env, sw->exitCode, &code) == napi_ok)
        napi_resolve_deferred(env, sw->deferred, code);
    napi_delete_async_work(env, sw->work);
    delete sw;
}

// Implements `app.stop()`: asks the program to stop with `eco_app_stop` and returns a Promise that resolves to
// the program's exit code once the eco thread has finished. The wait, `eco_app_join`, runs on a libuv worker
// thread, so Node's main thread is not blocked. From this call on, nothing references `g_keepalive` again.
// Calling it again returns another Promise that resolves the same way.
napi_value appStop(napi_env env, napi_callback_info /*info*/) {
    g_stopped = true;
    eco_app_stop();

    napi_value promise, resourceName;
    auto sw = std::make_unique<StopWork>();
    NAPI_CALL(env, napi_create_promise(env, &sw->deferred, &promise));
    NAPI_CALL(env, napi_create_string_utf8(env, "eco_stop", NAPI_AUTO_LENGTH,
                                           &resourceName));
    NAPI_CALL(env, napi_create_async_work(env, nullptr, resourceName,
                                          stopExecute, stopComplete,
                                          sw.get(), &sw->work));
    if (napi_queue_async_work(env, sw->work) != napi_ok) {
        throwLastNapiError(env);
        napi_delete_async_work(env, sw->work);
        return nullptr;
    }
    sw.release();  // stopComplete frees it
    return promise;
}

// ---------------------------------------------------------------------------
// Elm.<RootModule>.init(opts)
// ---------------------------------------------------------------------------

// Returns a new `ports` object with one property per port the program has registered: an object with `send` for
// an incoming port, or with `subscribe` and `unsubscribe` for an outgoing one. Returns null, with a JavaScript
// exception pending, if an N-API call fails.
napi_value buildPortsObject(napi_env env) {
    napi_value ports;
    NAPI_CALL(env, napi_create_object(env, &ports));

    const int count = eco_port_count();
    for (int i = 0; i < count; ++i) {
        const char* name = eco_port_name(i);
        if (name == nullptr) continue;
        eco_port* port = eco_port_get(name);

        napi_value portObj;
        NAPI_CALL(env, napi_create_object(env, &portObj));
        if (eco_port_kind(port) == ECO_PORT_IN) {
            napi_value sendFn;
            NAPI_CALL(env, napi_create_function(env, "send", NAPI_AUTO_LENGTH, portSend, port, &sendFn));
            NAPI_CALL(env, napi_set_named_property(env, portObj, "send", sendFn));
        } else {
            napi_value subFn, unsubFn;
            NAPI_CALL(env, napi_create_function(env, "subscribe", NAPI_AUTO_LENGTH, portSubscribe, port, &subFn));
            NAPI_CALL(env,
                      napi_create_function(env, "unsubscribe", NAPI_AUTO_LENGTH, portUnsubscribe, port, &unsubFn));
            NAPI_CALL(env, napi_set_named_property(env, portObj, "subscribe", subFn));
            NAPI_CALL(env, napi_set_named_property(env, portObj, "unsubscribe", unsubFn));
        }
        NAPI_CALL(env, napi_set_named_property(env, ports, name, portObj));
    }
    return ports;
}

// Whether `elmInit` tried to start the program and failed. `eco_app_start` cannot be retried, so a later call
// fails at once.
bool g_startFailed = false;

// Implements `Elm.<Root>.init(opts)`: starts the program with `opts.flags` as its flags and returns the app
// object, `{ ports, stop }`.
//
// `opts.flags` is converted to the program's flags type (plans/native-port-values.md, "Flags"). Flags that are
// not of that type throw an `Error` with the JS backend's message, and nothing is started, so init may be called
// again (PORT_007); an exception thrown while converting propagates, also before anything starts. If `opts` is
// null, a function or a primitive, or `opts.flags` is `undefined`, the program is started with no flags. Throws
// an `Error` if the program has already been started successfully by this function, or fails to start; since
// `eco_app_start` cannot be retried, a later call after a failed start fails too, creating nothing. Before
// starting it, creates `g_keepalive`, referenced, and installs `ecoActivity` as the idle hook, so that the loop
// is held from the start until the program first reports itself idle; a failed start releases both.
napi_value elmInit(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    NAPI_CALL(env, napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));

    if (g_inited) {
        napi_throw_error(env, nullptr,
                         "eco: Elm.init may only be called once per process");
        return nullptr;
    }
    if (g_startFailed) {
        napi_throw_error(env, nullptr,
                         "eco: the app failed to start and cannot be started again");
        return nullptr;
    }

    // The flags, built from `opts.flags` by the program's flags type; none when it is absent or `undefined`, or
    // when the program takes no host flags or `()`, which ignore what they are given.
    eco_owned_value* flags = nullptr;
    const eco_type flagsType = eco_flags_type();
    if (argc >= 1 && flagsType != ECO_TYPE_NONE && eco_type_kind(flagsType) != ECO_UNIT) {
        napi_valuetype optsType;
        NAPI_CALL(env, napi_typeof(env, argv[0], &optsType));
        if (optsType == napi_object) {
            napi_value given;
            if (napi_get_named_property(env, argv[0], "flags", &given) == napi_ok) {
                napi_valuetype givenType;
                NAPI_CALL(env, napi_typeof(env, given, &givenType));
                if (givenType != napi_undefined) {
                    flags = buildFromJs(env, flagsType, given, /*flagsRoot=*/true,
                                        "Problem with the flags given to your Elm program on initialization.\n\n");
                    // Refused before anything started (PORT_007), so init may be called again, as on the JS
                    // backend, whose message this is.
                    if (flags == nullptr) return nullptr;
                }
            }
        }
    }

    {
        napi_value keepaliveName;
        NAPI_CALL(env, napi_create_string_utf8(env, "eco_keepalive",
                                               NAPI_AUTO_LENGTH,
                                               &keepaliveName));
        NAPI_CALL(env, napi_create_threadsafe_function(
                           env, nullptr, nullptr, keepaliveName,
                           /*max_queue=*/0, /*initial_thread_count=*/1,
                           nullptr, nullptr, nullptr, keepaliveTrampoline,
                           &g_keepalive));
        eco_set_idle_hook(ecoActivity, nullptr);
    }

    const int started = eco_app_start(0, nullptr, flags);
    if (flags) eco_value_unref(flags);   // the runtime took its own reference
    if (started != 0) {
        // No eco thread exists to call the hook or the TSFN, so both can go here; otherwise the referenced
        // keepalive would hold Node's event loop for good.
        eco_set_idle_hook(nullptr, nullptr);
        napi_release_threadsafe_function(g_keepalive, napi_tsfn_release);
        g_keepalive = nullptr;
        if (started == ECO_APP_ERR_BAD_FLAGS) {
            // Refused before anything started (PORT_007), so init may be called again, as on the JS backend,
            // whose message this is.
            napi_throw_error(env, nullptr, eco_last_error());
            return nullptr;
        }
        g_startFailed = true;
        napi_throw_error(env, nullptr, "eco: app failed to start");
        return nullptr;
    }
    g_inited = true;

    napi_value app;
    NAPI_CALL(env, napi_create_object(env, &app));
    napi_value ports = buildPortsObject(env);
    if (ports == nullptr) return nullptr;
    NAPI_CALL(env, napi_set_named_property(env, app, "ports", ports));

    napi_value stopFn;
    NAPI_CALL(env, napi_create_function(env, "stop", NAPI_AUTO_LENGTH, appStop,
                                        nullptr, &stopFn));
    NAPI_CALL(env, napi_set_named_property(env, app, "stop", stopFn));

    return app;
}

}  // namespace

namespace {

// Stops the program and waits for the eco thread to finish, if `elmInit` started it, then releases
// `g_keepalive`; the cleanup hook registered for Node's environment.
//
// The program is stopped here so that the eco thread is not still running when the process's static
// destructors run.
void ecoEnvCleanup(void* /*arg*/) {
    if (g_inited) {
        eco_app_stop();
        eco_app_join();
    }
    // When the program was started, the eco thread has finished, so no `ecoActivity` call races this release.
    if (g_keepalive != nullptr) {
        napi_release_threadsafe_function(g_keepalive, napi_tsfn_release);
        g_keepalive = nullptr;
    }
}

}  // namespace

// Returns the addon's exports, `{ Elm: { <Root>: { init } } }`, where `<Root>` is `rootModuleName()`, and
// registers `ecoEnvCleanup` to run when Node's environment is torn down. Node calls this when the addon is
// loaded. Returns null, with a JavaScript exception pending, if an N-API call fails.
extern "C" napi_value napi_register_module_v1(napi_env env,
                                              napi_value /*exports*/) {
    napi_add_env_cleanup_hook(env, ecoEnvCleanup, nullptr);

    napi_value result, elm, moduleObj, initFn;
    NAPI_CALL(env, napi_create_object(env, &result));
    NAPI_CALL(env, napi_create_object(env, &elm));
    NAPI_CALL(env, napi_create_object(env, &moduleObj));
    NAPI_CALL(env, napi_create_function(env, "init", NAPI_AUTO_LENGTH, elmInit,
                                        nullptr, &initFn));
    NAPI_CALL(env, napi_set_named_property(env, moduleObj, "init", initFn));
    NAPI_CALL(env, napi_set_named_property(env, elm, rootModuleName(),
                                           moduleObj));
    NAPI_CALL(env, napi_set_named_property(env, result, "Elm", elm));
    return result;
}
