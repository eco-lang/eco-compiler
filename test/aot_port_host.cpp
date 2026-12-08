// aot_port_host.cpp — the port host of the AOT E2E runner (aot_e2e_main.cpp).
//
//   usage: aot-port-host <program.so> [args...]
//
// A standalone executable has no host at the other end of its ports, so a test that
// talks to the harness through ports is lowered to a shared library instead, and this
// program runs it through the embedding API (runtime/include/eco/eco_embed.h). It gives
// the program the generic port echo of the JIT harness (ElmE2ETestBase.hpp
// installPortEchoBounce): every value sent out through `echoOut` is sent back in through
// `echoIn`, kept as it is when the two ports have the same type and otherwise through the
// JSON a JS host would see (the test JSON driver, test/support/EcoJsonDriver.hpp). The
// library is loaded with dlopen, so one host serves every test, and every API function
// is reached through a table filled with dlsym.
//
// It also serves PortBytesEmitTest's emit harness (plans/native-bytes-ports-2.md §4 step 5) through the
// port-handle, value and emit functions: every `emitOut` request is answered on `emitIn` and
// `emitVerdict` as the JIT harness answers it. This host cannot see the runtime's emit counters, so its
// verdict is always 1, and ops 7 and 8, which need the runtime's test hooks, are served as op 0.
//
// The program is started with `args` as its command line, and with flags built from the JSON in
// ECO_AOT_FLAGS_JSON if that is set (a stress program's StressFlags), else none. When its event
// loop reports idle (eco_set_idle_hook: nothing left to do but wait for the host), the
// host stops it, waits for it, and exits with the program's exit code. A program's
// output goes to this process's stdout and stderr, which the runner captures.

#include <eco/eco_embed.h>

// The functions this host and the JSON driver call, each bound with dlsym from the program's library.
#define ECO_HOST_API(X)                                                                                              \
    X(eco_app_start) X(eco_app_stop) X(eco_app_join) X(eco_set_idle_hook) X(eco_port_get) X(eco_port_type)         \
    X(eco_port_send_value) X(eco_port_subscribe_value) X(eco_port_emit) X(eco_value_retain) X(eco_value_unref)     \
    X(eco_value_root) X(eco_value_bytes) X(eco_flags_type) X(eco_begin_array) X(eco_begin_ctor) X(eco_begin_dict)  \
    X(eco_begin_dynamic) X(eco_begin_just) X(eco_begin_list) X(eco_begin_record) X(eco_begin_set)                  \
    X(eco_begin_tuple) X(eco_builder_error) X(eco_builder_finish) X(eco_builder_free) X(eco_builder_new) X(eco_end) \
    X(eco_field) X(eco_iter_free) X(eco_iter_new) X(eco_iter_next) X(eco_json_begin_array)                         \
    X(eco_json_begin_object) X(eco_json_bool) X(eco_json_float) X(eco_json_int) X(eco_json_key_utf16)              \
    X(eco_json_null) X(eco_json_string_utf16) X(eco_last_error) X(eco_put_bool) X(eco_put_char) X(eco_put_ctor)    \
    X(eco_put_float) X(eco_put_int) X(eco_put_nothing) X(eco_put_string_utf16) X(eco_put_unit) X(eco_type_arg)     \
    X(eco_type_arg_count) X(eco_type_ctor_arg) X(eco_type_ctor_arity) X(eco_type_ctor_index) X(eco_type_field)      \
    X(eco_type_field_count) X(eco_type_field_name) X(eco_type_kind) X(eco_type_lookup) X(eco_type_name)            \
    X(eco_type_print) X(eco_value_at) X(eco_value_bool) X(eco_value_char) X(eco_value_count) X(eco_value_ctor_name) \
    X(eco_value_dynamic) X(eco_value_float) X(eco_value_int) X(eco_value_json_kind) X(eco_value_just)              \
    X(eco_value_kind) X(eco_value_string_segments) X(eco_value_type) X(eco_callback_payload) X(eco_value_field)     \
    X(eco_value_pin) X(eco_handle_value) X(eco_builder_new_direct) X(eco_put_value) X(eco_put_bytes_fill_from)     \
    X(eco_put_string_utf8) X(eco_port_send_builder) X(eco_value_status) X(eco_value_string_utf8)                  \
    X(eco_put_bytes_lent) X(eco_port_send_buffer) X(eco_builder_for_port) X(eco_put_string_utf16_lent)

