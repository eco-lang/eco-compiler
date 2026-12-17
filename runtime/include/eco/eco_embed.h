// A program compiled by Eco can be linked into another application as a library, and this header is the C
// interface through which that application, the host, runs it. `eco/eco_embed.hpp` is a C++20 layer over it.
//
// An Elm program runs on one thread, the eco thread, which is the only thread that runs Elm code. `eco_app_start`
// creates that thread and starts the program on it. The host reaches the program's values only through these
// functions: it reads a value through a cursor (`eco_value`) and hands one in as an owned value it built
// (`eco_builder`), both typed by the program's own types (plans/native-port-values.md).
//
// The functions fall into groups. The application functions start the one program a process may run, ask it to
// stop, wait for it to finish and report its exit code, and let the host learn when the program is busy. The
// port functions are the host's end of the program's Elm ports: an incoming port takes a value from the host as
// a message to the program, and an outgoing port hands the host each value the program sends on it. What they do
// is stated by `Elm::Platform::PortRuntime`, whose host API they wrap. The value functions read, keep and build
// values.
//
// A port is resolved once with `eco_port_get` into an `eco_port` handle that stays valid for the life of the
// process.
//
// An outgoing port's subscriber runs on the eco thread while the program is paused at the port. The cursor it is
// given reads the Elm value in place, valid for the call; it may keep the value with `eco_value_retain`. No garbage
// collection runs during the call, except inside the calls of a direct builder (`eco_builder_new_direct`), after
// which earlier cursors are stale and fresh ones come from `eco_callback_payload` and pins. A callback should return
// promptly: the program waits for it.
//
// A port whose payload type is `Bytes` also takes a buffer the host lends (`eco_port_send_buffer`) or an emit: a
// function the host supplies fills the payload, straight into the Elm heap when the emit is made inside an
// outgoing callback.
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

// A value the host keeps past a callback, or builds: a copy outside the program's heap (see "Values" below).
typedef struct eco_owned_value eco_owned_value;

// A host function that takes back memory lent to `eco_port_send_buffer`, `eco_put_bytes_lent` or
// `eco_put_string_utf16_lent`, called once with the `ctx` given there.
typedef void (*eco_port_release)(void* ctx);

// ---- Application lifecycle ----

// Starts the program on a new eco thread with a 64 MiB stack, and returns once it has started.
//
// For a `Platform.worker` program, "started" means the effects of its `init` have been dispatched, as
// `Elm::Platform::PlatformRuntime::setReadyHook` describes. For any other program, and for a worker that
// returns before that point, it means the program's `main` has returned. Until `eco_app_stop` is called,
// the program's event loop is kept from returning when it runs out of work, so that it can wait for the host
// to send it something.
//
// `argc` and `argv` are recorded but not used: the program reads the host process's own command line
// (`System`'s `args`). `argv` must stay valid until the program has finished. `flags` is the program's flags, an owned value of the type
// `eco_flags_type()` returns, or NULL for none. It is borrowed: the runtime takes its own reference on success.
// No flags are `()` for a `()` flags type, `Nothing` for a Maybe and JSON null for a `Json.Value`; flags given
// to a program whose flags type is `()`, or that takes no host flags (`ECO_TYPE_NONE`), are ignored.
//
// Returns 0 once the program has started, `ECO_APP_ERR_ALREADY_STARTED` if it has been started before in
// this process, `ECO_APP_ERR_BAD_FLAGS` if `flags` is of another type than the program's flags type (or NULL
// where flags are needed), and `ECO_APP_ERR_THREAD` if the thread could not be created. Bad flags are found
// before anything starts, on the calling thread, with the reason in `eco_last_error`, and the call does not
// count: the host may call again with other flags. A call that fails with `ECO_APP_ERR_THREAD` counts, so no
// later call can start a program.
int eco_app_start(int argc, char** argv, const eco_owned_value* flags);

// The result of `eco_app_start` when it has already been called in this process.
#define ECO_APP_ERR_ALREADY_STARTED 1
// Reserved: no function returns this code, and its value is kept so that no other result reuses it.
#define ECO_APP_ERR_FLAGS_UNSUPPORTED 2
// The result of `eco_app_start` when the eco thread could not be created.
#define ECO_APP_ERR_THREAD 3
// The result of `eco_app_start` when the flags are not of the program's flags type.
#define ECO_APP_ERR_BAD_FLAGS 4

