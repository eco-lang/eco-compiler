// A program compiled by Eco can be built as a Node.js addon, a `.node` file, and this file is what lets JavaScript load
// and drive it. The calls are those JavaScript would use on the same program compiled to JavaScript, with `stop` added:
//
//     const { Elm } = require("./main.node");
//     const app = Elm.Main.init({ flags: null });
//     app.ports.logPort.subscribe(msg => console.log(msg));
//     app.ports.onP2PSend.send({ subjectId: 1, messageId: 2 });
//     await app.stop();   // stops the program; resolves to its exit code once it has finished
//
// It is written against Node's C API, Node-API, and against the embedding interface in `eco/eco_embed.h`. Two facts
// shape it: the program and JavaScript run on different threads, and Node exits when nothing keeps its event loop
// running.
//
// The program runs on the eco thread, as `eco_app_start` describes. JavaScript runs on the thread that loaded the
// addon, called the main thread here. The state of this file is global and there is one program per process, so the
// addon is written for one Node environment: nothing here supports loading it into a second one, such as a worker
// thread's.
//
// Values are converted on the main thread, in both directions, by the program's own types. Flags and the values sent
// to incoming ports are put together part by part with an `eco_builder`, except that a `Bytes` port is lent a copy of
// the bytes. A payload of an outgoing port is kept as an owned value (`eco_owned_value`) when the program sends it,
// and converted later. Of the values, only a `Json.Value` goes through JSON text.
//
// The eco thread may not call JavaScript, so it hands work to the main thread through Node-API's thread-safe functions
// (TSFNs). A TSFN stands for a function to be run on the main thread, and any thread may queue a call to it. While a
// TSFN is referenced it keeps Node's event loop from ending, and while it is unreferenced it does not. The addon has
// two kinds:
//
// - Each subscription to an outgoing port has a TSFN of its own, unreferenced, so a subscription alone does not keep
//   the process running.
// - One keepalive TSFN, `g_keepalive`, holds the event loop while the program has something to do. It is referenced
//   when it is made and by each port send. `settleKeepalive` references or unreferences it by the state of the program.
//   That is done when the program reports itself busy or idle, when the last waiting payload has been delivered, and
//   at the end of a subscribe. Once `app.stop()` has been called nothing references it again, and it is unreferenced by
//   the time the stop completes. A failed start releases it.

/// The version of Node-API this file is written against. `node_api.h` reads it, so it must be defined before that
/// header is included.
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
// The eco thread reports busy and idle through `ecoActivity`, which records the state in `g_ecoBusy` and queues a call
// to `keepaliveTrampoline`. That call, on the main thread, references or unreferences `g_keepalive` to match the state
// it finds then. `portSend` also references it directly, so that the loop is held from the moment a value is sent
// rather than from the moment the eco thread picks it up.
//
// The last report alone does not decide, because an idle report could then let Node exit too early in two cases:
//
// - The program sends a subscriber a payload, which is queued on the subscription's unreferenced TSFN, and then reports
//   itself idle. The two calls may reach the main thread in either order. If the idle one came first and Node then
//   exited, the payload would be lost. `g_pendingDeliveries` counts the queued payloads.
// - The eco thread reports idle just before a `send`, and the report reaches the main thread after it. It would undo
//   the send's reference. `eco_app_is_busy` counts a send from the moment the send returns.

/// The keepalive TSFN. It is null until `elmInit` creates it, and again after a failed start or `ecoEnvCleanup` has
/// released it. The main thread writes it, only while no eco thread is running, and both threads read it.
napi_threadsafe_function g_keepalive = nullptr;
/// Whether the program last reported itself busy, and true until its first report. Written on the eco thread and read
/// on the main thread.
std::atomic<bool> g_ecoBusy{true};
/// Whether `app.stop()` has been called. Used on the main thread only. Once it is set, nothing references `g_keepalive`
/// again.
bool g_stopped = false;
/// Whether `elmInit` has started the program. Used on the main thread only.
bool g_inited = false;
/// The number of payloads queued on subscription TSFNs whose calls have not finished. Counted up on the thread that
/// queues, before the call is queued, and down on the main thread, or by the queuing thread if the TSFN refuses the
/// call.
std::atomic<int> g_pendingDeliveries{0};

