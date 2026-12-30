// A program compiled by Eco can be linked into another application as a library, and this header is the C interface
// through which that application, the host, runs it. `eco/eco_embed.hpp` is a C++20 layer over it.
//
// An Elm program runs on one thread, the eco thread, which is the only thread that runs Elm code. `eco_app_start`
// creates that thread and starts the program on it. A process runs at most one program, once. The host and the program
// exchange values through the program's Elm ports: an incoming port takes a value from the host as a message to the
// program, and an outgoing port hands the host each value the program sends on it. A port is resolved once, by name,
// into an `eco_port` handle that stays valid for the life of the process.
//
// Every value has a type, one of the types of the compiled program, and the host reads and builds values by those
// types. Elm values live in a heap whose garbage collector may move them, so the host does not get pointers to them. It
// gets one of these instead:
//
//     - A cursor (`eco_value`) is a position at a value or at a part of one, through which the value is read. A
//       borrowed cursor reads the program's heap in place, and is valid only for a short time. An owned cursor reads
//       an owned value.
//     - An owned value (`eco_owned_value`) is an immutable, reference-counted copy outside the program's heap, which
//       any thread may read. It is how a host keeps a value, and one way to send one.
//     - A builder (`eco_builder`) makes a value from its parts, checking each part against the type. A snapshot
//       builder makes an owned value, on any thread. A direct builder writes into the program's heap.
//
// A delivery is one call of an outgoing port's subscriber on the eco thread, while the program is paused at the port.
// The subscriber gets a borrowed cursor at the payload. No garbage collection runs during a delivery, except inside the
// calls of a direct builder (`eco_builder_new_direct`). After such a call the borrowed cursors made earlier may be
// stale, and fresh ones come from `eco_callback_payload` and from values pinned beforehand (`eco_value_pin`). The
// program waits for the subscriber, so it should return promptly.
//
// A port whose payload type is `Bytes` has two more ways in. The host can lend a buffer (`eco_port_send_buffer`), or
// emit: supply a function that fills the payload (`eco_port_emit`), which inside a delivery writes straight into the
// program's heap when the memory can be had without a collection.
//
// A host might use them like this:
//
//     eco_port* out = eco_port_get("logPort");
//     eco_port_subscribe_value(out, on_log, NULL, NULL);   // before start is fine
//     if (eco_app_start(argc, argv, NULL) != 0) return 1;
//     eco_port* in = eco_port_get("onP2PSend");
//     eco_builder* b = eco_builder_for_port(in);
//     eco_begin_record(b);
//     eco_field(b, "messageId"); eco_put_int(b, 2);
//     eco_field(b, "subjectId"); eco_put_int(b, 1);
//     eco_end(b);
//     eco_port_send_builder(in, b);
//     ...
//     eco_app_stop();
//     return eco_app_join();

#ifndef ECO_EMBED_H
#define ECO_EMBED_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// An immutable copy of an Elm value outside the program's heap, reference-counted.
///
/// `eco_value_retain` and `eco_builder_finish` return one with a reference the host owns. `eco_value_ref` adds a
/// reference and `eco_value_unref` drops one, and the value is freed with its last reference. Any thread may read it
/// and may add or drop references.
typedef struct eco_owned_value eco_owned_value;

/// A host function that takes back memory lent to `eco_port_send_buffer`, `eco_put_bytes_lent` or
/// `eco_put_string_utf16_lent`. It is called with the `ctx` given there. Those functions say when, and on which thread.
typedef void (*eco_port_release)(void* ctx);

// ---- Application lifecycle ----

/// Starts the program on a new eco thread with a 64 MiB stack, and returns once it has started.
///
/// For a `Platform.worker` program, "started" means that its `init` has run and the effects of `init` have been
/// dispatched, before its event loop starts. For any other program, and for a worker that returns before that point, it
/// means that the program has run to its end. Until `eco_app_stop` is called, the program's event loop does not return
/// merely because it has run out of work, so that the host can still send it something.
///
/// If the process exits, by a call of `exit` or a return from `main`, on a thread other than the eco thread while the
/// program is running, the exit asks the program to stop and waits for it to finish, so it can block.
///
/// `argc` and `argv` are recorded but not used: a program that asks for its arguments gets the host process's own
/// command line. `argv` must stay valid until the program has finished. `flags` is the program's flags, an owned value
/// of the type `eco_flags_type` returns, or NULL for none. The caller keeps its reference. Without flags, a program
/// whose flags type is a Maybe gets `Nothing`, and one whose flags type is `Json.Value` gets JSON null. Flags given to
/// a program whose flags type is `()`, or that takes no host flags (`ECO_TYPE_NONE`), are ignored.
///
/// Returns 0 once the program has started, `ECO_APP_ERR_ALREADY_STARTED` if a start was made before in this process,
/// `ECO_APP_ERR_BAD_FLAGS` if `flags` is not of the program's flags type, or is NULL where flags are needed, and
/// `ECO_APP_ERR_THREAD` if the thread could not be created. Bad flags are found on the calling thread before anything
/// starts, with the reason in `eco_last_error`, and that call does not count as a start: the host may call again with
/// other flags. A call that fails with `ECO_APP_ERR_THREAD` does count, so no later call can start the program.
int eco_app_start(int argc, char** argv, const eco_owned_value* flags);

/// The result of `eco_app_start` when an earlier call started the program, or failed with `ECO_APP_ERR_THREAD`.
#define ECO_APP_ERR_ALREADY_STARTED 1
/// A reserved code, which no function returns. The number is kept so that no other result uses it.
#define ECO_APP_ERR_FLAGS_UNSUPPORTED 2
/// The result of `eco_app_start` when the eco thread could not be created.
#define ECO_APP_ERR_THREAD 3
/// The result of `eco_app_start` when the flags are not of the program's flags type, or are missing.
#define ECO_APP_ERR_BAD_FLAGS 4

/// Returns the text of the calling thread's last recorded failure: flags `eco_app_start` rejected, a value a send
/// rejected, or a read or a build that failed.
///
/// A success does not clear it, and not every failure records a text: the functions that do say so. The text is empty
/// if none has been recorded on this thread. The pointer is valid until the thread's next failure, or until the thread
/// ends.
const char* eco_last_error(void);