// Returns the reason for the last refusal on the calling thread: flags `eco_app_start` rejected, a value a send
// rejected, a read or a build that failed. The text is valid until the next refusal on this thread, and empty if
// there has been none.
const char* eco_last_error(void);

// Asks the program to stop, and returns without waiting for it.
//
// Once `eco_app_start` has returned 0, this asks the event loop to return, as
// `Elm::Platform::Scheduler::requestStop` describes, and stops keeping it from returning when it runs out of
// work. A call before `eco_app_start`, and every call after the first, does nothing. Must not be called while
// `eco_app_start` is in progress on another thread. May be called from any other thread, and from an outgoing
// port's callback (it only sets a flag and briefly takes the scheduler's lock, as a send does), but not from the
// idle hook, which may run with the scheduler's lock held.
void eco_app_stop(void);

// Called after `eco_app_start` has returned, waits for the eco thread to finish, and returns the program's
// exit code: the code last recorded by `eco_set_exit_code`, or 0 if none was.
//
// Returns -1 if `eco_app_start` has not been called. Once the thread has been waited for, a later call
// returns the same code at once. If `eco_app_start` failed with `ECO_APP_ERR_THREAD`, it returns 0. Must not be
// called on the eco thread, which would be waiting for itself.
int eco_app_join(void);

// Sets the idle hook, a function called with `user` and whether the program is busy (1) or idle (0), so that a
// host can keep itself running while the program has work in progress and not while it only waits for input.
//
// When it is called, and what busy means, is as `Elm::Platform::Scheduler::ActivityHook` describes; the hold
// that `eco_app_start` takes to keep the event loop up does not count as busy. It is called on the eco thread,
// possibly with the scheduler's lock held, so it must not call `eco_app_stop` or a port send, all of which
// call into the scheduler. `user` is kept.
//
// Must be called before `eco_app_start` and not changed after. A later call has no effect if the program was
// started without a hook, and races the eco thread if it was started with one. A null `cb` sets no hook.
void eco_set_idle_hook(void (*cb)(int busy, void* user), void* user);

// Returns 1 if the program holds work that counts as busy, such as a port payload it has not handled yet, a timer
// or a request in flight, and 0 otherwise. Unlike the idle hook's last report, it is current when called: a port
// send counts from the moment the send returns. Work the eco thread is running
// without a hold is not counted; the idle hook reports it. May be called from any thread once `eco_app_start` has
// returned 0, and returns 0 before then; must not be called while `eco_app_start` is in progress.
int eco_app_is_busy(void);

// ---- Port handles ----

// A port's registry entry and handle: made by the first `eco_port_get` that names the port, or by the program's
// registration of it, and valid for the rest of the process. A handle may be had before the program starts, and
// before its port is registered.
typedef struct eco_port eco_port;

// A port's kind, as `eco_port_kind` returns it. A port is unregistered until the program registers it, which
// happens as the program starts. (Breaking change: these replaced the JSON and bytes kinds, and `ECO_PORT_OUT` is
// 2, which was `ECO_PORT_IN_BYTES`.)
#define ECO_PORT_UNREGISTERED 0
#define ECO_PORT_IN 1
#define ECO_PORT_OUT 2

// Returns the handle of the port named `name`, or NULL if `name` is NULL.
eco_port* eco_port_get(const char* name);
// Returns the kind of `port`, an `ECO_PORT_*` value, or -1 if it is NULL.
int eco_port_kind(const eco_port* port);
// Returns the name of `port`, valid for the rest of the process, or NULL if it is NULL.
const char* eco_port_get_name(const eco_port* port);

// A host function called once with a subscriber's `user` pointer when no delivery can reach the subscriber any
// more, with no lock of the port registry held.
typedef void (*eco_destroy_fn)(void* user);

// What a fill function returns to send nothing.
#define ECO_FILL_CANCEL ((size_t)-1)