namespace {
struct EmbedApi {
#define ECO_HOST_API_SLOT(f) decltype(&::f) f = nullptr;
    ECO_HOST_API(ECO_HOST_API_SLOT)
#undef ECO_HOST_API_SLOT
};
EmbedApi api;
}  // namespace

#define ECOJSON_CALL(f) (api.f)
#include "support/EcoJsonDriver.hpp"
#define ECOH_CALL(f) (api.f)
#include "support/DirectHarness.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dlfcn.h>

namespace {

using Fill = size_t (*)(uint8_t* out, size_t capacity, void* user);
constexpr size_t kFillCancel = static_cast<size_t>(-1);

std::mutex idleMutex;
std::condition_variable idleChanged;
bool idle = false;

// Runs on the eco thread. A value `echoIn` refuses ends the program as the JS backend's port does: the message
// on stderr and exit status 1.
void echoBounce(const eco_value* payload, void* /*user*/) {
    eco_port* in = api.eco_port_get("echoIn");
    const eco_type want = api.eco_port_type(in);
    eco_owned_value* value = nullptr;
    if (api.eco_value_type(payload) == want) {
        value = api.eco_value_retain(payload);
    } else {
        std::string error;
        value = ecojson::fromJson(want, ecojson::toJson(payload), &error, {"echoIn"});
        if (!value) {
            std::fprintf(stderr, "%s\n", error.c_str());
            std::fflush(stderr);
            std::exit(1);
        }
    }
    if (api.eco_port_send_value(in, value) == 2) {
        std::fprintf(stderr, "%s\n", api.eco_last_error());
        std::fflush(stderr);
        std::exit(1);
    }
}

// ---- PortBytesEmitTest's emit harness ----

eco_port* emitInPort = nullptr;
eco_port* emitVerdictPort = nullptr;
std::thread worker;  // The thread of the last op 5 or 6, joined by the next request.

struct Source {
    const uint8_t* data;
    size_t length;
};

// Writes the source's bytes reversed.
size_t fillReversed(uint8_t* out, size_t capacity, void* user) {
    const Source& src = *static_cast<const Source*>(user);
    if (src.length > capacity) return kFillCancel;
    for (size_t i = 0; i < src.length; ++i) out[i] = src.data[src.length - 1 - i];
    return src.length;
}

int emitReversed(const uint8_t* data, size_t length, size_t capacity) {
    Source src{data, length};
    return api.eco_port_emit(emitInPort, capacity, fillReversed, &src);
}

size_t fillByte(uint8_t* out, size_t, void* user) {
    out[0] = *static_cast<const uint8_t*>(user);
    return 1;
}

void emitByte(eco_port* port, uint8_t b) {
    api.eco_port_emit(port, 1, fillByte, &b);
}

size_t fillCancel(uint8_t*, size_t, void*) {
    return kFillCancel;
}

size_t fillNested(uint8_t* out, size_t, void*) {
    uint8_t zero = 0;
    out[0] = static_cast<uint8_t>(api.eco_port_emit(emitInPort, 1, fillByte, &zero));
    return 1;
}

void onEmitRequest(const eco_value* request, void*) {
    if (worker.joinable()) worker.join();
    const uint8_t* all = nullptr;
    size_t size = 0;
    api.eco_value_bytes(request, &all, &size);
    if (size == 0) return;
    const int op = all[0];
    const uint8_t* body = all + 1;
    const size_t len = size - 1;
    switch (op) {
        case 1: emitReversed(body, len, len + len / 2 + 1); break;
        case 2: emitReversed(body, len, 4 * len + 64); break;
        case 3: emitByte(emitInPort, static_cast<uint8_t>(api.eco_port_emit(emitInPort, len, fillCancel, nullptr))); break;
        case 4: api.eco_port_emit(emitInPort, 1, fillNested, nullptr); break;
        case 5: {
            std::vector<uint8_t> copy(body, body + len);
            std::thread t([&] { emitReversed(copy.data(), copy.size(), copy.size()); });
            t.join();
            break;
        }
        case 6: {
            // The result and the verdict come from the thread, after this callback, from a retained copy.
            eco_owned_value* owned = api.eco_value_retain(request);
            worker = std::thread([owned] {
                eco_value root;
                api.eco_value_root(owned, &root);
                const uint8_t* b = nullptr;
                size_t n = 0;
                api.eco_value_bytes(&root, &b, &n);
                emitReversed(b + 1, n - 1, n - 1);
                api.eco_value_unref(owned);
                emitByte(emitVerdictPort, 1);
            });
            return;
        }
        default: emitReversed(body, len, len); break;  // 0, and 7 and 8 without the runtime's hooks
    }
    emitByte(emitVerdictPort, 1);
}

// Runs on the eco thread, maybe with the scheduler's lock held: it only records the state.
void onActivity(int busy, void* /*user*/) {
    {
        std::lock_guard<std::mutex> lock(idleMutex);
        idle = (busy == 0);
    }
    idleChanged.notify_all();
}

template <typename F>
bool bind(void* lib, const char* name, F& slot) {
    slot = reinterpret_cast<F>(dlsym(lib, name));
    if (!slot) std::fprintf(stderr, "aot-port-host: %s not found: %s\n", name, dlerror());
    return slot != nullptr;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: aot-port-host <program.so> [args...]\n");
        return 127;
    }
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL);
    if (!lib) {
        std::fprintf(stderr, "aot-port-host: dlopen %s: %s\n", argv[1], dlerror());
        return 127;
    }