/// Asks the program to stop, and returns without waiting for it.
///
/// The event loop returns once the work it is doing has finished, whether or not more is waiting. The request cannot be
/// withdrawn. A call before `eco_app_start` does nothing, and nor does a repeated call.
///
/// May be called from any thread, including from an outgoing port's callback, with two exceptions. While
/// `eco_app_start` is in progress no other thread may call it. The idle hook must not call it, because the hook may run
/// with a lock held that this function takes.
void eco_app_stop(void);

/// Waits for the eco thread to finish, and returns the program's exit code: the last one the program set, or 0 if it
/// set none.
///
/// Call it after `eco_app_start` has returned. Returns -1 if no start has been made, and 0 if the start failed with
/// `ECO_APP_ERR_THREAD`. Once the thread has finished and been waited for, a later call returns the same code at once.
/// Must not be called on the eco thread, which would wait for itself.
int eco_app_join(void);

/// Sets the idle hook: `cb` is called with 1 when the program becomes busy and 0 when it becomes idle, and with `user`.
/// A host can use it to keep itself running while the program has work in progress, and not while it only waits for
/// input.
///
/// The program is busy while the eco thread is awake, and while it sleeps with something other than the host to wait
/// for, such as a timer or a request. It is idle when it sleeps with nothing but the host to wait for, and when its
/// event loop has returned. `cb` is called only when the answer changes, and the program counts as busy to begin with,
/// so the first call reports idle.
///
/// `cb` runs on the eco thread, possibly with the scheduler's lock held. It must not call `eco_app_stop`, a port send
/// or `eco_port_emit`, which call into the scheduler. `user` is kept, and must stay valid until the program has
/// finished.
///
/// Must be called before `eco_app_start` and not after. A later call has no effect if the program was started without a
/// hook, and races with the eco thread if it was started with one. A NULL `cb` sets no hook.
void eco_set_idle_hook(void (*cb)(int busy, void* user), void* user);

/// Returns 1 if the program is waiting for, or has yet to handle, something other than the host, such as a timer, a
/// request in flight or a port payload the host has sent, and 0 otherwise.
///
/// The answer is current when the call is made, where the idle hook gives the last change: a port send counts from the
/// moment the send returns. Work that the eco thread is running and that waits for nothing is not counted here, though
/// the idle hook reports it.
///
/// May be called from any thread once `eco_app_start` has returned 0. Returns 0 before any start. While `eco_app_start`
/// is in progress no other thread may call it.
int eco_app_is_busy(void);

// ---- Port handles ----

/// The handle of a port, valid for the rest of the process on any thread.
///
/// Each name has one handle. A host may get it before the program starts and before the program has registered the
/// port, and even for a name that the program never registers. A handle is never freed.
typedef struct eco_port eco_port;

/// The kind of a port that the program has not registered. Ports are registered as the program starts.
#define ECO_PORT_UNREGISTERED 0
/// The kind of an incoming port, on which the host sends values to the program.
#define ECO_PORT_IN 1
/// The kind of an outgoing port, on which the program sends values to the host.
#define ECO_PORT_OUT 2

/// Returns the handle of the port named `name`, or NULL if `name` is NULL.
eco_port* eco_port_get(const char* name);
/// Returns the kind of `port`, an `ECO_PORT_*` value, or -1 if `port` is NULL.
int eco_port_kind(const eco_port* port);
/// Returns the name of `port`, valid for the rest of the process, or NULL if `port` is NULL.
const char* eco_port_get_name(const eco_port* port);

/// A host function that disposes of a subscriber's `user` pointer. It is called once, when no delivery can reach the
/// subscriber any more, with no lock of the port registry held. It runs on the thread that unsubscribed, or on the eco
/// thread if a delivery was still using the subscriber then.
typedef void (*eco_destroy_fn)(void* user);

/// The result by which a fill function says that there is no payload after all.
#define ECO_FILL_CANCEL ((size_t)-1)

/// A host function that writes at most `capacity` bytes to `out` and returns how many it wrote, or `ECO_FILL_CANCEL`
/// for no payload. It is called with the `user` pointer given with it, during the call that takes it and on the same
/// thread. `out` is valid only until it returns, and may be NULL when `capacity` is 0.
typedef size_t (*eco_bytes_fill)(uint8_t* out, size_t capacity, void* user);

/// The result of `eco_port_emit` when the payload is queued.
#define ECO_EMIT_QUEUED 0
/// The result of `eco_port_emit` when the port or the fill function is NULL, the capacity is 4 GiB or more, the port is
/// not a registered incoming port of type `Bytes`, or the program has stopped.
#define ECO_EMIT_NOT_A_PORT 1
/// The result of `eco_port_emit` when the fill function returned `ECO_FILL_CANCEL`.
#define ECO_EMIT_CANCELLED 2
/// The result of `eco_port_emit` when the fill function returned more than the capacity. Nothing is sent. A runtime
/// built with heap validation aborts the process instead.
#define ECO_EMIT_OVERRUN 3
/// The result of `eco_port_emit` when it is called from inside a fill function or an `eco_segment_fn`.
#define ECO_EMIT_NESTED 4
/// The result of `eco_port_emit` when a buffer could not be allocated.
#define ECO_EMIT_NO_MEMORY 5

/// Queues the `length` bytes at `data` for `port`, an incoming port whose payload type is `Bytes`, to be delivered to
/// the program on the eco thread. `length` must be less than 4 GiB, which is not checked here. May be called from any
/// thread but not from the idle hook.
///
/// With a NULL `release` the bytes are copied before this returns. With a `release` function the buffer is lent: the
/// host must keep it valid and unchanged until `release(ctx)` is called, which happens at most once. The Bytes value of
/// a large payload (8 KiB by default) reads the host's buffer in place, and `release` comes when nothing holds the
/// value any more, as `eco_put_bytes_lent` describes. A smaller payload is copied when it is delivered, and released
/// then, on the eco thread. A payload that is dropped, because the program stopped first, is released when it is
/// dropped, also on the eco thread.
///
/// Returns 0 if the payload is queued. Returns 1 if `port` is NULL or not a registered incoming port of type `Bytes`,
/// `data` is NULL with a nonzero `length`, or the program has stopped. `release` is then not called.
int eco_port_send_buffer(eco_port* port, const uint8_t* data, size_t length, eco_port_release release, void* ctx);