// A host function that writes at most `capacity` bytes to `out` and returns how many it wrote, or
// `ECO_FILL_CANCEL` to send nothing. `out` may be NULL when `capacity` is 0.
typedef size_t (*eco_bytes_fill)(uint8_t* out, size_t capacity, void* user);

// The results of `eco_port_emit`.
#define ECO_EMIT_QUEUED 0       // The payload is queued.
#define ECO_EMIT_NOT_A_PORT 1   // A NULL argument, a capacity over 4 GiB, or not an incoming port of type Bytes.
#define ECO_EMIT_CANCELLED 2    // The fill function returned ECO_FILL_CANCEL.
#define ECO_EMIT_OVERRUN 3      // The fill function returned more than the capacity; nothing is sent.
#define ECO_EMIT_NESTED 4       // Called from inside a fill function.
#define ECO_EMIT_NO_MEMORY 5    // A buffer could not be allocated.

// Queues the `length` bytes at `data` for `port`, an incoming port whose payload type is `Bytes`, to be delivered
// to the program on the eco thread. With a `release` function the buffer is lent: the host keeps it valid and
// unchanged until `release(ctx)` is called, once. A large payload (8 KiB by default) is never copied: the program's
// Bytes value reads the host's buffer, and `release` comes when the program no longer holds it, as for
// `eco_put_bytes_lent`; a small one is copied at delivery and released then; one that is dropped (the port went
// away, the program stopped) is released then. With a NULL `release` the bytes are copied before this returns.
// Returns 0 if queued and 1 if `port` is not such a port, `data` is NULL with a nonzero `length`, or the program
// has stopped; `release` is then not called.
int eco_port_send_buffer(eco_port* port, const uint8_t* data, size_t length, eco_port_release release, void* ctx);

// Calls `fill` once, with `user`, to write a payload of at most `capacity` bytes, and queues what it wrote for
// `port`, an incoming port whose payload type is `Bytes`, to be delivered to the program on the eco thread. May be
// called from any thread but the idle hook's.
//
// Called inside an outgoing callback, on the eco thread, `fill` writes straight into a new Bytes value in the
// program's heap, so the payload is never copied. Called anywhere else, or when the heap cannot supply the
// memory without a garbage collection, `fill` writes into a buffer that the eco thread copies into the heap.
//
// The port is checked before `fill` is called: `fill` is not called when the result is `ECO_EMIT_NOT_A_PORT`,
// `ECO_EMIT_NESTED` or `ECO_EMIT_NO_MEMORY`, so a refused emit consumes nothing the host would have read into
// it. There are three exceptions, after which what `fill` wrote is dropped: the program stopped between the
// check and the queueing (`ECO_EMIT_NOT_A_PORT`); a short fill inside a callback found neither heap nor
// malloc memory for its copy (`ECO_EMIT_NO_MEMORY`); and a test-only heap reset.
int eco_port_emit(eco_port* port, size_t capacity, eco_bytes_fill fill, void* user);

// ---- Introspection ----
//
// A port counts once the program has registered it; a name known only from `eco_port_get` does not.

// Returns the number of registered ports.
int eco_port_count(void);
// Returns the name of the `i`th port registered, counting from 0, or NULL if `i` is out of range. The string stays
// valid for the rest of the process.
const char* eco_port_name(int i);
// Returns 1 if `port` names a registered incoming port, 0 if it names a registered outgoing one, and -1 otherwise.
int eco_port_is_incoming(const char* port);

// ---- Values (plans/native-port-values.md) ----
//
// An Elm value is read through a cursor, `eco_value`, and kept past a callback as an owned value: a copy outside
// the program's heap, in the heap's own layout, refcounted, immutable and safe to read on any thread.
//
// A cursor is *borrowed* when it reads the program's heap: it is given to an outgoing port's subscriber and valid
// only during that delivery, on the eco thread, and only until the next collection (which only a direct build may
// cause). Every read checks this and refuses a cursor that is no longer valid (`ECO_VALUE_EXPIRED`,
// `ECO_VALUE_STALE`) rather than read stale memory. A cursor is *owned* when it reads an owned value, and is
// valid while the owned value is.
//
// Conventions. Value reads that return a value (`eco_value_int`, `eco_value_kind`, `eco_value_count`, ...) return
// 0, NULL or `ECO_TYPE_NONE` on failure and set the calling thread's last value status (`eco_last_value_status`)
// and `eco_last_error`; on success they set it to `ECO_VALUE_OK`. Value navigation (`eco_value_at`,
// `eco_value_field`, `eco_value_just`, `eco_value_dynamic`) returns an `ECO_VALUE_*` code, `ECO_VALUE_OK` (0) on
// success. Every name parameter has a NUL-terminated form and a (pointer, length) `_n` form.