#define ECO_HOST_API_BIND(f) if (!bind(lib, #f, api.f)) return 127;
    ECO_HOST_API(ECO_HOST_API_BIND)
#undef ECO_HOST_API_BIND

    // Before the start: the program's init command may already send on `echoOut`.
    api.eco_port_subscribe_value(api.eco_port_get("echoOut"), echoBounce, nullptr, nullptr);
    emitInPort = api.eco_port_get("emitIn");
    emitVerdictPort = api.eco_port_get("emitVerdict");
    api.eco_port_subscribe_value(api.eco_port_get("emitOut"), onEmitRequest, nullptr, nullptr);
    directharness::install();
    api.eco_set_idle_hook(onActivity, nullptr);

    // The flags, built by the program's flags type, which the library knows before it starts.
    eco_owned_value* flags = nullptr;
    if (const char* json = std::getenv("ECO_AOT_FLAGS_JSON")) {
        std::string error;
        flags = ecojson::fromJson(api.eco_flags_type(), json, &error);
        if (!flags) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
    }
    const int rc = api.eco_app_start(argc - 1, argv + 1, flags);
    if (flags) api.eco_value_unref(flags);
    if (rc != 0) {
        std::fprintf(stderr, "aot-port-host: eco_app_start failed (%d): %s\n", rc, api.eco_last_error());
        return 127;
    }
    {
        std::unique_lock<std::mutex> lock(idleMutex);
        idleChanged.wait(lock, [] { return idle; });
    }
    api.eco_app_stop();
    const int code = api.eco_app_join();
    if (worker.joinable()) worker.join();
    std::fflush(stdout);
    std::fflush(stderr);
    return code;
}