/// Has `fill`, called with `user`, write a payload of at most `capacity` bytes, and queues what it wrote for `port`, an
/// incoming port whose payload type is `Bytes`, to be delivered to the program on the eco thread. May be called from
/// any thread but not from the idle hook. Returns an `ECO_EMIT_*` code.
///
/// Inside a delivery `fill` writes into a new Bytes value in the program's heap, which is then queued itself. A short
/// fill may be copied once. Called anywhere else, or when the heap cannot supply the memory without a garbage
/// collection, `fill` writes into a buffer outside the heap. The eco thread copies a small payload from there into the
/// heap, and a large one (8 KiB by default) is read in place.
///
/// `fill` is called at most once. It is not called if the arguments or the port are refused, if the emit is nested,
/// or if there is no memory for the buffer, so such a call consumes nothing that the host would have read into the
/// payload. After it has run, the payload can still be dropped in two cases besides `ECO_EMIT_CANCELLED` and
/// `ECO_EMIT_OVERRUN`: with `ECO_EMIT_NOT_A_PORT` if the program has stopped, before the call or during it, which is
/// not checked until `fill` has returned, and with `ECO_EMIT_NO_MEMORY` if there was no memory for the copy of a
/// short fill.
int eco_port_emit(eco_port* port, size_t capacity, eco_bytes_fill fill, void* user);

// ---- Introspection ----
//
// A port counts here once the program has registered it. A name known only from `eco_port_get` does not.

/// Returns the number of registered ports.
int eco_port_count(void);
/// Returns the name of the `i`th port registered, counting from 0, or NULL if `i` is out of range. The string stays
/// valid for the rest of the process.
const char* eco_port_name(int i);
/// Returns 1 if `port` is the name of a registered incoming port, 0 if it is the name of a registered outgoing port,
/// and -1 otherwise.
int eco_port_is_incoming(const char* port);

// ---- Values ----
//
// A borrowed cursor is valid only during the delivery it was made in, on the eco thread, and only until the next
// collection, which only a direct builder's call can cause there. Each read checks this and refuses a cursor that is no
// longer valid, with `ECO_VALUE_EXPIRED` or `ECO_VALUE_STALE`. An owned cursor is valid while the owned value it reads
// is alive. It holds no reference on that value, and nothing checks: the host must keep the value for as long as it
// uses the cursor. The bounds of a cursor apply to everything read in place through it, such as the memory
// `eco_value_bytes` gives.
//
// Each thread has a last value status. The functions that return what they read (`eco_value_int`, `eco_value_kind`,
// `eco_value_count` and so on) set it to `ECO_VALUE_OK` or to the reason they failed, and on failure return the zero,
// NULL or all-ones value their comments give. The functions that write a cursor to an `out` parameter, other than
// `eco_value_root`, return the status as well as setting it, and leave `out` as it was unless the status is
// `ECO_VALUE_OK`. They also refuse a NULL `out`, without setting the status. A failure other than `ECO_VALUE_NOTHING`
// that sets the status also sets `eco_last_error`. A NULL cursor reads as an expired one.
//
// A function whose name ends in `_n` takes a name or text as a pointer and a length in bytes, where its namesake takes
// a NUL-terminated string.

/// The number of a type in the program's type graph, the table of the types the compiler recorded for the program.
///
/// It is another name for `uint32_t`, so the compiler does not catch another number passed by mistake. The functions
/// that take a type accept any number and treat one that names no type as the type functions below describe.
typedef uint32_t eco_type;
/// The type id that names no type.
#define ECO_TYPE_NONE 0xFFFFFFFFu

/// A cursor: a position at a value, or at a part of one, as described under "Values".
///
/// It is a plain value. It may be copied freely, needs no release, and a copy is valid for as long as the original. Its
/// words are private to the runtime. A cursor filled with zeros is at nothing and reads as an expired one.
typedef struct eco_value { uint64_t w[8]; } eco_value;
/// A walk over the elements of a List, Array, Dict, Set, JSON array or JSON object, made by `eco_iter_new` and freed by
/// `eco_iter_free`. It is usable for as long as the cursor it was made from is valid.
typedef struct eco_iter eco_iter;

/// What a value or a type is, as `eco_value_kind` and `eco_type_kind` return it. 0 is no kind.
///
/// `ECO_CUSTOM` is a custom type that has no kind of its own here. `ECO_JSON` is a `Json.Value` or a part of one, and
/// `eco_value_json_kind` says which JSON form it has. `ECO_OPAQUE` is a type whose values a host cannot look into, such
/// as a function.
enum {
    ECO_INT = 1, ECO_FLOAT, ECO_CHAR, ECO_BOOL, ECO_UNIT, ECO_STRING, ECO_BYTES, ECO_LIST, ECO_ARRAY, ECO_TUPLE,
    ECO_RECORD, ECO_MAYBE, ECO_CUSTOM, ECO_DICT, ECO_SET, ECO_JSON, ECO_DYNAMIC, ECO_OPAQUE
};
/// What a `Json.Value`, or a part of one, is, as `eco_value_json_kind` returns it. No number here is also a kind of the
/// list above.
enum {
    ECO_JSON_NULL = 64, ECO_JSON_BOOL, ECO_JSON_INT, ECO_JSON_FLOAT, ECO_JSON_STRING, ECO_JSON_ARRAY,
    ECO_JSON_OBJECT
};

/// The status of a read that succeeded, or of a cursor that may be read.
#define ECO_VALUE_OK 0
/// The status of a borrowed cursor whose delivery has returned, or that is used on another thread than the eco thread.
#define ECO_VALUE_EXPIRED 1
/// The status of a borrowed cursor made before a collection that has since run.
#define ECO_VALUE_STALE 2
/// The status when a value cannot be pinned or retained: a part of a JSON value that the runtime makes up as it is
/// read, and so does not exist as a value of its own. Pinning an owned value, which needs no pin, gives it too.
#define ECO_VALUE_NOT_PINNABLE 3
/// The status of a read that does not fit the kind of the value, such as `eco_value_int` on a String.
/// `eco_value_retain` has a second use for it.
#define ECO_VALUE_WRONG_KIND 4
/// The status when a record or JSON object has no field of the name given.
#define ECO_VALUE_NO_SUCH_FIELD 5
/// The status when `eco_value_at` is given an index past the last child, or `eco_handle_value` an unknown handle.
#define ECO_VALUE_OUT_OF_RANGE 6
/// The status when `eco_value_just` reads `Nothing`. It is an answer, not an error.
#define ECO_VALUE_NOTHING 7
/// The status when `eco_callback_payload`, `eco_value_pin` or `eco_handle_value` is called outside a delivery.
#define ECO_VALUE_NOT_IN_CALLBACK 8