/// References `g_keepalive` if `app.stop()` has not been called and the program last reported itself busy, is busy now
/// by `eco_app_is_busy`, or has a payload still to be delivered. Unreferences it otherwise.
///
/// Must be called on the main thread. Does nothing if `env` or `g_keepalive` is null.
void settleKeepalive(napi_env env) {
    if (env == nullptr || g_keepalive == nullptr) return;
    const bool busy = g_ecoBusy.load() || g_pendingDeliveries.load() > 0 || (g_inited && eco_app_is_busy());
    if (busy && !g_stopped)
        napi_ref_threadsafe_function(env, g_keepalive);
    else
        napi_unref_threadsafe_function(env, g_keepalive);
}

/// A guard for one call of a subscription's TSFN. Its destructor takes the call's payload off `g_pendingDeliveries`,
/// and settles the keepalive if that was the last one.
///
/// It is for the main thread. `env` may be null, and the keepalive is then left as it is. It must not be copied,
/// because the destructor of each copy would count down once more.
struct DeliveryDone {
    napi_env env;
    ~DeliveryDone() {
        if (g_pendingDeliveries.fetch_sub(1) == 1) settleKeepalive(env);
    }
};

/// Queues `payload` on the subscription TSFN `tsfn`, counted in `g_pendingDeliveries`, and returns whether it was
/// queued. If it was not, `payload` stays the caller's. May be called on any thread.
bool queueDelivery(napi_threadsafe_function tsfn, void* payload) {
    g_pendingDeliveries.fetch_add(1);
    if (napi_call_threadsafe_function(tsfn, payload, napi_tsfn_blocking) == napi_ok) return true;
    g_pendingDeliveries.fetch_sub(1);
    return false;
}

/// Tries to throw a JavaScript `Error` with Node-API's last error message for `env`, or a general message if there is
/// none. If a JavaScript exception is already pending, that exception is what propagates.
void throwLastNapiError(napi_env env) {
    const napi_extended_error_info* info = nullptr;
    napi_get_last_error_info(env, &info);
    napi_throw_error(env, nullptr,
                     info && info->error_message ? info->error_message
                                                 : "eco: N-API call failed");
}

/// Evaluates the Node-API call `call` and, if it does not return `napi_ok`, throws as `throwLastNapiError` does and
/// returns `ret` from the enclosing function.
///
/// It is a macro because it returns from its caller. It expands to a statement, and evaluates each argument at most
/// once.
#define NAPI_CALL_RET(env, call, ret)                                       \
    do {                                                                     \
        napi_status status_ = (call);                                        \
        if (status_ != napi_ok) {                                            \
            throwLastNapiError(env);                                         \
            return (ret);                                                    \
        }                                                                    \
    } while (0)

/// Does the same as `NAPI_CALL_RET`, returning a null `napi_value`, which JavaScript receives as `undefined`.
#define NAPI_CALL(env, call) NAPI_CALL_RET(env, call, nullptr)

/// The name of the program's root Elm module, as a C string that the compiler puts into the program if it was given the
/// name. The declaration is weak, so that a program without it still links, and the variable's address is then null.
extern "C" __attribute__((weak)) const char* __eco_root_module;

/// Returns the name in `__eco_root_module`, or `"Main"` if the program does not define it or it is null. The string is
/// valid while the addon stays loaded.
const char* rootModuleName() {
    return (&__eco_root_module != nullptr && __eco_root_module != nullptr)
               ? __eco_root_module
               : "Main";
}

// ---------------------------------------------------------------------------
// Values to JavaScript (main thread)
// ---------------------------------------------------------------------------
//
// The types that Elm allows in ports take the forms Elm gives them in JavaScript:
//
// - an Int or a Float is a number, so an Int beyond 2^53 may be rounded;
// - `()` and `Nothing` are `null`, and a `Just` is its payload alone, so `Just Nothing` is `null` too;
// - a List, an Array or a tuple is an array, and a record is an object;
// - a `Json.Value` is the value its JSON text stands for.
//
// The ports of a native program also carry other types:
//
// - Bytes are a `Uint8Array`;
// - a Char is a string of one code point;
// - a Set is a `Set`, and a Dict is a `Map`;
// - a value of another custom type is `{ $: "Ctor", a: [args] }`, without `a` if the constructor has no arguments;
// - a Dynamic is `{ type, value }`, where `type` is the type's text as `eco_type_print` gives it.
//
// In the functions of this section that return a `napi_value`, null means that a Node-API call failed. Not every
// failure is noticed: one inside a container is not checked for.