// A type id in the program's type graph.
typedef uint32_t eco_type;
#define ECO_TYPE_NONE 0xFFFFFFFFu

// A cursor at a value: 64 bytes, copyable, never allocating.
typedef struct eco_value { uint64_t w[8]; } eco_value;
// (`eco_owned_value`, a refcounted value outside the program's heap, is declared at the top.)
// The state of a walk over the elements of a List, Array, Dict, Set, or a JSON array or object.
typedef struct eco_iter eco_iter;

// What a value or a type is.
enum {
    ECO_INT = 1, ECO_FLOAT, ECO_CHAR, ECO_BOOL, ECO_UNIT, ECO_STRING, ECO_BYTES, ECO_LIST, ECO_ARRAY, ECO_TUPLE,
    ECO_RECORD, ECO_MAYBE, ECO_CUSTOM, ECO_DICT, ECO_SET, ECO_JSON, ECO_DYNAMIC, ECO_OPAQUE
};
// What a `Json.Value` is, when `eco_value_kind` is `ECO_JSON`.
enum {
    ECO_JSON_NULL = 64, ECO_JSON_BOOL, ECO_JSON_INT, ECO_JSON_FLOAT, ECO_JSON_STRING, ECO_JSON_ARRAY,
    ECO_JSON_OBJECT
};

#define ECO_VALUE_OK 0
#define ECO_VALUE_EXPIRED 1          // its delivery has returned, or this is not the eco thread
#define ECO_VALUE_STALE 2            // a collection has run since it was made
#define ECO_VALUE_NOT_PINNABLE 3     // a synthetic Json.Value node, which has no word of its own
#define ECO_VALUE_WRONG_KIND 4       // a read of the wrong kind (eco_value_int on a String, ...)
#define ECO_VALUE_NO_SUCH_FIELD 5    // no such field or constructor
#define ECO_VALUE_OUT_OF_RANGE 6     // eco_value_at past the end
#define ECO_VALUE_NOTHING 7          // eco_value_just on Nothing (not an error)
#define ECO_VALUE_NOT_IN_CALLBACK 8  // eco_callback_payload / eco_value_pin outside a delivery

// ---- Types ----
// Usable once the program's type graph is known: in an embedded program from the first call (the library registers
// its graph when it is loaded); elsewhere once the program has started.

// The number of types; type ids are 0 to count - 1.
uint32_t eco_type_count(void);
// A count that changes whenever a different type graph is registered (only tests swap graphs), so a cache keyed by
// type id can tell two graphs apart.
uint32_t eco_type_generation(void);
// The kind of a type, one of the `ECO_*` kinds, or 0 for an invalid id.
int eco_type_kind(eco_type t);
// The qualified name of a custom type ("Module.Name"), or NULL for a structural type.
const char* eco_type_name(eco_type t);
// Writes the printed type (as `Dynamic.typeName` gives it: "List Int", "{ a : Int }") to `out`, at most `cap`
// bytes including a terminating NUL, and returns its full length.
size_t eco_type_print(eco_type t, char* out, size_t cap);
// The type whose printed text is `printed`, or `ECO_TYPE_NONE`.
eco_type eco_type_lookup(const char* printed);
eco_type eco_type_lookup_n(const char* printed, size_t n);
// A type's arguments: a custom type's, a List's element, a tuple's elements.
uint32_t eco_type_arg_count(eco_type t);
eco_type eco_type_arg(eco_type t, uint32_t i);
// A record type's fields, in name order.
uint32_t eco_type_field_count(eco_type t);
const char* eco_type_field_name(eco_type t, uint32_t i);
eco_type eco_type_field(eco_type t, uint32_t i);
// The index of the field `name`, for `eco_value_at`, or 0xFFFFFFFF.
uint32_t eco_type_field_index(eco_type t, const char* name);
uint32_t eco_type_field_index_n(eco_type t, const char* name, size_t n);
// A custom type's constructors, in declaration order, with their arguments.
uint32_t eco_type_ctor_count(eco_type t);
const char* eco_type_ctor_name(eco_type t, uint32_t c);
uint32_t eco_type_ctor_arity(eco_type t, uint32_t c);
eco_type eco_type_ctor_arg(eco_type t, uint32_t c, uint32_t i);
uint32_t eco_type_ctor_index(eco_type t, const char* name);
uint32_t eco_type_ctor_index_n(eco_type t, const char* name, size_t n);

