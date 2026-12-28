// A host program that embeds an Elm program reads the values the Elm program sends it, but it cannot be given pointers
// to them: the collector moves objects, and a host's frames are not scanned for roots. The host gets cursors instead,
// and this component is what a cursor is and how one is read. It is the C++ side of the value functions of
// `eco_embed.h`, which defines what a host sees: borrowed and owned cursors, deliveries, pins, owned values and
// builders.
//
// A cursor, `Rep` here and `eco_value` in C, holds the word it is at with its slot kind and type, and what is needed to
// tell whether that word is still good. There are two kinds:
//
//   - A borrowed cursor is at a value in the Elm heap. It records the delivery it was made in and the heap's epoch, a
//     number that changes whenever a collection begins. Every read compares both with the present and refuses the
//     cursor if either differs. This makes it safe to hand out a word that nothing roots.
//   - An owned cursor is at a value in a snapshot (SnapshotSpace.hpp), which never moves. It holds no reference on the
//     snapshot, and nothing checks that the snapshot is still alive.
//
// A cursor is read in one of two ways. One at a `Json.Value` or at a part of one is read through `json::Node`
// (JsonMapping.hpp), and any other by its type (TypeGraph.hpp). A cursor at a whole `Json.Value` can be a typed cursor,
// and one at a part of one is a JSON cursor. Many such parts have no `Json.Value` word that could stand for them alone,
// because the value is a typed Elm value read as JSON. Here a *synthetic node* is any JSON cursor whose node is not a
// `json::Node::Src::Word`. Of the parts that are JSON, that is every one but a plain array or object, so it includes
// every number and string reached inside a JSON value. It can be read like any other but cannot be pinned or retained.
//
// A pin is how a host keeps its place across a collection. `DeliveryFrame` is a rooted table of the payload and the
// values pinned in one delivery, from which fresh cursors are made.
//
// The functions of the type graph that a host reads and builds by are here too, and so are the declarations of the
// builder functions, which EcoBuilder.cpp defines.
//
// The C functions are thin wrappers over the functions here, written once in `eco_value_api.inc` and compiled twice:
// weak in the runtime library and strong in the embedding library. On Windows only the runtime library has them.

#ifndef ECO_EMBED_ECO_VALUE_HPP
#define ECO_EMBED_ECO_VALUE_HPP

#include "../allocator/JsonMapping.hpp"
#include "../allocator/SnapshotSpace.hpp"
#include "../allocator/TypeGraph.hpp"
#include "../allocator/RootedSlots.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct eco_port;
struct eco_builder;

namespace Elm::embedapi {

// ---- Deliveries ----------------------------------------------------------------------------------------------
//
// A delivery is a call of a host with an outgoing payload when the program sends it, on the eco thread. The calls that
// give a new subscriber the payloads kept for it are not deliveries. A delivery that is not nested in another gets an
// id of its own, never 0. A nested one has the id of the outer one, so a cursor borrowed in the inner one is not
// refused as expired until the outer one ends.

/// Returns the id of the delivery running on the calling thread, or 0 if there is none.
uint64_t currentDelivery();

/// Marks the calling thread as inside a delivery, from construction until destruction.
///
/// The outermost scope on a thread takes a new delivery id, and an inner one keeps the id it finds. Scopes must nest,
/// and each must be destroyed on the thread that made it.
class DeliveryScope {
public:
    /// Begins a delivery, or continues the one in progress on this thread.
    DeliveryScope();
    ~DeliveryScope();
    DeliveryScope(const DeliveryScope&) = delete;
    DeliveryScope& operator=(const DeliveryScope&) = delete;

private:
    uint64_t saved_;  // The id to go back to, 0 for the outermost scope.
};

/// What one delivery holds for the host: the payload, the values the host pinned, and direct builders it made.
///
/// It is the calling thread's `currentFrame` while it exists, except while a later one does. It does not open the
/// delivery, which a `DeliveryScope` does. Frames nest, and only the innermost is current, so in an inner delivery a
/// handle from an outer one may name another value, or none. The calling thread must have a heap, and the frame must
/// be used and destroyed on that thread.
///
/// The payload and the pinned values are roots until the frame is destroyed. The destructor also spends the direct
/// builders still listed, as `expireBuilders` does.
class DeliveryFrame {
public:
    /// Makes a frame for a delivery of `payload`, which must be current, on `port`, and makes it the current one.
    /// The pointer `port` is kept, but the frame itself never reads through it.
    DeliveryFrame(eco_port* port, tg::Slot payload);
    ~DeliveryFrame();
    DeliveryFrame(const DeliveryFrame&) = delete;
    DeliveryFrame& operator=(const DeliveryFrame&) = delete;