/// Returns `new globalThis[ctorName](arg)`, or without an argument if `arg` is null. Returns null if a Node-API call
/// fails.
napi_value newGlobal(napi_env env, const char* ctorName, napi_value arg) {
    napi_value global, ctor, out = nullptr;
    if (napi_get_global(env, &global) != napi_ok || napi_get_named_property(env, global, ctorName, &ctor) != napi_ok)
        return nullptr;
    if (napi_new_instance(env, ctor, arg ? 1 : 0, arg ? &arg : nullptr, &out) != napi_ok) return nullptr;
    return out;
}

/// Appends the UTF-16 code units of the String or JSON string at `v` to `out`. Appends nothing if `v` is neither.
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

/// Returns the JavaScript string with the UTF-16 code units `s`, or null on failure.
napi_value jsString(napi_env env, const std::u16string& s) {
    napi_value out = nullptr;
    napi_create_string_utf16(env, s.data(), s.size(), &out);
    return out;
}

/// Returns JavaScript's `null`.
napi_value jsNull(napi_env env) {
    napi_value out = nullptr;
    napi_get_null(env, &out);
    return out;
}

/// Converts the value at `v` to JavaScript, in the forms listed above. A value of a type that cannot be read, such as a
/// function, gives `undefined`.
///
/// `v` must be a cursor into `owner`, which must not be null. The caller keeps its reference on `owner`. A `Uint8Array`
/// in the result may read the memory of `owner`, on which it then holds a reference of its own.
napi_value toJs(napi_env env, const eco_value* v, eco_owned_value* owner);

/// Returns an array of the elements of the List, Array or Set at `v`, or, if `pairs` is set, of the `[key, value]`
/// pairs of the Dict at `v`. The array is empty if `v` cannot be walked. `owner` is as for `toJs`.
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

/// Appends the UTF-16 text `units` to `out` as a JSON string literal. Every unit outside printable ASCII is escaped, so
/// that unpaired surrogates survive `JSON.parse`.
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

/// The position a cursor is at, as a key for a hash table: the cursor's words, with those that do not describe the
/// position set to 0. Equal keys mean the same position.
struct CursorKey {
    uint64_t w[8];
    /// Returns whether all the words are equal.
    bool operator==(const CursorKey& o) const { return std::memcmp(w, o.w, sizeof w) == 0; }
};
/// The hash function for `CursorKey`, which agrees with its `==`.
struct CursorKeyHash {
    /// Returns a hash of all the words of `k`.
    size_t operator()(const CursorKey& k) const {
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint64_t x : k.w) h = (h ^ x) * 0x100000001b3ull;
        return static_cast<size_t>(h);
    }
};
/// Where the text of each JSON array and object rendered so far is in the output of `jsonText`, as an offset and a
/// length. A value that the program shares between several places can so be rendered once and copied after that. It
/// means something only together with the output string it was filled for.
using RenderedJson = std::unordered_map<CursorKey, std::pair<size_t, size_t>, CursorKeyHash>;

/// Appends the JSON text of the `Json.Value` at `v` to `out`. A number that is not finite, and anything that cannot be
/// read, is written as `null`.
///
/// `seen` must hold only what earlier calls with the same `out` put there, and `out` must not have been changed in
/// between other than by appending. The values those calls rendered must still be in place, because `seen` knows a
/// value by its position. Recurses once for each level of nesting.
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

/// Returns the JavaScript value of the `Json.Value` at `v`, or null if a Node-API call fails.
///
/// It renders the value as text and has `JSON.parse` read it, to save a Node-API call for each node of the tree.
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

/// Drops the reference on the owned value `hint` that an ArrayBuffer made by `bytesToJs` holds. It is the finalizer of
/// that buffer.
void unrefOwned(napi_env /*env*/, void* /*data*/, void* hint) {
    eco_value_unref(static_cast<eco_owned_value*>(hint));
}