// ---- Reading ----

// `ECO_VALUE_OK`, `ECO_VALUE_EXPIRED` or `ECO_VALUE_STALE`: whether `v` may be read.
int eco_value_status(const eco_value* v);
// The status the calling thread's last value read or navigation set.
int eco_last_value_status(void);
// 1 inside a delivery (an outgoing callback on the eco thread), 0 in a subscribe-time flush or elsewhere.
int eco_in_delivery(void);

// Inside a delivery only (ECO_VALUE_NOT_IN_CALLBACK elsewhere). A direct builder's calls may collect, after which
// the cursors read before are stale (ECO_VALUE_STALE); these give fresh ones.
// A fresh cursor at the delivery's payload.
int eco_callback_payload(eco_value* out);
// A handle that keeps the borrowed value `v` (fresh at the call) until the delivery returns, whatever collects.
typedef uint32_t eco_handle;
int eco_value_pin(const eco_value* v, eco_handle* out);
// A fresh cursor at the value pinned as `h`.
int eco_handle_value(eco_handle h, eco_value* out);

int eco_value_kind(const eco_value* v);
int eco_value_json_kind(const eco_value* v);
eco_type eco_value_type(const eco_value* v);
int64_t eco_value_int(const eco_value* v);
double eco_value_float(const eco_value* v);
uint32_t eco_value_char(const eco_value* v);
int eco_value_bool(const eco_value* v);
// Writes the String as UTF-8 to `out` (at most `cap` bytes, NUL-terminated when there is room) and returns its
// full UTF-8 length. An unpaired surrogate is written as U+FFFD.
size_t eco_value_string_utf8(const eco_value* v, char* out, size_t cap);
// The String's length in UTF-16 units.
size_t eco_value_string_length(const eco_value* v);
// The encodings of a segment of a String.
#define ECO_ENC_UTF16 0   // `units` are uint16_t UTF-16 code units (unpaired surrogates possible)
#define ECO_ENC_ASCII 1   // `units` are bytes below 0x80
#define ECO_ENC_UTF8 2    // `units` are UTF-8 bytes (type-table text: record keys, constructor names)
// Calls `seg` with each run of the String as it is stored, in order, without copying. A nonzero return stops the
// walk. Returns 0, or an `ECO_VALUE_*` code. `seg` must not call a direct builder.
typedef int (*eco_segment_fn)(const void* units, size_t n, int encoding, void* user);
int eco_value_string_segments(const eco_value* v, eco_segment_fn seg, void* user);
// The bytes of a Bytes value, in place: valid as the cursor is, and never to be written.
void eco_value_bytes(const eco_value* v, const uint8_t** data, size_t* len);
// The number of children: a tuple's, a record's or a constructor's arguments; an Array's, Dict's or Set's
// elements; a JSON array's or object's; a List's (counted, O(n)).
uint32_t eco_value_count(const eco_value* v);
// Child `i`: of a tuple, a record (fields in name order), a constructor, an Array (O(log n)), a JSON array or
// object (members in order).
int eco_value_at(const eco_value* v, uint32_t i, eco_value* out);
// The field `name` of a record, or member of a JSON object.
int eco_value_field(const eco_value* v, const char* name, eco_value* out);
int eco_value_field_n(const eco_value* v, const char* name, size_t n, eco_value* out);
// A constructor's name and its index in its type's declaration.
const char* eco_value_ctor_name(const eco_value* v);
uint32_t eco_value_ctor_index(const eco_value* v);
// A Maybe's payload: `ECO_VALUE_OK` with `out` set for Just, `ECO_VALUE_NOTHING` for Nothing.
int eco_value_just(const eco_value* v, eco_value* out);
// A Dynamic's payload, read at its own type.
int eco_value_dynamic(const eco_value* v, eco_value* payload);
// Walks a List, Array, Dict, Set, JSON array or JSON object. `eco_iter_next` returns 1 with the next element
// (a Dict's or JSON object's key in `elem_or_key` and value in `val`; a JSON key is a String), 0 at the end,
// and a negative `ECO_VALUE_*` code on error.
eco_iter* eco_iter_new(const eco_value* v);
int eco_iter_next(eco_iter* it, eco_value* elem_or_key, eco_value* val);
void eco_iter_free(eco_iter* it);

