// A program compiled ahead of time to an executable has nobody at the other end of its ports. So that the end-to-end
// tests that need a host can run ahead-of-time compiled too, they are built as shared libraries, and this program is
// their host. It loads the library named by its first argument, serves the ports described below, runs the Elm program
// through the embedding API (`eco/eco_embed.h`), and exits with the status described at the end of this comment.
//
//   usage: aot-port-host <program.so> [args...]
//
// It decides nothing about whether a test passes. It relays and answers, the Elm program logs what it receives, and
// whoever runs this program judges the output, which goes to this process's stdout and stderr.
//
// It links nothing of the runtime. The library holds the runtime as well as the program, so one build of this host
// serves every test: it opens the library with `dlopen` and calls the API through `api`, a table filled with `dlsym`.
// The two test headers it includes make their API calls through the same table.
//
// The ports it serves, by the names the Elm programs give them. A program need not have them all, but
// one that sends on `echoOut` must have an `echoIn`.
//
//     - `echoOut`: each value is sent back on `echoIn`. If the two ports have different types, the value is printed as
//       JSON and read back as the type of `echoIn`.
//     - `emitOut`: each payload is a request to emit Bytes on `emitIn` in one of several ways, chosen by its first byte
//       (`onEmitRequest`). To emit is to supply a function that fills the payload (`eco_port_emit`). A verdict byte
//       follows on `emitVerdict`. It is always 1 here: this host cannot see which path the runtime took for the emit,
//       and does not look at the result of most emits. The host that runs the same tests in the JIT checks both.
//     - The ports that `directharness::install` subscribes to, which test/support/DirectHarness.hpp describes.
//
// The program's flags are built from the JSON text in the environment variable `ECO_AOT_FLAGS_JSON`. If it is not set,
// the program is started without flags.
//
// The host waits until it finds that the event loop's last report was idle, which means that the program has nothing
// but the host to wait for or that its event loop has returned. It then asks the program to stop. Work that the program
// does not know of, such as a thread of this host that has yet to emit, does not keep it busy, so a test that needs
// such work must hold itself open, for instance with a timer. The event loop runs only for a `Platform.worker` program.
// Any other never reports idle, and this host then waits for ever.
//
// The exit status is 127 for wrong usage, a library that cannot be loaded, an API function it lacks or a program that
// cannot be started, 1 for flags that cannot be built, and the program's own if the program finishes.
//
// An echoed value that `echoIn` cannot take, or a `Debug.todo` that the Elm program reaches, calls `exit` with status 1
// on the eco thread. If `main` is then waiting for the program to start or to become idle, the process does not end
// with that status where the C library is glibc. The exit destroys the condition variable that `main` waits on, and
// glibc blocks there, so the process hangs. If the thread that answers an `emitOut` request of operation 6
// (`onEmitRequest`) has not been joined, the exit destroys its `std::thread` as well, which aborts the process if it
// comes first.

#include <eco/eco_embed.h>

/// Expands `X(f)` for each API function `f` that this file, the JSON driver or the direct-builder harness calls. A
/// function missing here has no slot in `EmbedApi`, so a call of it does not compile.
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
/// The API functions of the loaded library, one pointer for each name in `ECO_HOST_API`. `main` fills it in before it
/// makes any other API call. A pointer is null until then, and usable for the rest of the process, because the library
/// is never closed.
struct EmbedApi {
/// Declares the slot for the API function `f`: a pointer of the same name.
#define ECO_HOST_API_SLOT(f) decltype(&::f) f = nullptr;
    ECO_HOST_API(ECO_HOST_API_SLOT)
#undef ECO_HOST_API_SLOT
};
/// The table that every API call in this program goes through. It is written only before the Elm program starts, and
/// may be read on any thread after that.
EmbedApi api;
}  // namespace

// The two headers below call the API function `f` through these macros, which must be defined before each is included.

/// Names the API function `f` as the JSON driver calls it: its slot in `api`.
#define ECOJSON_CALL(f) (api.f)
#include "support/EcoJsonDriver.hpp"
/// Names the API function `f` as the direct-builder harness calls it: its slot in `api`.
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

/// A function that writes a payload to `out`, at most `capacity` bytes, and returns how many it wrote or `kFillCancel`.
/// It has the signature of the API's `eco_bytes_fill`. Nothing uses this name.
using Fill = size_t (*)(uint8_t* out, size_t capacity, void* user);
/// The result by which a fill function says that there is no payload after all. It is the API's `ECO_FILL_CANCEL`.
constexpr size_t kFillCancel = static_cast<size_t>(-1);

/// Guards `idle`.
std::mutex idleMutex;
/// Notified after each change of `idle`.
std::condition_variable idleChanged;
/// Whether the program was idle at the last report of the idle hook, and false before the first. Read and written with
/// `idleMutex` held.
bool idle = false;

/// Sends `payload`, a value from `echoOut`, back on `echoIn`: a copy of it if the two ports have the same type, and
/// otherwise the value of `echoIn`'s type that the payload's JSON describes.
///
/// If `echoIn` cannot take the value, prints the reason on stderr and calls `std::exit(1)`, which can hang or abort the
/// process, as the file comment says. That includes a program that has no `echoIn`. A send refused because the program
/// has stopped is ignored, and so is a payload that could not be copied. This is a subscriber, called on the eco
/// thread, and `payload` is valid only during the call.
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

// ---- The emit requests ----