// ---- Types ----
//
// These functions work once the program's type graph is known. In an embedded program that is when the library has been
// loaded, before the program starts. Elsewhere it is once the program has started.
//
// The strings they return belong to the program's image, and are valid while it stays loaded.

/// Returns the number of types, or 0 if the type graph is not known yet. The type ids are the numbers below it.
uint32_t eco_type_count(void);
/// Returns a count that changes whenever a different type graph is registered, so that a cache keyed by type id can
/// tell two graphs apart. A process that runs one program has one graph.
uint32_t eco_type_generation(void);
/// Returns the kind of `t`, an `ECO_*` kind such as `ECO_INT`, or 0 if `t` names no type.
int eco_type_kind(eco_type t);
/// Returns the qualified name (`Module.Name`) of the custom type `t`, or NULL if `t` is not a custom type.
const char* eco_type_name(eco_type t);
/// Writes `t` as Elm source shows it, such as `List Int` or `{ a : Int }`, to `out`, and returns the length of the full
/// text without its terminating NUL.
///
/// Writes at most `cap` bytes, cutting the text short to fit, and always terminates what it writes. `out` may be NULL,
/// or `cap` 0, to ask for the length only. The text is empty if `t` names no type.
size_t eco_type_print(eco_type t, char* out, size_t cap);
/// Returns the type that `eco_type_print` prints as `printed`, spaces included, or `ECO_TYPE_NONE` if there is none. If
/// several types print the same, it is the one with the lowest id.
eco_type eco_type_lookup(const char* printed);
/// Does the same as `eco_type_lookup`, for the text of `n` bytes at `printed`.
eco_type eco_type_lookup_n(const char* printed, size_t n);
/// Returns the number of type arguments of `t`: those of a custom type, 1 for a List and the number of elements for a
/// tuple. Returns 0 for any other type, a record included.
uint32_t eco_type_arg_count(eco_type t);
/// Returns the `i`th type argument of `t`, counting from 0, or `ECO_TYPE_NONE` if there is none.
eco_type eco_type_arg(eco_type t, uint32_t i);
/// Returns the number of fields of the record type `t`, or 0 if `t` is not a record type.
uint32_t eco_type_field_count(eco_type t);
/// Returns the name of the `i`th field of the record type `t`, counting from 0 in name order, or NULL if there is none.
const char* eco_type_field_name(eco_type t, uint32_t i);
/// Returns the type of the `i`th field of the record type `t`, counting from 0 in name order, or `ECO_TYPE_NONE` if
/// there is none.
eco_type eco_type_field(eco_type t, uint32_t i);
/// Returns the index in name order of the field `name` of the record type `t`, which `eco_value_at` takes, or
/// 0xFFFFFFFF if there is none.
uint32_t eco_type_field_index(eco_type t, const char* name);
/// Does the same as `eco_type_field_index`, with the name given as the `n` bytes at `name`.
uint32_t eco_type_field_index_n(eco_type t, const char* name, size_t n);
/// Returns the number of constructors of the custom type `t`, or 0 if `t` is not a custom type. Bool counts as having
/// none.
uint32_t eco_type_ctor_count(eco_type t);
/// Returns the name of the `c`th constructor of `t`, counting from 0 in declaration order, or NULL if there is none.
const char* eco_type_ctor_name(eco_type t, uint32_t c);
/// Returns the number of arguments of the `c`th constructor of `t`, or 0 if there is no such constructor.
uint32_t eco_type_ctor_arity(eco_type t, uint32_t c);
/// Returns the type of argument `i` of the `c`th constructor of `t`, both counting from 0, or `ECO_TYPE_NONE` if there
/// is none.
eco_type eco_type_ctor_arg(eco_type t, uint32_t c, uint32_t i);
/// Returns the index in declaration order of the constructor `name` of `t`, or 0xFFFFFFFF if there is none.
uint32_t eco_type_ctor_index(eco_type t, const char* name);
/// Does the same as `eco_type_ctor_index`, with the name given as the `n` bytes at `name`.
uint32_t eco_type_ctor_index_n(eco_type t, const char* name, size_t n);

// ---- Reading ----

/// Returns whether `v` may be read: `ECO_VALUE_OK`, `ECO_VALUE_EXPIRED` or `ECO_VALUE_STALE`. Does not set the last
/// value status. For an owned cursor it is always `ECO_VALUE_OK`, even after the owned value has been freed.
int eco_value_status(const eco_value* v);
/// Returns the calling thread's last value status, an `ECO_VALUE_*` code.
int eco_last_value_status(void);
/// Returns 1 if the calling thread is inside a delivery, and 0 otherwise. The calls a new subscriber gets for payloads
/// kept before it subscribed are not deliveries.
int eco_in_delivery(void);

/// Sets `out` to a fresh cursor at the payload of the delivery in progress on this thread. It is the way back to the
/// payload after a direct builder's call has made the earlier cursors stale. Returns `ECO_VALUE_NOT_IN_CALLBACK`
/// outside a delivery.
int eco_callback_payload(eco_value* out);
/// The number of a value pinned by `eco_value_pin`.
///
/// It means something only in the delivery that pinned the value. In a later delivery the same number may name another
/// value, which nothing checks.
typedef uint32_t eco_handle;
/// Keeps the borrowed value at `v` reachable until the current delivery returns, whatever is collected, and sets `out`
/// to its handle. `v` must be fresh at the call: read, pin, then build.
///
/// Returns `ECO_VALUE_NOT_IN_CALLBACK` outside a delivery, and `ECO_VALUE_NOT_PINNABLE` for an owned value, for a part
/// of a JSON value that does not exist on its own, and for a NULL argument.
int eco_value_pin(const eco_value* v, eco_handle* out);
/// Sets `out` to a fresh cursor at the value pinned as `h` in this delivery. Returns `ECO_VALUE_NOT_IN_CALLBACK`
/// outside a delivery and `ECO_VALUE_OUT_OF_RANGE` if there is no such handle.
int eco_handle_value(eco_handle h, eco_value* out);