/// Returns a `Uint8Array` of the Bytes value at `v`, a cursor into `owner`, or null if the array or its buffer cannot
/// be made.
///
/// The array normally reads the memory of `owner` in place, and its buffer holds a reference on `owner` until the
/// buffer is finalized. Nothing here stops JavaScript from writing to that memory through the array, though
/// `eco_value_bytes` forbids it, and the program may hold a Bytes value that reads the same memory. The bytes are
/// copied instead if Node refuses a buffer over outside memory.
napi_value bytesToJs(napi_env env, const eco_value* v, eco_owned_value* owner) {
    const uint8_t* data = nullptr;
    size_t length = 0;
    eco_value_bytes(v, &data, &length);
    napi_value buffer = nullptr;
    if (length > 0) {
        // The buffer's reference, which `unrefOwned` drops.
        eco_value_ref(owner);
        if (napi_create_external_arraybuffer(env, const_cast<uint8_t*>(data), length, unrefOwned, owner, &buffer) !=
            napi_ok) {
            eco_value_unref(owner);
            buffer = nullptr;
        }
    }
    if (buffer == nullptr) {
        // The value is empty, or the external buffer was refused.
        void* copy = nullptr;
        if (napi_create_arraybuffer(env, length, &copy, &buffer) != napi_ok) return nullptr;
        if (length > 0) std::memcpy(copy, data, length);
    }
    napi_value array = nullptr;
    napi_create_typedarray(env, napi_uint8_array, length, buffer, 0, &array);
    return array;
}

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
// What JavaScript gives is converted by the type that is expected:
//
// - an Int is a number without a fraction in the range of 64 bits, and a Float is any finite number;
// - `()` is `null`;
// - a Maybe is `null` or `undefined` for `Nothing`, and otherwise the payload of the `Just`, so `Just Nothing` cannot
//   be given;
// - a List or an Array is an array, and a tuple is an array of at least its length, whose further elements are ignored;
// - a record is an object with every field, whose other properties are ignored. A field that is `undefined` is missing;
// - a `Json.Value` is any value, taken as `JSON.stringify` sees it;
// - Bytes are a `Uint8Array`, an `ArrayBuffer` or a `DataView`;
// - a Char is a string of one code point (the second half of a surrogate pair is not checked), a Set is a `Set` or an
//   array, and a Dict is a `Map`;
// - a value of another custom type and a Dynamic have the forms `toJs` gives them. A value is refused if its
//   constructor is one that `eco_begin_ctor` cannot begin because the program does not store it.
//
// For the types Elm allows in ports, the rules and the refusal texts follow those of the decoders Elm uses for ports in
// JavaScript. They are not the same throughout. For example, those decoders accept NaN and the infinities as a Float
// and a `String` object as a String, and do not take `undefined` as `Nothing`.

/// One conversion of a JavaScript value into builder calls.
///
/// It holds the environment and the builder it is given and owns neither. Both must stay valid while it is used, and it
/// is used on the main thread. A refusal is worded for the person who wrote the JavaScript: it shows the value, what
/// was expected and, for most parts of a larger value, where the part is.
class FromJs {
public:
    /// Creates a conversion that adds its parts to `b`, which must not be null.
    FromJs(napi_env env, eco_builder* b) : env_(env), b_(b) {}