// An owned copy of the value: a copy if `v` is borrowed (or a part of an owned value), another reference if it is
// an owned value's root. NULL, with the reason in `eco_last_error`, if the value holds a function or snapshot
// space is exhausted.
eco_owned_value* eco_value_retain(const eco_value* v);
void eco_value_ref(eco_owned_value* o);
void eco_value_unref(eco_owned_value* o);
// A cursor at an owned value's root.
void eco_value_root(const eco_owned_value* o, eco_value* out);


// ---- Building ----
//
// A builder makes one value of a program type from its parts, checking each part against the type it expects next
// (a record field's, a constructor argument's, a list element's, ...). A snapshot builder (`eco_builder_new`) runs
// on any thread, one at a time, and writes the value into an owned value's memory as it goes. Every call returns an
// `ECO_BUILD_*` code, `ECO_BUILD_OK` (0) on success; the first failure spends the builder, and every later call
// fails with the same code. The calls that consume a builder (`eco_builder_finish`, a send) report through
// `eco_last_build_status` and `eco_last_error`.

typedef struct eco_builder eco_builder;

#define ECO_BUILD_OK 0
#define ECO_BUILD_TYPE 1             // a part did not fit the expected type
#define ECO_BUILD_EXPIRED 2          // a direct builder whose delivery has returned
#define ECO_BUILD_CANCELLED 3        // a fill returned ECO_FILL_CANCEL
#define ECO_BUILD_NO_SPACE 4         // snapshot space exhausted
#define ECO_BUILD_NOT_IN_CALLBACK 5  // a direct builder made outside a delivery (made spent)
#define ECO_BUILD_NOT_A_PORT 6       // a NULL, unregistered or outgoing port where an incoming one is needed
#define ECO_BUILD_WRONG_PORT 7       // a direct builder sent to a port other than its own
#define ECO_BUILD_OVERRUN 8          // a fill returned more than its capacity
#define ECO_BUILD_INCOMPLETE 9       // finish or send with open containers, or with no value
#define ECO_BUILD_IN_FILL 10         // a builder call from inside a fill or segment callback
#define ECO_BUILD_DIRECT_FINISH 11   // eco_builder_finish on a direct builder (send it instead)

// A snapshot builder for a value of type `t`. Never NULL but on malloc failure.
eco_builder* eco_builder_new(eco_type t);
int eco_builder_status(const eco_builder* b);
const char* eco_builder_error(const eco_builder* b);
int eco_last_build_status(void);