/// Returns the kind of the value, an `ECO_*` kind such as `ECO_INT`, or 0 on failure. It is `ECO_JSON` for every part
/// of a JSON value.
int eco_value_kind(const eco_value* v);
/// Returns which JSON form a `Json.Value`, or a part of one, has, an `ECO_JSON_*` kind, or 0 on failure.
int eco_value_json_kind(const eco_value* v);
/// Returns the type of the value, or `ECO_TYPE_NONE` on failure. A part of a JSON value has no type of its own and also
/// gives `ECO_TYPE_NONE`, with the status `ECO_VALUE_OK`.
eco_type eco_value_type(const eco_value* v);
/// Returns an Int, or a JSON integer. Returns 0 on failure.
int64_t eco_value_int(const eco_value* v);
/// Returns a Float, or a JSON number, integers included. Returns 0 on failure. An Elm Int is not accepted.
double eco_value_float(const eco_value* v);
/// Returns the code point of a Char, or 0 on failure.
uint32_t eco_value_char(const eco_value* v);
/// Returns 1 for `True` and 0 for `False`, of a Bool or a JSON boolean. Returns 0 on failure.
int eco_value_bool(const eco_value* v);
/// Writes a String, or a JSON string, to `out` as UTF-8, and returns the length in bytes of the full text without its
/// terminating NUL. An unpaired surrogate is written as U+FFFD.
///
/// Writes at most `cap` bytes, cutting the text short to fit, possibly in the middle of a character. What it writes is
/// always terminated by a NUL. `out` may be NULL, or `cap` 0, to ask for the length only. On failure returns 0 and
/// writes an empty text.
size_t eco_value_string_utf8(const eco_value* v, char* out, size_t cap);
/// Returns the length of a String, or a JSON string, in UTF-16 code units, or 0 on failure.
size_t eco_value_string_length(const eco_value* v);
/// The encoding of a segment whose units are `uint16_t` UTF-16 code units. There may be unpaired surrogates among them.
#define ECO_ENC_UTF16 0
/// The encoding of a segment whose units are bytes below 0x80.
#define ECO_ENC_ASCII 1
/// The encoding of a segment whose units are the bytes of UTF-8 text. Names from the program's types, such as a
/// record's field names read as JSON keys, have it.
#define ECO_ENC_UTF8 2
/// A host function that receives one run of a String: the `n` units at `units`, in the encoding `encoding`, an
/// `ECO_ENC_*` value. It returns 0 to go on and anything else to stop the walk.
///
/// `units` is valid only during the call. A direct builder or `eco_port_emit` called from here is refused.
typedef int (*eco_segment_fn)(const void* units, size_t n, int encoding, void* user);
/// Calls `seg`, with `user`, for each run of a String or a JSON string, in order. The runs of stored text are given
/// as they are stored, without converting them. A JSON string that stands for a Char is given as UTF-16. An empty
/// String gives no calls. Returns `ECO_VALUE_OK`, also when `seg` stopped the walk, or the status of the failure. A
/// NULL `seg` gives `ECO_VALUE_WRONG_KIND`, without setting the last value status.
int eco_value_string_segments(const eco_value* v, eco_segment_fn seg, void* user);
/// Sets `data` and `len` to the bytes of a Bytes value, in place. The host must not write to them, and they are valid
/// for as long as the cursor `v` is. An empty value, and a failure, give NULL and 0. `data` or `len` may be NULL if not
/// wanted.
void eco_value_bytes(const eco_value* v, const uint8_t** data, size_t* len);
/// Returns the number of children of the value, or 0 on failure: a tuple's elements, a record's fields, a constructor's
/// arguments (a Maybe has 0 or 1), the elements of a List, Array or Set, the entries of a Dict, or the elements or
/// members of a JSON array or object. It walks a List, Dict, Set or JSON value to count.
uint32_t eco_value_count(const eco_value* v);
/// Sets `out` to child `i` of the value, counting from 0: an element of a tuple, List, Array or JSON array, a field of
/// a record in name order, an argument of a constructor, or the value of a JSON object's member in order.
///
/// It walks a List or a JSON value from its start, so use an `eco_iter` to visit every element. A Dict and a Set give
/// `ECO_VALUE_WRONG_KIND`.
int eco_value_at(const eco_value* v, uint32_t i, eco_value* out);
/// Sets `out` to the field `name` of a record, or to the value of the member `name` of a JSON object. Returns
/// `ECO_VALUE_NO_SUCH_FIELD` if there is none.
int eco_value_field(const eco_value* v, const char* name, eco_value* out);
/// Does the same as `eco_value_field`, with the name given as the `n` bytes at `name`.
int eco_value_field_n(const eco_value* v, const char* name, size_t n, eco_value* out);
/// Returns the name of the constructor a custom type's value was made with, `Just` and `Nothing` included, or NULL on
/// failure. A Bool is not read as a constructor. The string is valid while the program's image stays loaded.
const char* eco_value_ctor_name(const eco_value* v);
/// Returns the index, in the declaration of its type, of the constructor a custom type's value was made with, or
/// 0xFFFFFFFF on failure.
uint32_t eco_value_ctor_index(const eco_value* v);
/// Sets `out` to the payload of a `Just`. Returns `ECO_VALUE_NOTHING`, leaving `out` as it was, for `Nothing`.
int eco_value_just(const eco_value* v, eco_value* out);
/// Sets `payload` to the value a Dynamic holds, to be read at that value's own type.
int eco_value_dynamic(const eco_value* v, eco_value* payload);
/// Starts a walk over a List, Array, Dict, Set, JSON array or JSON object, and returns it, or NULL on failure. Free it
/// with `eco_iter_free`. The walk holds no reference on an owned value, which must outlive it.
eco_iter* eco_iter_new(const eco_value* v);
/// Moves `it` to the next element. Returns 1 if there is one, 0 at the end, and the negative of an `ECO_VALUE_*` code
/// on failure, also if `it` is NULL.
///
/// `elem_or_key` is set to the element, or to the key of a Dict or JSON object, whose value goes to `val`. A JSON key
/// reads as a JSON string. `val` is left as it was for the other containers. Either may be NULL if not wanted.
int eco_iter_next(eco_iter* it, eco_value* elem_or_key, eco_value* val);
/// Frees `it`, which may be NULL.
void eco_iter_free(eco_iter* it);