    /// Puts `v` into the builder as a value of type `t`, and returns whether it could. `flagsRoot` says that `v` is the
    /// whole of a program's flags, for which `()` accepts any value.
    ///
    /// On false the builder may hold a part of the value and is of no further use. Either `problem` gives the reason,
    /// or `threw` is true and a JavaScript exception is pending. Call it once.
    bool build(eco_type t, napi_value v, bool flagsRoot) { return go(t, v, flagsRoot); }
    /// Returns why the value was refused, or an empty text if it was not. The reference is valid while this object
    /// lives.
    const std::string& problem() const { return problem_; }
    /// Returns whether the conversion ended because a call of `Array.from`, or of `JSON.stringify` to convert a
    /// `Json.Value`, failed. The JavaScript exception is then still pending.
    bool threw() const { return threw_; }

private:
    /// Returns the JavaScript type of `v`, or `napi_undefined` if it cannot be found out.
    napi_valuetype typeOf(napi_value v) {
        napi_valuetype t = napi_undefined;
        napi_typeof(env_, v, &t);
        return t;
    }
    /// Returns whether `v` is `null` or `undefined`.
    bool isNullish(napi_value v) {
        const napi_valuetype t = typeOf(v);
        return t == napi_null || t == napi_undefined;
    }
    /// Returns whether `v` is an array.
    bool isArray(napi_value v) {
        bool is = false;
        napi_is_array(env_, v, &is);
        return is;
    }
    /// Returns whether `v` is an object that is an instance of the global constructor named `ctorName`.
    bool isInstance(napi_value v, const char* ctorName) {
        napi_value global, ctor;
        bool is = false;
        if (typeOf(v) != napi_object) return false;
        if (napi_get_global(env_, &global) != napi_ok || napi_get_named_property(env_, global, ctorName, &ctor) != napi_ok)
            return false;
        napi_instanceof(env_, v, ctor, &is);
        return is;
    }
    /// Returns the length of the array `arr`, or 0 if it is not one.
    uint32_t length(napi_value arr) {
        uint32_t n = 0;
        napi_get_array_length(env_, arr, &n);
        return n;
    }
    /// Returns element `i` of the array `arr`, which is `undefined` past the end, or null on failure. If reading it
    /// throws, the JavaScript exception is left pending.
    napi_value at(napi_value arr, uint32_t i) {
        napi_value out = nullptr;
        napi_get_element(env_, arr, i, &out);
        return out;
    }
    /// Returns the property `name` of `obj`. Returns null if `obj` is not an object or is an array, or if the property
    /// is missing or `undefined`. Also returns null if looking for the property or reading it throws, and leaves the
    /// JavaScript exception pending.
    napi_value member(napi_value obj, const char* name) {
        if (typeOf(obj) != napi_object || isArray(obj)) return nullptr;
        bool has = false;
        if (napi_has_named_property(env_, obj, name, &has) != napi_ok || !has) return nullptr;
        napi_value out = nullptr;
        napi_get_named_property(env_, obj, name, &out);
        return typeOf(out) == napi_undefined ? nullptr : out;
    }
    /// Returns the UTF-16 code units of the JavaScript string `s`.
    std::u16string units(napi_value s) {
        size_t n = 0;
        napi_get_value_string_utf16(env_, s, nullptr, 0, &n);
        std::u16string out(n, u'\0');
        napi_get_value_string_utf16(env_, s, out.data(), n + 1, &n);
        out.resize(n);
        return out;
    }
    /// Returns the JavaScript string `s` as UTF-8.
    std::string utf8(napi_value s) {
        size_t n = 0;
        napi_get_value_string_utf8(env_, s, nullptr, 0, &n);
        std::string out(n, '\0');
        napi_get_value_string_utf8(env_, s, out.data(), n + 1, &n);
        out.resize(n);
        return out;
    }
    /// Returns `Array.from(v)`: the entries of a `Map` or the elements of a `Set`. If the call fails, sets `threw_` and
    /// returns null.
    napi_value arrayFrom(napi_value v) {
        napi_value global, arrayCtor, from, out = nullptr;
        napi_get_global(env_, &global);
        napi_get_named_property(env_, global, "Array", &arrayCtor);
        napi_get_named_property(env_, arrayCtor, "from", &from);
        if (napi_call_function(env_, arrayCtor, from, 1, &v, &out) != napi_ok) threw_ = true;
        return out;
    }
    /// Returns `v` as `JSON.stringify(v, null, 4)` renders it, or `undefined` if that call fails or gives no text.
    /// If it fails, the pending JavaScript exception is cleared, even one that was pending before.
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

    /// Sets `problem_` to say that `v` was refused where `expecting` was expected, with the steps in `path_` if there
    /// are any. Always returns false. The text shown for `v` is cut after 500 bytes.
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
    /// Returns whether `rc`, the result of a builder call made for `v`, is success. If not, refuses `v` with the
    /// builder's own reason.
    bool ok(int rc, napi_value v) {
        if (rc == ECO_BUILD_OK) return true;
        return fail(v, std::string("a value the program can take: ") + eco_builder_error(b_));
    }

    /// Puts `v` as a `Json.Value`, as `JSON.stringify` sees it. So `toJSON` methods are applied, a property that is
    /// `undefined` or a function is left out, and a number that is not finite is null. A value for which
    /// `JSON.stringify` gives no text, such as `undefined`, is null. Returns false as `build` does, with `threw_` set
    /// if `JSON.stringify` threw, as it does for a BigInt.
    ///
    /// It has `JSON.stringify` make the text and reads that, to save Node-API calls for each node of the tree.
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