int eco_put_int(eco_builder* b, int64_t v);
int eco_put_float(eco_builder* b, double v);
int eco_put_char(eco_builder* b, uint32_t code_point);
int eco_put_bool(eco_builder* b, int v);
int eco_put_unit(eco_builder* b);
int eco_put_string_utf8(eco_builder* b, const char* s, size_t n);
int eco_put_string_utf16(eco_builder* b, const uint16_t* units, size_t n);
// A Bytes value, copied.
int eco_put_bytes(eco_builder* b, const uint8_t* data, size_t n);
// A Bytes value (`n` bytes) or String (`n` UTF-16 units) read in place from memory the host lends, never copied
// when it is large (8 KiB by default, the heap's large-object threshold): the program's value reads the host's
// memory for as long as the program keeps it, in the heap, in a retained value or in a value passed on. The host
// keeps the memory valid and unchanged until `release(ctx)` is called. When the call returns 0, `release` is called
// exactly once, once nothing reads the memory any more: a small value is copied, so that is at once. It is called
// on the thread that let go last: from the eco thread's event loop when that was the program (or a builder call on
// the eco thread), never inside a collection, a callback or a builder call; on a host thread when that was an
// owned value the host released there (or a builder call there). When the call refuses, `release` is never called
// and the memory stays the host's. With
// ECO_CHECK_LENT=1 in the environment the memory is hashed at the call and at the release, and a difference stops
// the process with a message. A NULL `release` lends memory that needs no release (static data, say).
int eco_put_bytes_lent(eco_builder* b, const uint8_t* data, size_t n, eco_port_release release, void* ctx);
int eco_put_string_utf16_lent(eco_builder* b, const uint16_t* units, size_t n, eco_port_release release, void* ctx);
// A Bytes value written in place by `fill` (at most `capacity` bytes; it returns how many, or ECO_FILL_CANCEL).
int eco_put_bytes_fill(eco_builder* b, size_t capacity, eco_bytes_fill fill, void* user);
// A Bytes value written by `fill` while it reads the Bytes `src`: the builder hands it valid views of both.
typedef size_t (*eco_bytes_fill_from)(const uint8_t* in, size_t in_len, uint8_t* out, size_t capacity, void* user);
int eco_put_bytes_fill_from(eco_builder* b, const eco_value* src, size_t capacity, eco_bytes_fill_from fill,
                            void* user);
// A nullary constructor.
int eco_put_ctor(eco_builder* b, const char* name);
int eco_put_ctor_n(eco_builder* b, const char* name, size_t n);
// A sub-value of the expected type, given by a cursor (fresh at the call). Into a snapshot builder it is copied,
// sharing kept within the build; into a direct builder a borrowed value is shared (no copy) and an owned one copied
// into the heap.
int eco_put_value(eco_builder* b, const eco_value* v);
// Containers, each closed by `eco_end`.
int eco_begin_list(eco_builder* b);
int eco_begin_array(eco_builder* b);
int eco_begin_tuple(eco_builder* b);
int eco_begin_record(eco_builder* b);
// Selects the record field the next part fills. Every field must be given once, in any order.
int eco_field(eco_builder* b, const char* name);
int eco_field_n(eco_builder* b, const char* name, size_t n);
// A constructor with arguments, by name or declaration index; always closed by `eco_end`.
int eco_begin_ctor(eco_builder* b, const char* name);
int eco_begin_ctor_n(eco_builder* b, const char* name, size_t n);
int eco_begin_ctor_index(eco_builder* b, uint32_t index);
int eco_put_nothing(eco_builder* b);
int eco_begin_just(eco_builder* b);
// Dict children: key, value, key, value, ... (unsorted; a key given twice keeps its last value). Set: elements.
int eco_begin_dict(eco_builder* b);
int eco_begin_set(eco_builder* b);
// A Dynamic holding a value of type `inner`, then that value and `eco_end`.
int eco_begin_dynamic(eco_builder* b, eco_type inner);
// Json.Value positions. `eco_put_int`, `_float`, `_bool` and `_string_*` are accepted there too and make the
// matching JSON node; these add null, arrays, objects and keys. An object's members are a key then a value; a key
// given twice keeps its first place and its last value, and array-index keys come first, as in JavaScript.
int eco_json_null(eco_builder* b);
int eco_json_bool(eco_builder* b, int v);
int eco_json_int(eco_builder* b, int64_t v);
int eco_json_float(eco_builder* b, double v);
int eco_json_string_utf8(eco_builder* b, const char* s, size_t n);
int eco_json_string_utf16(eco_builder* b, const uint16_t* units, size_t n);
int eco_json_begin_array(eco_builder* b);
int eco_json_begin_object(eco_builder* b);
int eco_json_key_utf8(eco_builder* b, const char* s, size_t n);
int eco_json_key_utf16(eco_builder* b, const uint16_t* units, size_t n);
int eco_end(eco_builder* b);
// The value built, as an owned value; always frees the builder. NULL on error (`eco_last_build_status`).
eco_owned_value* eco_builder_finish(eco_builder* b);
void eco_builder_free(eco_builder* b);