/// Returns an owned value equal to the value at `v`, with a reference for the caller to drop with `eco_value_unref`.
///
/// It is a copy if `v` is borrowed, or is a part of an owned value, and another reference to the same owned value if
/// `v` is at its root. Returns NULL on failure, with the reason in `eco_last_error`. The status is
/// `ECO_VALUE_NOT_PINNABLE` for a part of a JSON value that does not exist on its own, and `ECO_VALUE_WRONG_KIND` both
/// for a value that holds a function and when the memory reserved for owned values is used up.
eco_owned_value* eco_value_retain(const eco_value* v);
/// Adds a reference to `o`. Does nothing if `o` is NULL.
void eco_value_ref(eco_owned_value* o);
/// Drops a reference to `o`, and frees the value if it was the last. Does nothing if `o` is NULL.
void eco_value_unref(eco_owned_value* o);
/// Sets `out` to a cursor at the whole of the owned value `o`, valid while the caller, or anyone else, holds a
/// reference on it. If `o` is NULL, reading `out` gives `ECO_VALUE_EXPIRED`.
void eco_value_root(const eco_owned_value* o, eco_value* out);

// ---- Building ----
//
// The calls that add a part return an `ECO_BUILD_*` code, `ECO_BUILD_OK` on success. The first failure spends the
// builder: it accepts nothing more, and every later part fails with the same code. A failed call also records its code
// for `eco_last_build_status` and its reason for `eco_last_error`. A NULL builder gives `ECO_BUILD_TYPE` and records
// nothing. A NULL name is read as an empty one.
//
// A part is checked against the type that is expected where it goes: the builder's own type at first, then a record
// field's, a constructor argument's, a list element's and so on. There are no conversions, so an Int is refused where a
// Float is expected.

/// A builder: makes one value of a type of the program from its parts.
///
/// A snapshot builder (`eco_builder_new`, `eco_builder_for_port`) writes an owned value. It may be used on any thread,
/// by one thread at a time. `eco_builder_finish` gives the value, or `eco_port_send_builder` sends it. A direct builder
/// (`eco_builder_new_direct`) writes into the program's heap and can only be sent. Finishing and sending free the
/// builder, and `eco_builder_free` frees one that is not wanted.
typedef struct eco_builder eco_builder;

/// The code of a call that succeeded.
#define ECO_BUILD_OK 0
/// The code when a part does not fit the type expected in its place, when a call does not fit the state of the build,
/// and when the builder is NULL.
#define ECO_BUILD_TYPE 1
/// The code when a direct builder is used after its delivery has returned, or outside that delivery.
#define ECO_BUILD_EXPIRED 2
/// The code when a fill function returned `ECO_FILL_CANCEL`.
#define ECO_BUILD_CANCELLED 3
/// The code when the memory reserved for owned values is used up.
#define ECO_BUILD_NO_SPACE 4
/// The code when a direct builder was made outside a delivery.
#define ECO_BUILD_NOT_IN_CALLBACK 5
/// The code when a builder was made for a NULL, unregistered or outgoing port.
#define ECO_BUILD_NOT_A_PORT 6
/// The code reserved for a direct builder sent to a port other than its own. No function returns it: the send returns
/// 2, and the text in `eco_last_error` names it.
#define ECO_BUILD_WRONG_PORT 7
/// The code when a fill function returned more than its capacity.
#define ECO_BUILD_OVERRUN 8
/// The code when a container is closed, or the build is finished or sent, with a part missing or too many parts,
/// a container still open, or other than one value built.
#define ECO_BUILD_INCOMPLETE 9
/// The code when a direct builder is used from inside a fill function or an `eco_segment_fn`. A snapshot builder does
/// not check this.
#define ECO_BUILD_IN_FILL 10
/// The code when `eco_builder_finish` is called on a direct builder, which must be sent instead.
#define ECO_BUILD_DIRECT_FINISH 11

/// Returns a snapshot builder for a value of type `t`. If `t` names no type, the builder is returned already spent,
/// with `ECO_BUILD_TYPE`.
eco_builder* eco_builder_new(eco_type t);
/// Returns the `ECO_BUILD_*` code that spent `b`, or `ECO_BUILD_OK` if it is still usable. Returns `ECO_BUILD_TYPE` if
/// `b` is NULL.
int eco_builder_status(const eco_builder* b);
/// Returns the reason `b` was spent, or an empty text if it is still usable. The pointer is valid until `b` is next
/// used or freed. If `b` is NULL, the text says that there is no builder.
const char* eco_builder_error(const eco_builder* b);
/// Returns the `ECO_BUILD_*` code of the calling thread's last build failure, or 0 if there has been none or if a
/// snapshot builder has been finished successfully since, by `eco_builder_finish` or by `eco_port_send_builder`. Adding
/// a part successfully leaves it as it was. It is meant for after `eco_builder_finish` has returned NULL, when the
/// builder is gone.
int eco_last_build_status(void);