    /// A reader of JSON text that makes a builder call for each part of it.
    ///
    /// The text must be well formed, as the text `JSON.stringify` makes is. Malformed text is not detected and may be
    /// read past its end. The text and the builder belong to the caller and must stay valid while the reader is used.
    struct JsonTextParser {
        const char16_t* p;    ///< The next unit to read.
        const char16_t* end;  ///< The end of the text.
        eco_builder* b;       ///< Must not be null.
        int rc = ECO_BUILD_OK;  ///< The result of the last builder call.
        /// Records `r`, the result of a builder call, in `rc`, and returns whether it is success.
        bool call(int r) {
            rc = r;
            return r == ECO_BUILD_OK;
        }
        /// Reads the string literal whose opening quote is at `p`, moves `p` past its closing quote, and returns its
        /// text with the escapes replaced.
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
        /// Reads the value that starts at `p`, puts it into the builder and moves `p` past it. Stops at the first
        /// builder call that fails and returns false, with the code in `rc`.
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
                    // A number. An integer literal that fits an Int is put as an Int, and any other as a Float.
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
                    // Not `std::from_chars`, whose floating-point form is missing from some of the C++ libraries
                    // Eco is built with (libc++ in Xcode 16 and in the static musl build). `strtod` expects the
                    // decimal point of the current C locale, which must be `.` here.
                    buf[n] = '\0';
                    const double d = std::strtod(buf, nullptr);
                    return call(eco_json_float(b, d));
                }
            }
        }
    };

    /// Sets `data` and `len` to the bytes that `v`, a `Uint8Array`, an `ArrayBuffer` or a `DataView`, refers to.
    /// Returns false, leaving both as they were, for anything else. `data` may be set to null if there are no bytes.
    ///
    /// The memory is JavaScript's own, so the bytes must be used before any JavaScript runs again.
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

    /// Puts each element of the array `arr` as a value of type `elem`. Returns false as `build` does.
    bool elements(eco_type elem, napi_value arr) {
        const uint32_t n = length(arr);
        for (uint32_t i = 0; i < n; ++i) {
            path_.push_back("[" + std::to_string(i) + "]");
            if (!go(elem, at(arr, i))) return false;
            path_.pop_back();
        }
        return true;
    }

    /// Does what `build` describes for `v`, which may be a part of the whole value. On false `path_` is left as it was
    /// when the failure was found.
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
    eco_builder* b_;  ///< Not owned, and never null.
    /// The steps from the whole value towards the part being converted, for the text of a refusal. A step is `.name`
    /// for a record field, `.a[i]` for a constructor's argument, and `[i]` for an element of an array or a tuple or an
    /// entry of a Set or a Dict. The step into the value of a Dynamic is not recorded, nor whether a part of a Dict's
    /// entry is the key or the value.
    std::vector<std::string> path_;
    std::string problem_;
    bool threw_ = false;
};

/// Returns the JavaScript value `v` as an owned value of type `t`, with a reference for the caller to drop. `flagsRoot`
/// says that `v` is the whole of a program's flags.
///
/// Returns null, with a JavaScript exception pending, on failure. For a value that is refused it is an `Error` whose
/// message is `head` followed by the reason. If `FromJs::threw` is true it is the exception thrown.
///
/// An exception may also be pending when a value is returned: an array element of a Maybe type is taken as `Nothing` if
/// reading it throws.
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

/// One subscription of a JavaScript function to an outgoing port.
///
/// Its address is the `user` pointer given to `eco_port_subscribe_value`. Once it has been given there it is never
/// freed, and nor is its TSFN released here, because the eco thread may still be using them after an unsubscribe.
struct SubEntry {
    eco_port* port = nullptr;  ///< The port's handle, valid for the rest of the process. Set before the entry is used.
    napi_threadsafe_function tsfn = nullptr;  ///< Calls the subscriber on the main thread. Null until it is created.
    napi_ref fnRef = nullptr;  ///< The subscriber, by which an unsubscribe finds the entry. Deleted then.
};

/// Returns the subscriptions not yet unsubscribed, in the order they were made. The reference is to the process's one
/// such vector, valid until the process exits, and must be used on the main thread only.
std::vector<SubEntry*>& subEntries() {
    static std::vector<SubEntry*> v;
    return v;
}

/// Calls the subscriber `jsCb` with the payload `data`, converted to JavaScript, and drops the reference on `data`, an
/// `eco_owned_value` that `nodeSink` queued. It is the function a subscription's TSFN runs on the main thread.
///
/// If `env` or `jsCb` is null, as Node-API allows for a TSFN that is being torn down, or if the payload cannot be
/// converted, the subscriber is not called. An exception that the subscriber throws is not handled here, and is left
/// pending.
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

/// Queues an owned copy of `payload` for the subscriber of the `SubEntry` at `user`. It is the `eco_value_callback` of
/// every subscription, so it is called on the eco thread, and on the main thread for payloads kept before a port's
/// first subscriber.
///
/// It does not wait for the subscriber, nor for room in the queue, which is unbounded. The payload is dropped without a
/// message if `user` or its TSFN is null, if the payload cannot be kept, or if the TSFN refuses it.
void nodeSink(const eco_value* payload, void* user) {
    auto* entry = static_cast<SubEntry*>(user);
    if (entry == nullptr || entry->tsfn == nullptr) return;
    eco_owned_value* owned = eco_value_retain(payload);
    if (owned == nullptr) return;
    if (!queueDelivery(entry->tsfn, owned)) eco_value_unref(owned);
}