    /// Spends every direct builder listed, as `expireDirect` does, and empties the list. The builders are not freed.
    void expireBuilders();

    eco_port* port;  ///< The port the payload was sent on. Not owned.
    /// The values, rooted. Entry 0 is the payload, and each later one a pinned value, whose handle is its index.
    alloc::RootedElems table;
    /// The type of each entry of `table`, or `dyn::kJsonAny` for the word of a part of a `Json.Value`.
    std::vector<uint32_t> types;
    /// The direct builders that were usable when made in this delivery, until they are freed or expired. Not owned:
    /// `builderFree` takes a builder out.
    std::vector<eco_builder*> builders;
    DeliveryFrame* outer;  ///< The frame that was current before this one, or null. Outlives this one.
};

/// Returns the innermost delivery frame of the calling thread, or null if there is none. It is valid until its delivery
/// returns.
DeliveryFrame* currentFrame();

/// Returns the epoch of the calling thread's heap, or 0 if the thread has none.
///
/// The top 16 bits are the low bits of the heap generation, which a heap reset changes, and the rest count the
/// collections the heap has begun. While the epoch of one heap stays the same, no collection of it has begun.
uint64_t currentEpoch();

// ---- Cursors -------------------------------------------------------------------------------------------------

/// A cursor: a position at an Elm value or at a part of one. It has the size of `eco_value`, which the C functions cast
/// to it.
///
/// It is plain data that owns nothing, and a copy is valid for as long as the original. The comment of each member
/// gives its word in `eco_value`. By default a cursor is at nothing and `validity` finds it expired.
///
/// For a typed cursor, `bits`, `kind` and `type` are the slot it is at. For a JSON cursor, `src` and `nodeKind` are
/// those of the `json::Node` it stands for, and the other members hold what a read makes a node from.
struct Rep {
    /// w0: the bits of the slot. In a JSON cursor, for a `Src::Word`, the word; for a `Src::Scalar`, the number's bits,
    /// or the word, text address or code point of a string.
    uint64_t bits = 0;
    uint32_t kind = 0;                      ///< w1: the slot kind: 0 a heap word, 1 a raw Int, 2 Float, 3 Char.
    uint32_t type = tg::kNoType;            ///< w1: the type id. `tg::kNoType` if `bits` is not a typed slot.
    /// w2: the snapshot an owned cursor reads, or null for a borrowed one. Holds no reference.
    snapshot::Snapshot* owner = nullptr;
    uint8_t mode = 0;                       ///< w3: a `Mode`.
    uint8_t src = 0;                        ///< w3: a `json::Node::Src`.
    uint8_t nodeKind = 0;                   ///< w3: a `json::NodeKind`.
    uint8_t just = 0;                       ///< w3: `json::Node::just`.
    uint8_t strForm = 0;                    ///< w3: the `json::Str::Form` of a JSON string.
    uint8_t boolean = 0;                    ///< w3: the value of a JSON boolean.
    uint16_t pad = 0;
    /// w4: the bits of `json::Node::slot2`, the second slot of a `MaybeBox` or `DictPair`.
    uint64_t bits2 = 0;
    uint32_t kind2 = 0;                     ///< w5: its slot kind.
    uint32_t type2 = tg::kNoType;           ///< w5: its type id.
    uint64_t epoch = 0;                     ///< w6: the heap epoch it was made in, or that of its parent if borrowed.
    uint64_t delivery = 0;                  ///< w7: the delivery it was made in, if borrowed.
};
static_assert(sizeof(Rep) == 64, "eco_value is 64 bytes");

/// How a cursor is read. A cursor at a whole `Json.Value` may be `Typed`, with that type.
enum Mode : uint8_t { Typed = 0, JsonNode = 1 };

/// Returns a borrowed cursor at `s`, which must be current. It is valid in the current delivery until the next
/// collection. Made outside a delivery it is expired from the start.
Rep borrowed(tg::Slot s);
/// Returns an owned cursor at `s`, a value in the snapshot `owner`, which must not be null. The cursor takes no
/// reference, so it is good only while somebody else holds one.
Rep owned(snapshot::Snapshot* owner, tg::Slot s);

/// How a read of a cursor went. The numbers are those of the `ECO_VALUE_*` codes that hosts see, and nothing checks
/// that the two agree. `Nothing` is an answer and not a failure.
enum Status : int { Ok = 0, Expired = 1, Stale = 2, NotPinnable = 3, WrongKind = 4, NoSuchField = 5,
                    OutOfRange = 6, Nothing = 7, NotInCallback = 8 };

/// Returns whether `r` may be read by the calling thread now: `Ok`, `Expired` or `Stale`. Does not set the last status.
///
/// An owned cursor is always `Ok`, even if its snapshot has been freed.
Status validity(const Rep& r);

/// Sets the calling thread's last value status to `s`. If `s` is not `Ok` and `what` is not null, also sets its last
/// error text to `what`, which is copied.
void setStatus(Status s, const char* what = nullptr);
/// Returns the calling thread's last value status, a `Status`.
int lastStatus();

/// Returns the calling thread's last error text, the one `eco_last_error` gives, for reading or replacing. The port
/// functions write it too. The reference is valid until the thread ends.
std::string& lastErrorText();

// ---- The type graph, for hosts ----
//
// Each of these does the work of a C function of `eco_embed.h`, whose comment is its contract. They accept any number
// as a type. A `const char*` that one returns belongs to the type graph, and is valid for as long as the graph's
// strings are.

/// Returns the kind of the type `t`, an `ECO_*` kind such as `ECO_INT`, or 0 if `t` names no type (`eco_type_kind`).
int typeKind(uint32_t t);
/// Returns the number of constructors of the custom type `t`, or 0 for any other type (`eco_type_ctor_count`).
uint32_t typeCtorCount(uint32_t t);
/// Returns the name of constructor `c` of `t`, or null if there is none (`eco_type_ctor_name`).
///
/// Constructors are numbered as declared, here and in the functions below, except in one case. Where the graph does not
/// record the place of the constructor without fields of a `Nullable` type, that constructor is numbered 1, as in
/// Maybe. It records it only if that constructor's word is a null-cons word (Heap.hpp).
const char* typeCtorName(uint32_t t, uint32_t c);
/// Returns the number of arguments of constructor `c` of `t`, or 0 if there is none (`eco_type_ctor_arity`).
uint32_t typeCtorArity(uint32_t t, uint32_t c);
/// Returns the type of argument `i` of constructor `c` of `t`, or `tg::kNoType` if there is none
/// (`eco_type_ctor_arg`).
uint32_t typeCtorArg(uint32_t t, uint32_t c, uint32_t i);
/// Returns the number of the constructor `name` of `t`, or 0xFFFFFFFF if there is none or `name` is null
/// (`eco_type_ctor_index`).
uint32_t ctorIndexByName(uint32_t t, const char* name);
/// Returns the number of fields of the record type `t`, or 0 for any other type (`eco_type_field_count`).
uint32_t typeFieldCount(uint32_t t);
/// Returns the name of field `i` of the record type `t`, in name order, or null if there is none
/// (`eco_type_field_name`).
const char* typeFieldName(uint32_t t, uint32_t i);
/// Returns the type of field `i` of the record type `t`, in name order, or `tg::kNoType` if there is none
/// (`eco_type_field`).
uint32_t typeField(uint32_t t, uint32_t i);
/// Returns the index in name order of the field of `t` named by the `len` bytes at `name`, or 0xFFFFFFFF if there is
/// none (`eco_type_field_index_n`). A null `name` is an empty one.
uint32_t typeFieldIndex(uint32_t t, const char* name, size_t len);
/// Returns the number of type arguments of a custom type, 1 for a List, the number of elements of a tuple, or 0
/// (`eco_type_arg_count`).
uint32_t typeArgCount(uint32_t t);
/// Returns type argument `i` of `t`, counted as `typeArgCount` counts them, or `tg::kNoType` if there is none
/// (`eco_type_arg`).
uint32_t typeArg(uint32_t t, uint32_t i);
/// Returns `t` as Elm source shows it, or an empty string if `t` names no type (`eco_type_print`).
std::string typePrint(uint32_t t);
/// Returns the lowest type that `typePrint` prints as the `len` bytes at `printed`, or `tg::kNoType` if there is none
/// or `printed` is null (`eco_type_lookup_n`).
///
/// The first call for a graph prints every type in it, and later calls look the text up. Calls from several threads
/// wait for one another.
uint32_t typeLookup(const char* printed, size_t len);

// ---- Reading values ----
//
// Each of these does the work of the C function named in its comment, whose comment in `eco_embed.h` is its contract.
//
// Each first checks `validity`, and sets the calling thread's last status and, for a failure, its last error text. On
// failure a function that returns what it read returns 0, null or the value its comment gives. One that returns an
// `int` status and has an `out` returns the status it set, and changes `out` only if that is `Ok`. None of them
// allocates on the Elm heap.
//
// A cursor read from `r` is valid for as long as `r` is, with one exception. The text of a sentinel, the object that
// stands for a value with no JSON (JsonMapping.hpp), belongs to the thread that read it, and is gone when that thread
// ends.

/// Returns the kind of the value, an `ECO_*` kind (`eco_value_kind`).
int valueKind(const Rep& r);
/// Returns which JSON form a `Json.Value` or a part of one has, an `ECO_JSON_*` kind (`eco_value_json_kind`). Returns 0
/// with the status `Ok` for a word that is no JSON.
int valueJsonKind(const Rep& r);
/// Returns the type of the value, or `tg::kNoType` on failure and, with the status `Ok`, for a JSON cursor
/// (`eco_value_type`).
uint32_t valueType(const Rep& r);
/// Returns an Int or a JSON integer (`eco_value_int`).
int64_t valueInt(const Rep& r);
/// Returns a Float or a JSON number (`eco_value_float`).
double valueFloat(const Rep& r);
/// Returns the code point of a Char (`eco_value_char`).
uint32_t valueChar(const Rep& r);
/// Returns 1 or 0 for a Bool or a JSON boolean (`eco_value_bool`).
int valueBool(const Rep& r);
/// Calls `seg`, with `user`, for each run of a String or JSON string until it returns something other than 0
/// (`eco_value_string_segments`). Returns `Ok` even if `seg` stopped the walk. `seg` must not be null.
///
/// The arguments of `seg` are the run, its length in units, its `ECO_ENC_*` encoding and `user`. The run is valid only
/// during the call. While `seg` runs, an `AllowCollectScope` is refused, so that a direct builder used from inside it
/// cannot move the text it is reading.
int valueStringSegments(const Rep& r, int (*seg)(const void*, size_t, int, void*), void* user);
/// Writes a String or JSON string to `out`, of `cap` bytes, as UTF-8 ending in a NUL, cut to fit, and returns the
/// length in bytes of the whole text (`eco_value_string_utf8`). On failure writes an empty text. `out` may be null.
size_t valueStringUtf8(const Rep& r, char* out, size_t cap);
/// Returns the length in UTF-16 units of a String or JSON string, which it walks (`eco_value_string_length`).
size_t valueStringLength(const Rep& r);
/// Sets `*data` and `*len` to the contents of a Bytes, in place, or to null and 0 if it is empty or on failure
/// (`eco_value_bytes`). Neither pointer may be null. The bytes are valid for as long as `r` is.
void valueBytes(const Rep& r, const uint8_t** data, size_t* len);
/// Returns the number of children of the value (`eco_value_count`). Walks a List, Dict, Set or JSON value.
uint32_t valueCount(const Rep& r);
/// Sets `out` to child `i` of the value (`eco_value_at`). Walks a List or a JSON value from its start.
int valueAt(const Rep& r, uint32_t i, Rep& out);
/// Sets `out` to the field of a record, or the member of a JSON object, named by the `len` bytes at `name`
/// (`eco_value_field_n`). A null `name` is an empty one. The name is read only up to its first NUL byte.
int valueField(const Rep& r, const char* name, size_t len, Rep& out);
/// Returns the name of the constructor a custom type's value was made with, or null on failure (`eco_value_ctor_name`).
/// It is valid for as long as the type graph's strings are.
const char* valueCtorName(const Rep& r);
/// Returns the number of that constructor, as `typeCtorName` numbers them, or 0xFFFFFFFF on failure
/// (`eco_value_ctor_index`).
///
/// The name is looked up in the type of `r`, so for a custom type's value inside a `Hash.Hashed` it is normally not
/// found, which gives 0xFFFFFFFF with the status `Ok`.
uint32_t valueCtorIndex(const Rep& r);
/// Sets `out` to the payload of a `Just`, or returns `Nothing` for a `Nothing` (`eco_value_just`).
int valueJust(const Rep& r, Rep& out);
/// Sets `out` to the value a Dynamic holds, at that value's own type (`eco_value_dynamic`).
int valueDynamic(const Rep& r, Rep& out);

}  // namespace Elm::embedapi