/// The handle of `emitIn`, on which the results go. `main` sets it before the program starts, and it stays valid for
/// the rest of the process. It is null before then.
eco_port* emitInPort = nullptr;
/// The handle of `emitVerdict`, on which the verdicts go, set and valid as `emitInPort` is.
eco_port* emitVerdictPort = nullptr;
/// The thread of the last `emitOut` request of operation 6 (`onEmitRequest`), joined by the next request of any kind,
/// or by `main` once the program has finished. Used on the eco thread, and by `main` only after that thread has ended.
std::thread worker;

/// The bytes that `fillReversed` reads. It does not own them: they must stay valid until the emit returns.
struct Source {
    const uint8_t* data;
    size_t length;
};

/// Writes the bytes of the `Source` at `user` to `out`, last byte first, and returns how many there are. Writes nothing
/// and cancels the emit if they do not fit.
size_t fillReversed(uint8_t* out, size_t capacity, void* user) {
    const Source& src = *static_cast<const Source*>(user);
    if (src.length > capacity) return kFillCancel;
    for (size_t i = 0; i < src.length; ++i) out[i] = src.data[src.length - 1 - i];
    return src.length;
}

/// Emits the `length` bytes at `data`, reversed, on `emitIn` with room for `capacity` bytes, and returns the
/// `ECO_EMIT_*` result. No caller here looks at it. The bytes are read only during the call. May be called from any
/// thread.
int emitReversed(const uint8_t* data, size_t length, size_t capacity) {
    Source src{data, length};
    return api.eco_port_emit(emitInPort, capacity, fillReversed, &src);
}

/// Writes the one byte at `user` to `out`, which must have room for it, and returns 1.
size_t fillByte(uint8_t* out, size_t, void* user) {
    out[0] = *static_cast<const uint8_t*>(user);
    return 1;
}

/// Emits the single byte `b` on `port`. The result of the emit is ignored. May be called from any thread.
void emitByte(eco_port* port, uint8_t b) {
    api.eco_port_emit(port, 1, fillByte, &b);
}

/// Cancels the emit, writing nothing.
size_t fillCancel(uint8_t*, size_t, void*) {
    return kFillCancel;
}

/// Makes a second emit from inside the first, which the API refuses, and writes the result of that one to `out` as the
/// payload of the first. `out` must have room for one byte.
size_t fillNested(uint8_t* out, size_t, void*) {
    uint8_t zero = 0;
    out[0] = static_cast<uint8_t>(api.eco_port_emit(emitInPort, 1, fillByte, &zero));
    return 1;
}

/// Answers one request from `emitOut`: a byte that chooses the operation, then a body. The answer is a payload on
/// `emitIn` and then a verdict on `emitVerdict`, which is always 1. An empty request gets neither.
///
///     - 1: the body reversed, with a capacity half as large again as the body, plus 1.
///     - 2: the body reversed, with a capacity of four times the body, plus 64.
///     - 3: the one-byte result of an emit whose fill function cancels.
///     - 4: the one-byte result of an emit made from inside a fill function.
///     - 5: the body reversed, emitted from another thread while this call waits for it.
///     - 6: the body reversed, emitted with its verdict from another thread, which this call does not wait for.
///     - 0 and any other number: the body reversed, with a capacity of exactly its size. Operations 7 and 8 are among
///       these. In the JIT host they force the runtime to give up writing the payload in its heap, and to collect
///       before the payload is delivered, but that takes test hooks of the runtime that this host cannot reach.
///
/// First waits for the thread of an earlier operation 6. This is a subscriber, called on the eco thread, and `request`
/// is valid only during the call.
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
            // The thread may still be running when this callback has returned and `request` is no longer valid, so it
            // reads a copy of its own.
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
        default: emitReversed(body, len, len); break;
    }
    emitByte(emitVerdictPort, 1);
}

/// Records whether the program is `busy` and wakes `main`. This is the idle hook. It runs on the eco thread, perhaps
/// with the scheduler's lock held, so it must not call `eco_app_stop`, a port send or `eco_port_emit`: `main` does the
/// stopping.
void onActivity(int busy, void* /*user*/) {
    {
        std::lock_guard<std::mutex> lock(idleMutex);
        idle = (busy == 0);
    }
    idleChanged.notify_all();
}

/// Sets `slot` to the address of the function `name` in the library `lib`, a handle from `dlopen`, and returns whether
/// it was found. If not, `slot` is null and a message goes to stderr. `F` must be the function's own pointer type,
/// which nothing checks.
template <typename F>
bool bind(void* lib, const char* name, F& slot) {
    slot = reinterpret_cast<F>(dlsym(lib, name));
    if (!slot) std::fprintf(stderr, "aot-port-host: %s not found: %s\n", name, dlerror());
    return slot != nullptr;
}

} // namespace

/// Loads the library `argv[1]`, runs its program with the ports served, and returns the exit status that the file
/// comment describes.
///
/// The arguments from `argv[1]` on are passed to `eco_app_start`, which does not hand them to the program: a program
/// that asks for its command line gets this process's.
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
// Fills the slot for the API function `f`, or returns 127 from `main`.
#define ECO_HOST_API_BIND(f) if (!bind(lib, #f, api.f)) return 127;
    ECO_HOST_API(ECO_HOST_API_BIND)
#undef ECO_HOST_API_BIND

    // Before the start, so that what the program's `init` sends reaches the subscribers on the eco thread.
    api.eco_port_subscribe_value(api.eco_port_get("echoOut"), echoBounce, nullptr, nullptr);
    emitInPort = api.eco_port_get("emitIn");
    emitVerdictPort = api.eco_port_get("emitVerdict");
    api.eco_port_subscribe_value(api.eco_port_get("emitOut"), onEmitRequest, nullptr, nullptr);
    directharness::install();
    api.eco_set_idle_hook(onActivity, nullptr);

    // The flags type is known as soon as the library is loaded, so the flags can be built before the start.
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