/// Puts an Int, or a number where a `Json.Value` is expected.
int eco_put_int(eco_builder* b, int64_t v);
/// Puts a Float, or a number where a `Json.Value` is expected, NaN becoming JSON null.
int eco_put_float(eco_builder* b, double v);
/// Puts a Char. `code_point` is not checked.
int eco_put_char(eco_builder* b, uint32_t code_point);
/// Puts a Bool, `True` if `v` is not 0, or a boolean where a `Json.Value` is expected.
int eco_put_bool(eco_builder* b, int v);
/// Puts the unit value, `()`.
int eco_put_unit(eco_builder* b);
/// Puts a String, or a string where a `Json.Value` is expected, copied from the `n` bytes of UTF-8 at `s`. A NULL `s`
/// is an empty text. Invalid UTF-8 is not refused, and what it becomes is unspecified.
int eco_put_string_utf8(eco_builder* b, const char* s, size_t n);
/// Puts a String, or a string where a `Json.Value` is expected, copied from the `n` UTF-16 code units at `units`. A
/// NULL `units` is an empty text.
int eco_put_string_utf16(eco_builder* b, const uint16_t* units, size_t n);
/// Puts a Bytes value copied from the `n` bytes at `data`. A NULL `data` is an empty value.
int eco_put_bytes(eco_builder* b, const uint8_t* data, size_t n);
/// Puts a Bytes value that reads the `n` bytes at `data` in place, from memory the host lends. A NULL `data` is refused
/// unless `n` is 0. `n` must be less than 4 GiB, which is not checked.
///
/// A large value (8 KiB by default) is not copied: it reads the host's memory for as long as the program, or an owned
/// value, holds it. A smaller one is copied, which ends the lend at once. The host must keep the memory valid and
/// unchanged until `release(ctx)` is called. With `ECO_CHECK_LENT=1` in the environment the memory is hashed at this
/// call and at the release, and a difference aborts the process with a message. A NULL `release` lends memory that
/// needs no release, such as static data.
///
/// If this returns 0, `release` is called at most once, after nothing reads the memory any more. It runs on the thread
/// that let go last. On the eco thread it is put off to the event loop or, for memory that the program still holds when
/// it ends, to the teardown of its heap, so it never runs inside a collection, a callback or a builder call. If the
/// last hold on the memory is a value sent but not delivered when the program stops, `release` may never be called. On
/// a host thread it runs at once, inside the call that let go, which may be this one.
///
/// If this fails, the memory stays the host's and `release` is not called, with one exception: in a record with no
/// field selected by `eco_field`, the call fails and `release` may be called all the same.
int eco_put_bytes_lent(eco_builder* b, const uint8_t* data, size_t n, eco_port_release release, void* ctx);
/// Puts a String, or a string where a `Json.Value` is expected, that reads the `n` UTF-16 code units at `units` in
/// place. The memory is lent as `eco_put_bytes_lent` describes. A NULL `units` is refused unless `n` is 0.
int eco_put_string_utf16_lent(eco_builder* b, const uint16_t* units, size_t n, eco_port_release release, void* ctx);
/// Puts a Bytes value that `fill`, called with `user`, writes in place: at most `capacity` bytes. If it returns
/// `ECO_FILL_CANCEL` or more than `capacity`, the call fails and the builder is spent. A NULL `fill` is refused.
/// `fill` is not called where a value of another type is expected. It may be called where no value is expected, such
/// as in a record with no field selected by `eco_field`, and the build then fails, at this call or a later one.
int eco_put_bytes_fill(eco_builder* b, size_t capacity, eco_bytes_fill fill, void* user);
/// A host function that writes at most `capacity` bytes to `out`, computed from the `in_len` bytes at `in`, and returns
/// as an `eco_bytes_fill` does. Both pointers are valid only until it returns, and `in` may be NULL when `in_len` is 0.
typedef size_t (*eco_bytes_fill_from)(const uint8_t* in, size_t in_len, uint8_t* out, size_t capacity, void* user);
/// Puts a Bytes value that `fill`, called with `user`, writes in place while it reads the Bytes value at `src`. `src`
/// must be valid at the call. It is otherwise as `eco_put_bytes_fill`. In a direct build this is the way to read one
/// Bytes value while writing another, because allocating the new one may move the old, and `fill` is given both where
/// they then are.
int eco_put_bytes_fill_from(eco_builder* b, const eco_value* src, size_t capacity, eco_bytes_fill_from fill,
                            void* user);
/// Puts the constructor `name` of the custom type expected here. It must be one that takes no arguments.
int eco_put_ctor(eco_builder* b, const char* name);
/// Does the same as `eco_put_ctor`, with the name given as the `n` bytes at `name`.
int eco_put_ctor_n(eco_builder* b, const char* name, size_t n);
/// Puts the value at `v`, which must be valid at the call and of the type expected here.
///
/// A snapshot builder copies it. A value that is put more than once, or is shared between values put, is copied once
/// if no collection runs between the puts. A direct builder shares a borrowed value without copying it, and copies an
/// owned one into the program's heap. A part of a JSON value that does not exist on its own is refused.
int eco_put_value(eco_builder* b, const eco_value* v);
/// Begins a List, whose elements follow. Each `eco_begin_*` call is closed by `eco_end`.
int eco_begin_list(eco_builder* b);
/// Begins an Array, whose elements follow.
int eco_begin_array(eco_builder* b);
/// Begins a tuple, whose elements follow in order.
int eco_begin_tuple(eco_builder* b);
/// Begins a record. Each of its fields follows, in any order, as an `eco_field` and then the field's value. Every field
/// must be given, once.
int eco_begin_record(eco_builder* b);
/// Selects the field `name` of the record being built, for the next part to fill.
int eco_field(eco_builder* b, const char* name);
/// Does the same as `eco_field`, with the name given as the `n` bytes at `name`.
int eco_field_n(eco_builder* b, const char* name, size_t n);
/// Begins the constructor `name` of the custom type expected here, whose arguments follow. A constructor without
/// arguments is refused: `eco_put_ctor` puts one.
///
/// A type with one constructor of one argument may be stored by the program as that argument alone, which the type
/// functions do not show. Its constructor can be begun like any other. If the program stores the type so, the argument
/// can also be put without it, but whether it does can change from one build to the next.
int eco_begin_ctor(eco_builder* b, const char* name);
/// Does the same as `eco_begin_ctor`, with the name given as the `n` bytes at `name`.
int eco_begin_ctor_n(eco_builder* b, const char* name, size_t n);
/// Does the same as `eco_begin_ctor`, with the constructor given by its index in its type's declaration.
int eco_begin_ctor_index(eco_builder* b, uint32_t index);
/// Puts `Nothing`.
int eco_put_nothing(eco_builder* b);
/// Begins a `Just`, whose payload follows.
int eco_begin_just(eco_builder* b);
/// Begins a Dict, whose entries follow in any order, each a key and then its value. A key given twice keeps its last
/// value.
int eco_begin_dict(eco_builder* b);
/// Begins a Set, whose elements follow in any order. A repeated element counts once.
int eco_begin_set(eco_builder* b);
/// Begins a Dynamic, whose one value, of type `inner`, follows. A type that holds functions is refused.
int eco_begin_dynamic(eco_builder* b, eco_type inner);

// ---- JSON ----
//
// The `eco_json_*` calls that put a value or begin a container are accepted only where a `Json.Value` is expected.