/// Settles the keepalive as `settleKeepalive` does. It is the function `g_keepalive` runs on the main thread, once for
/// each report `ecoActivity` queues.
///
/// It goes by the state when it runs, not when it was queued. `env` may be null, as when the TSFN is being torn down,
/// and nothing is done then.
void keepaliveTrampoline(napi_env env, napi_value /*jsCb*/, void* /*ctx*/,
                         void* /*data*/) {
    settleKeepalive(env);
}

/// Records in `g_ecoBusy` whether the program is busy, and has the main thread settle the keepalive. It is the idle
/// hook that `elmInit` installs.
///
/// It runs on the eco thread, possibly with the scheduler's lock held, as `eco_set_idle_hook` describes. So it makes no
/// call into the scheduler, and does not wait: the TSFN's queue is unbounded.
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
// `portSubscribe`, `portUnsubscribe` and `portSend` are called by JavaScript, on the main thread. Each has the
// `eco_port` handle of its port as its data pointer, and returns `undefined` if it does not throw. Most failures of a
// Node-API call in them are thrown as an `Error`.

/// Implements `ports.<name>.subscribe(fn)`: has `fn` called on the main thread with the payloads the program sends on
/// the port, converted to JavaScript, except those that `nodeSink` or `callJsTrampoline` drops. The first subscriber
/// of a port also gets the payloads that were kept for it, as `eco_port_subscribe_value` describes.
///
/// Throws a `TypeError` if `fn` is not a function. A function subscribed twice is called twice. The subscription does
/// not itself keep Node's event loop running.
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

    // Owned here until every Node-API call has succeeded, so a failure leaks neither the entry nor its TSFN.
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
        // The eco thread does not have the TSFN yet, so it can be released.
        throwLastNapiError(env);
        napi_release_threadsafe_function(entry->tsfn, napi_tsfn_release);
        return nullptr;
    }

    SubEntry* subscribed = entry.release();
    subEntries().push_back(subscribed);
    eco_port_subscribe_value(port, nodeSink, subscribed, nullptr);
    // Payloads kept for a first subscriber were queued by the call above, and must hold the loop until delivered.
    settleKeepalive(env);
    return nullptr;
}

/// Implements `ports.<name>.unsubscribe(fn)`: removes the earliest subscription of `fn` to the port, or does nothing if
/// there is none.
///
/// `fn` may still be called afterwards, with payloads that were already queued for it or that the program was sending
/// at the time.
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
        // The entry and its TSFN are leaked on purpose. A delivery in progress on the eco thread may still use both,
        // and the TSFN must not be released while another thread may call it. It is unreferenced, so it does not
        // hold the loop.
        return nullptr;
    }
    return nullptr;
}

/// Implements `ports.<name>.send(value)`: converts `value` to the port's payload type and queues it for the program. A
/// port whose payload type is `Bytes` takes a `Uint8Array`, an `ArrayBuffer` or a `DataView`, and gets a copy of the
/// bytes.
///
/// Throws an `Error` that names the port and gives the reason if `value` does not fit the payload type, or a
/// `TypeError` if the port is a `Bytes` port. Throws an `Error` if the program has stopped, or if the copy of the bytes
/// cannot be allocated. An exception that a `toJSON` method throws while a `Json.Value` is converted propagates. One
/// that a property getter throws may be lost, and the value refused with an `Error` instead. It may also be thrown
/// although the value has been sent, in the case `buildFromJs` describes.
///
/// After a successful send Node's event loop is held at least until the keepalive is next settled, unless `app.stop()`
/// has been called.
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
            // A typed array of another element type is refused.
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
        // The eco thread reads the bytes later, perhaps in place for as long as the program holds the value, and
        // JavaScript may change or drop its buffer meanwhile. So the port is lent a copy.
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
    // Not left to the idle hook, so that the loop is held before the eco thread has seen the value.
    if (g_keepalive != nullptr && !g_stopped) napi_ref_threadsafe_function(env, g_keepalive);
    return nullptr;
}

/// One `app.stop()` in progress: the wait for the eco thread and the Promise to settle after it. It is allocated by
/// `appStop`, which also frees it if the work cannot be queued. Once the work is queued, `stopComplete` frees it.
struct StopWork {
    napi_async_work work = nullptr;
    napi_deferred deferred = nullptr;
    int exitCode = 0;  ///< Set by `stopExecute`.
};