// ---- Value ports ----

// The type of the program's host flags, or `ECO_TYPE_NONE` if it takes none (an eco/system program). In an
// embedded program known from the first call; elsewhere once the program has registered it.
eco_type eco_flags_type(void);
// The payload type of `port`, or `ECO_TYPE_NONE` until the program registers it.
eco_type eco_port_type(const eco_port* port);
// A snapshot builder for `port`'s payload type. Never NULL but on malloc failure: for a NULL, unregistered or
// outgoing port the builder is spent with `ECO_BUILD_NOT_A_PORT`.
eco_builder* eco_builder_for_port(const eco_port* port);
// A direct builder for `port`'s payload type: it builds straight into the program's heap, with no copy, and is
// usable only inside the delivery that made it, on the eco thread. Any of its calls that allocates may collect:
// borrowed cursors read before then are stale (ECO_VALUE_STALE) and spans from them invalid, so read what you need,
// pin what you will put, then build (`eco_callback_payload`, `eco_value_pin`). Its value is sent with
// `eco_port_send_builder` to the same port (`ECO_BUILD_WRONG_PORT` otherwise), never finished
// (`ECO_BUILD_DIRECT_FINISH`); free it, if not sent, on the eco thread. Never NULL but on malloc failure: outside a
// delivery it is spent with `ECO_BUILD_NOT_IN_CALLBACK`, for a port that is not a registered incoming one with
// `ECO_BUILD_NOT_A_PORT`; once its delivery has returned, or from any other thread, every call fails with
// `ECO_BUILD_EXPIRED`. A call from inside a fill or a string segment callback fails with `ECO_BUILD_IN_FILL`.
// An Int, Float or Char built as the whole payload is queued and delivered to the port's taggers raw, never
// boxed (REP_BOX_001); a raw number put into a place of a boxed type (a type variable, a JSON value) is boxed
// there, that place's representation.
eco_builder* eco_builder_new_direct(const eco_port* port);

// A host function that receives the payloads sent on an outgoing port: a cursor at the payload, valid only during
// the call, and the `user` pointer it was subscribed with. It runs on the eco thread during a delivery, or, for
// payloads kept before the port's first subscriber, on the thread that subscribed, with an owned cursor. It may
// call the send, emit, subscription and value functions here, pins and direct builders (in a delivery only), and
// `eco_app_stop`, but not `eco_app_join`, which would wait for the eco thread itself.
typedef void (*eco_value_callback)(const eco_value* payload, void* user);

// Subscribes `cb`, called with `user`, to the values sent on the outgoing port `port`. `port` need not be
// registered yet. If the port has never had a subscriber, `cb` is first called with the payloads it kept, in
// order, on the calling thread. Subscribing the same `cb` and `user` twice makes two subscriptions. `destroy`, if
// not NULL, is called with `user` once, after the subscription is removed and no delivery can call `cb` again.
// Returns 1 if `port` or `cb` is NULL or `port` is a registered incoming port (and does not call `destroy`), and 0
// otherwise.
int eco_port_subscribe_value(eco_port* port, eco_value_callback cb, void* user, eco_destroy_fn destroy);
// Removes one subscription of `cb` with `user`, and returns 0 if there was one and 1 otherwise. `cb` may be called
// once more if a delivery is in progress on another thread.
int eco_port_unsubscribe_value(eco_port* port, eco_value_callback cb, void* user);

// Queues the owned value `value` for the incoming port `port`, to be copied into the program's heap and delivered
// on the eco thread. Consumes the caller's reference in every case. Returns 0 if queued; 1 if `port` or `value` is
// NULL, `port` is not a registered incoming port, or the program has stopped; and 2 if `value` is not of the
// port's payload type, with the reason in `eco_last_error`.
int eco_port_send_value(eco_port* port, eco_owned_value* value);
// Finishes the builder `b` and sends its value, as `eco_port_send_value`. Frees the builder in every case; a
// builder that failed, or is not finished, is refused with 2 and the reason in `eco_last_error`.
int eco_port_send_builder(eco_port* port, eco_builder* b);

#ifdef __cplusplus
}
#endif

#endif /* ECO_EMBED_H */