/// Puts JSON null.
int eco_json_null(eco_builder* b);
/// Puts a JSON boolean, true if `v` is not 0.
int eco_json_bool(eco_builder* b, int v);
/// Puts `v` as a JSON number.
int eco_json_int(eco_builder* b, int64_t v);
/// Puts `v` as a JSON number, or null if it is NaN.
int eco_json_float(eco_builder* b, double v);
/// Puts a JSON string copied from the `n` bytes of UTF-8 at `s`, read as `eco_put_string_utf8` reads them.
int eco_json_string_utf8(eco_builder* b, const char* s, size_t n);
/// Puts a JSON string copied from the `n` UTF-16 code units at `units`. A NULL `units` is an empty text.
int eco_json_string_utf16(eco_builder* b, const uint16_t* units, size_t n);
/// Begins a JSON array, whose elements follow. `eco_end` closes it.
int eco_json_begin_array(eco_builder* b);
/// Begins a JSON object, whose members follow, each a key and then its value. `eco_end` closes it.
///
/// The members are ordered as in JavaScript: keys that are array indexes come first, in ascending order, and the rest
/// in the order given. A key given twice keeps its first place and its last value.
int eco_json_begin_object(eco_builder* b);
/// Gives the key of the next member of a JSON object, copied from the `n` bytes of UTF-8 at `s`. A NULL `s` is an empty
/// key.
int eco_json_key_utf8(eco_builder* b, const char* s, size_t n);
/// Gives the key of the next member of a JSON object, copied from the `n` UTF-16 code units at `units`. A NULL `units`
/// is an empty key.
int eco_json_key_utf16(eco_builder* b, const uint16_t* units, size_t n);
/// Closes the container that was begun last and is still open. Returns `ECO_BUILD_INCOMPLETE`, which spends the
/// builder, if it lacks a part or holds too many.
int eco_end(eco_builder* b);
/// Returns the value that the snapshot builder `b` has built, with a reference for the caller to drop, and frees `b` in
/// every case. Returns NULL on failure, with the reason in `eco_last_build_status` and `eco_last_error`. A NULL `b`
/// gives NULL and records nothing.
eco_owned_value* eco_builder_finish(eco_builder* b);
/// Frees `b`, which may be NULL, with what it has built. A direct builder must be freed on the eco thread.
void eco_builder_free(eco_builder* b);

// ---- Value ports ----

/// Returns the type of the flags the program takes from its host, or `ECO_TYPE_NONE` if it takes none, as an eco/system
/// program does. In an embedded program it is known before the start. Elsewhere it is known once the program has
/// registered it.
eco_type eco_flags_type(void);
/// Returns the payload type of `port`, or `ECO_TYPE_NONE` if `port` is NULL or not registered yet.
eco_type eco_port_type(const eco_port* port);
/// Returns a snapshot builder for a value of `port`'s payload type. If `port` is not a registered incoming port, the
/// builder is returned already spent, with `ECO_BUILD_NOT_A_PORT`.
eco_builder* eco_builder_for_port(const eco_port* port);
/// Returns a direct builder for a value of `port`'s payload type: one that writes straight into the program's heap, so
/// that the value is not copied when it is sent. Send it to the same port with `eco_port_send_builder`.
///
/// It may be used only inside the delivery that made it, on the eco thread. Any of its calls that allocates may
/// collect. Borrowed cursors made before then are stale, and memory read in place through them is invalid. So read what
/// is needed, pin what will be put (`eco_value_pin`), and then build.
///
/// If `port` is not a registered incoming port, the builder is returned already spent, with `ECO_BUILD_NOT_A_PORT`, and
/// outside a delivery with `ECO_BUILD_NOT_IN_CALLBACK`. A builder still held when its delivery returns is spent with
/// `ECO_BUILD_EXPIRED`, and must still be freed, on the eco thread.
eco_builder* eco_builder_new_direct(const eco_port* port);

/// A host function that receives the payloads sent on an outgoing port, each as a cursor valid only during the call,
/// with the `user` pointer it was subscribed with.
///
/// Normally each call is a delivery, on the eco thread, with a borrowed cursor. For payloads kept before the port's
/// first subscriber it is called on the thread that subscribed, with an owned cursor.
///
/// It may call the send, emit, subscription and value functions here, `eco_app_stop`, and, in a delivery, the pin
/// functions and a direct builder. It must not call `eco_app_join`, which on the eco thread would wait for itself.
typedef void (*eco_value_callback)(const eco_value* payload, void* user);

/// Subscribes `cb`, called with `user`, to the values sent on the outgoing port `port`, which need not be registered
/// yet.
///
/// A port keeps the values sent on it until it has its first subscriber. One that cannot be kept, for instance because
/// the memory reserved for owned values is used up, is dropped with a message on stderr. The first subscriber is first
/// called with those kept, in order, on the calling thread, before this returns. Once a port has had a subscriber, a
/// value sent while it has none is dropped. Subscribing the same `cb` and `user` twice makes two subscriptions. `user`
/// is kept until the subscription ends.
///
/// `destroy`, if not NULL, is called with `user` once, after the subscription has been removed and no delivery can call
/// `cb` for it again. A subscription that is never removed is never destroyed.
///
/// Returns 0, or 1 without subscribing or calling `destroy` if `port` or `cb` is NULL or `port` is a registered
/// incoming port.
int eco_port_subscribe_value(eco_port* port, eco_value_callback cb, void* user, eco_destroy_fn destroy);
/// Removes one subscription of `cb` with `user` from `port`. Returns 0 if there was one, and 1 otherwise.
///
/// If the port is delivering a value at the time, `cb` may still be called with that value afterwards. This holds on
/// another thread, and also in another subscriber of the same port.
int eco_port_unsubscribe_value(eco_port* port, eco_value_callback cb, void* user);

/// Queues the owned value `value` for the incoming port `port`, to be copied into the program's heap and delivered on
/// the eco thread. Takes over the caller's reference in every case. May be called from any thread but not from the idle
/// hook.
///
/// Returns 0 if the value is queued. Returns 1 if `port` or `value` is NULL, `port` is not a registered incoming port,
/// or the program has stopped. Returns 2 if `value` is not of the port's payload type, with the reason in
/// `eco_last_error`.
int eco_port_send_value(eco_port* port, eco_owned_value* value);
/// Finishes the builder `b` and sends its value on the incoming port `port`. Frees `b` in every case. A direct builder
/// is sent from inside its delivery. A snapshot builder may be sent from any thread but not from the idle hook.
///
/// Returns 0 if the value is queued. Returns 1 if `port` or `b` is NULL, `port` is not a registered incoming port, `b`
/// is a snapshot builder made for a port that was not one, or the program has stopped. Returns 2, with the reason in
/// `eco_last_error`, if `b` has failed or is not complete, if its value is not of the port's payload type, or if it is
/// a direct builder made for another port.
int eco_port_send_builder(eco_port* port, eco_builder* b);

#ifdef __cplusplus
}
#endif

#endif /* ECO_EMBED_H */