/// Waits for the eco thread to finish and records the program's exit code in the `StopWork` at `data`. It runs on a
/// worker thread of Node's, because the wait blocks.
void stopExecute(napi_env /*env*/, void* data) {
    static_cast<StopWork*>(data)->exitCode = eco_app_join();
}

/// Unreferences `g_keepalive`, resolves the Promise of the `StopWork` at `data` with the exit code, and frees the
/// `StopWork`. It runs on the main thread after `stopExecute`.
void stopComplete(napi_env env, napi_status /*status*/, void* data) {
    auto* sw = static_cast<StopWork*>(data);
    if (g_keepalive != nullptr) napi_unref_threadsafe_function(env, g_keepalive);
    napi_value code;
    if (napi_create_int32(env, sw->exitCode, &code) == napi_ok)
        napi_resolve_deferred(env, sw->deferred, code);
    napi_delete_async_work(env, sw->work);
    delete sw;
}

/// Implements `app.stop()`: asks the program to stop, and returns a Promise that resolves to the program's exit code
/// once the eco thread has finished. It does not wait, and nothing references `g_keepalive` after this call. A repeated
/// call returns another Promise, which resolves to the same code.
///
/// If a Node-API call fails it throws an `Error`, but the program has been asked to stop all the same.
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
    sw.release();  // `stopComplete` frees it.
    return promise;
}

// ---------------------------------------------------------------------------
// Elm.<RootModule>.init(opts)
// ---------------------------------------------------------------------------

/// Returns a new object with one property for each port the program has registered: an object with `send` for an
/// incoming port, or with `subscribe` and `unsubscribe` for an outgoing one. Returns null, with a JavaScript exception
/// pending, if a Node-API call fails.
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

/// Whether `elmInit` tried to start the program and failed for a reason other than its flags. `eco_app_start` cannot
/// then succeed, so later calls of `elmInit` fail at once. Used on the main thread only.
bool g_startFailed = false;

/// Implements `Elm.<Root>.init(opts)`: starts the program with `opts.flags` as its flags, and returns the app object,
/// `{ ports, stop }`.
///
/// The program is started without flags if `opts` is not an object, or if `opts.flags` is missing or `undefined`.
/// `opts` is not looked at if the program takes no flags from its host, or takes `()`.
///
/// Throws an `Error` if the flags do not fit the program's flags type, or are needed and were not given. An exception
/// that a `toJSON` method throws while a `Json.Value` is converted propagates. In these cases nothing has been started,
/// and `init` may be called again. Also throws an `Error` if an earlier call started the program, if this one fails to
/// start it, or if an earlier one failed to.
///
/// Node's event loop is held from the start until the keepalive is first settled. If a Node-API call fails after the
/// start, `init` throws and the program keeps running. One possible cause is a getter that threw while the flags were
/// read. The program may then be started all the same, without flags if it was the getter of `opts.flags`, and `init`
/// throws the getter's exception.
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

    // Stays null for no flags.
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
                    // Nothing has been started, and `g_startFailed` stays unset, so `init` may be called again.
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
    if (flags) eco_value_unref(flags);   // The runtime took a reference of its own.
    if (started != 0) {
        // This call left no eco thread that could call the hook or the TSFN, so both can go. The referenced
        // keepalive would otherwise hold Node's event loop for good.
        eco_set_idle_hook(nullptr, nullptr);
        napi_release_threadsafe_function(g_keepalive, napi_tsfn_release);
        g_keepalive = nullptr;
        if (started == ECO_APP_ERR_BAD_FLAGS) {
            // Such a call does not count as a start, so `init` may be called again.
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

/// Stops the program and waits for the eco thread to finish, if `elmInit` started it, and releases `g_keepalive`. It is
/// the cleanup hook for Node's environment, and blocks until the program has finished.
///
/// Stopping here means that the eco thread is not still running when the process's static destructors run.
void ecoEnvCleanup(void* /*arg*/) {
    if (g_inited) {
        eco_app_stop();
        eco_app_join();
    }
    // No eco thread is running now, so no `ecoActivity` call races this release.
    if (g_keepalive != nullptr) {
        napi_release_threadsafe_function(g_keepalive, napi_tsfn_release);
        g_keepalive = nullptr;
    }
}

}  // namespace

/// Returns the addon's exports, `{ Elm: { <Root>: { init } } }`, where `<Root>` is `rootModuleName()`, and registers
/// `ecoEnvCleanup` to run when Node's environment is torn down. Node calls it when it loads the addon.
///
/// Returns null, with a JavaScript exception pending, if a Node-API call fails.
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