struct eco_iter;
struct eco_owned_value;
struct eco_value;
struct eco_builder;

namespace Elm::embedapi {

/// Returns a new walk over the List, Array, Dict, Set, JSON array or JSON object at `r`, to be freed with `iterFree`,
/// or null on failure (`eco_iter_new`). It can be used for as long as `r` is valid.
eco_iter* iterNew(const Rep& r);
/// Moves `it` to the next element and returns 1, or returns 0 at the end, or the negative of a `Status` on failure
/// (`eco_iter_next`). `it` may be null, which fails with `WrongKind` and does not set the last status.
///
/// `*elem` is set to the element or key, and `*val` to the value of a Dict's entry or a JSON object's member. Either
/// pointer may be null. For other containers `*val` is left alone, and at the end and on failure both are.
int iterNext(eco_iter* it, Rep* elem, Rep* val);
/// Frees `it`, which may be null (`eco_iter_free`).
void iterFree(eco_iter* it);
/// Returns an owned value equal to the value at `r`, with a reference for the caller to drop, or null on failure
/// (`eco_value_retain`). An `eco_owned_value` is a `snapshot::Snapshot`.
///
/// For an owned cursor at the root of its snapshot it is that snapshot with one more reference, and otherwise a new
/// one. A synthetic node fails with `NotPinnable`. Every failure of `snapshot::retain` gives `WrongKind`, running out
/// of snapshot space included. Never collects.
eco_owned_value* retain(const Rep& r);
/// Returns an owned cursor at the root of `s`, which must not be null (`eco_value_root`). It is a JSON cursor if the
/// snapshot was retained from one. It takes no reference.
Rep rootOf(const snapshot::Snapshot* s);

// ---- Inside a delivery ----
//
// These work with the calling thread's `currentFrame`. Without one, or outside a delivery, they fail with
// `NotInCallback`. They return the status, and set it as the last one. On failure they leave their out-parameter
// alone, which must not be null.

/// Sets `*out` to a fresh cursor at the payload of the current delivery (`eco_callback_payload`).
int callbackPayload(Rep* out);
/// Roots the value at the borrowed cursor `v` until the current delivery returns, and sets `*handle` to its handle
/// (`eco_value_pin`).
///
/// `v` must be valid at the call. An owned cursor and a synthetic node fail with `NotPinnable`. Pinning a value twice
/// gives two handles.
int pin(const Rep& v, uint32_t* handle);
/// Sets `*out` to a fresh cursor at the value pinned as `handle` in the current delivery, or fails with `OutOfRange`
/// (`eco_handle_value`). Handle 0 is the payload.
int handleValue(uint32_t handle, Rep* out);

// ---- Builders ----
//
// EcoBuilder.cpp defines these. A builder is one of two kinds. A snapshot builder writes an owned value, on any
// thread. A direct builder writes into the Elm heap, inside the delivery that made it, and its calls may collect. A
// builder is *spent* by its first failure, or when it expires: it then keeps an `ECO_BUILD_*` code and a text, and
// accepts nothing more. It must still be freed.

/// Returns a direct builder for a value of type `type`, to be sent on `port` (`eco_builder_new_direct`). The pointer
/// `port` is kept for `builderPort`, but the builder never reads through it. It may be null if `incomingPort` is false.
///
/// It is returned already spent with `ECO_BUILD_NOT_A_PORT` if `incomingPort` is false, and otherwise with
/// `ECO_BUILD_NOT_IN_CALLBACK` if the calling thread has no delivery frame. If it is usable, the current frame lists
/// it. The caller must free it with `builderFree`.
eco_builder* builderNewDirect(eco_port* port, uint32_t type, bool incomingPort);
/// Spends the direct builder `b` with `ECO_BUILD_EXPIRED`, unless it has failed already, and drops what it has built.
/// `DeliveryFrame::expireBuilders` calls it, and takes `b` out of the frame's list itself.
void expireDirect(eco_builder* b);
/// Returns whether `b` is a direct builder. False if `b` is null.
bool builderIsDirect(const eco_builder* b);
/// Returns the port the direct builder `b` was made for, as it was given, which may be null. Null for a snapshot
/// builder, or if `b` is null.
eco_port* builderPort(const eco_builder* b);
/// Finishes the direct builder `b`, inside its delivery, and sets `*out` to its value as a heap word. Returns an
/// `ECO_BUILD_*` code. Does not free `b`.
///
/// The word is not rooted, so it is stale after the next call that may collect. A root that is a raw Int, Float or Char
/// has to be boxed, which may collect, and which a program that forbids boxes aborts on: `finishDirectSlot` avoids it.
int finishDirect(eco_builder* b, HPointer* out);
/// Finishes the direct builder `b` as `finishDirect` does, but sets `*out` to the value as a slot, in which an Int,
/// Float or Char stays raw with its kind. Never collects.
int finishDirectSlot(eco_builder* b, tg::Slot* out);
/// Makes direct builders force collections, so that a test runs with values moving: a minor one before most allocations
/// a direct builder makes and after each of its calls that is neither refused at the start nor a finish, and a major
/// one at every `every`th. 0 forces none. For tests.
///
/// If this has not been called, the environment variable `ECO_TEST_DIRECT_COLLECT` gives the number. The setting is for
/// the whole process.
void setDirectCollectForTest(int every);

/// Returns a snapshot builder for a value of type `type`, to be freed by the caller (`eco_builder_new`). If `type`
/// names no type, it is returned already spent with `ECO_BUILD_TYPE`.
eco_builder* builderNew(uint32_t type);
/// Returns a snapshot builder already spent with `code`, an `ECO_BUILD_*` failure, and the text `why`, which is copied
/// and may be null. It lets a function that must return a builder report a failure.
eco_builder* builderNewRefused(int code, const char* why);
/// Frees `b`, which may be null, with what it has built, and takes it off its delivery frame's list
/// (`eco_builder_free`). A direct builder must be freed on the eco thread.
void builderFree(eco_builder* b);
/// Returns the code that spent `b`, or 0 if it is usable (`eco_builder_status`). A null `b` gives `ECO_BUILD_TYPE`.
int builderStatus(const eco_builder* b);
/// Returns why `b` was spent, or an empty text (`eco_builder_error`). It is valid until `b` is next used, expired or
/// freed. A null `b` gives a text that says there is no builder.
const char* builderError(const eco_builder* b);
/// Returns the code of the calling thread's last failed call to `finishDirect`, `finishDirectSlot` or one of the
/// functions from `putInt` to `builderFinish`, or 0 if there has been none since `builderFinish` last succeeded on that
/// thread, or none at all (`eco_last_build_status`).
///
/// A builder that is made already spent, or that expires, is not recorded until such a call is made on it. Nor is a
/// `builderFinish` of null.
int lastBuildStatus();

// Each function from here to `end` makes one call on `b`, which must not be null, as the C function named in its
// comment does, and returns an `ECO_BUILD_*` code. A failure spends `b`, and sets the calling thread's last build
// status and last error text. Names, texts and bytes given as a pointer and a length are copied, and a null pointer is
// an empty one, except in the two functions that take lent memory. They refuse a null pointer unless the length is 0.

/// Puts an Int or a JSON number (`eco_put_int`).
int putInt(eco_builder* b, int64_t v);
/// Puts a Float or a JSON number (`eco_put_float`).
int putFloat(eco_builder* b, double v);
/// Puts a Char, the code point `c` (`eco_put_char`).
int putChar(eco_builder* b, uint32_t c);
/// Puts a Bool or a JSON boolean, true if `v` is not 0 (`eco_put_bool`).
int putBool(eco_builder* b, int v);
/// Puts the unit value (`eco_put_unit`).
int putUnit(eco_builder* b);
/// Puts a String or a JSON string from `n` bytes of UTF-8 (`eco_put_string_utf8`).
int putStringUtf8(eco_builder* b, const char* s, size_t n);
/// Puts a String or a JSON string from `n` UTF-16 units (`eco_put_string_utf16`).
int putStringUtf16(eco_builder* b, const uint16_t* s, size_t n);
/// Puts a copy of the `n` bytes at `d` as a Bytes (`eco_put_bytes`).
int putBytes(eco_builder* b, const uint8_t* d, size_t n);
/// Puts a Bytes over the `n` bytes at `d`, which the host lends until `release(ctx)` is called (`eco_put_bytes_lent`,
/// which says when that is, and on which thread).
int putBytesLent(eco_builder* b, const uint8_t* d, size_t n, void (*release)(void*), void* ctx);
/// Puts a String or a JSON string over the `n` UTF-16 units at `u`, lent as for `putBytesLent`
/// (`eco_put_string_utf16_lent`).
int putStringUtf16Lent(eco_builder* b, const uint16_t* u, size_t n, void (*release)(void*), void* ctx);
/// Puts a Bytes that `fill`, called with `user`, writes in place, of at most `cap` bytes (`eco_put_bytes_fill`). A null
/// `fill` is refused.
int putBytesFill(eco_builder* b, size_t cap, size_t (*fill)(uint8_t*, size_t, void*), void* user);
/// Puts a Bytes that `fill` writes in place while it reads the Bytes at `src`, which must be valid at the call
/// (`eco_put_bytes_fill_from`). A null `fill` is refused.
int putBytesFillFrom(eco_builder* b, const Rep& src, size_t cap,
                     size_t (*fill)(const uint8_t*, size_t, uint8_t*, size_t, void*), void* user);
/// Puts the constructor without arguments named by the `n` bytes at `name` (`eco_put_ctor_n`).
int putCtor(eco_builder* b, const char* name, size_t n);
/// Puts the value at `v`, which must be valid at the call (`eco_put_value`). A synthetic node is refused.
int putValue(eco_builder* b, const Rep& v);
/// Begins a List (`eco_begin_list`).
int beginList(eco_builder* b);
/// Begins an Array (`eco_begin_array`).
int beginArray(eco_builder* b);
/// Begins a tuple (`eco_begin_tuple`).
int beginTuple(eco_builder* b);
/// Begins a record (`eco_begin_record`).
int beginRecord(eco_builder* b);
/// Selects the field of the open record that the next part fills, by its name (`eco_field_n`).
int field(eco_builder* b, const char* name, size_t n);
/// Begins the constructor named by the `n` bytes at `name` (`eco_begin_ctor_n`). One of the expected type that takes no
/// arguments is refused.
///
/// If the expected type is erased to its one field, its own constructor is looked for first and then those of the type
/// inside. Of the latter, one without arguments is put whole, with nothing to `end`.
int beginCtor(eco_builder* b, const char* name, size_t n);
/// Begins constructor `index`, as `typeCtorName` numbers them (`eco_begin_ctor_index`). It is otherwise as `beginCtor`.
int beginCtorIndex(eco_builder* b, uint32_t index);
/// Puts `Nothing` (`eco_put_nothing`).
int putNothing(eco_builder* b);
/// Begins a `Just` (`eco_begin_just`).
int beginJust(eco_builder* b);
/// Begins a Dict (`eco_begin_dict`).
int beginDict(eco_builder* b);
/// Begins a Set (`eco_begin_set`).
int beginSet(eco_builder* b);
/// Begins a Dynamic that holds a value of type `inner` (`eco_begin_dynamic`).
int beginDynamic(eco_builder* b, uint32_t inner);
/// Puts JSON null (`eco_json_null`).
int jsonNull(eco_builder* b);
/// Puts a JSON boolean, true if `v` is not 0 (`eco_json_bool`).
int jsonBool(eco_builder* b, int v);
/// Puts `v` as a JSON number (`eco_json_int`).
int jsonInt(eco_builder* b, int64_t v);
/// Puts `v` as a JSON number (`eco_json_float`).
int jsonFloat(eco_builder* b, double v);
/// Puts a JSON string from `n` bytes of UTF-8 (`eco_json_string_utf8`).
int jsonStringUtf8(eco_builder* b, const char* s, size_t n);
/// Puts a JSON string from `n` UTF-16 units (`eco_json_string_utf16`).
int jsonStringUtf16(eco_builder* b, const uint16_t* s, size_t n);
/// Begins a JSON array (`eco_json_begin_array`).
int jsonBeginArray(eco_builder* b);
/// Begins a JSON object (`eco_json_begin_object`).
int jsonBeginObject(eco_builder* b);
/// Gives the next member's key, from `n` bytes of UTF-8 (`eco_json_key_utf8`).
int jsonKeyUtf8(eco_builder* b, const char* s, size_t n);
/// Gives the next member's key, from `n` UTF-16 units (`eco_json_key_utf16`).
int jsonKeyUtf16(eco_builder* b, const uint16_t* s, size_t n);
/// Closes the innermost open container (`eco_end`).
int end(eco_builder* b);

/// Returns the value that the snapshot builder `b` has built, with a reference for the caller to drop, and frees `b`
/// in every case (`eco_builder_finish`). Returns null on failure, for a direct builder, and if `b` is null.
eco_owned_value* builderFinish(eco_builder* b);

/// Calls `fn`, with `user`, with a borrowed cursor at `s` inside a delivery in which a collection aborts the process,
/// as a subscriber of an outgoing port is called. For tests.
///
/// It makes no `DeliveryFrame`. So unless it is called inside a delivery, there is in `fn` nothing to pin into, no
/// payload to ask for, and no usable direct builder. `s` must be current. The cursor itself lasts only until `fn`
/// returns.
void withBorrowedForTest(tg::Slot s, void (*fn)(const eco_value*, void*), void* user);

}  // namespace Elm::embedapi

#endif  // ECO_EMBED_ECO_VALUE_HPP
