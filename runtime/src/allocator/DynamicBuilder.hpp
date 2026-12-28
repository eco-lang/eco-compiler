// Some C++ code must build an Elm value whose type is known only at run time, such as a JSON decoder that works for
// any type, or a host program that hands a value to an Elm port. This component builds such a value from a stream of
// parts, in the way a decoder walks its input:
//
//     Builder b(HeapStore{}, personType);
//     b.beginRecord(tg::kNoType);
//       b.selectField("age");  b.putInt(42);
//       b.selectField("name"); b.putStringUtf8("Ann", 3);
//     b.end();
//     tg::Slot person;
//     if (!b.finishSlot(&person)) report(b.error());
//
// Types are named by their ids in the registered type graph (`TypeGraph.hpp`), and two things follow from having it:
//
//   - The caller need not know how the compiler represents a type. The builder makes the heap form that compiled code
//     and `tg::view` read, whether a constructor is an object of its own, one constant word, or a word made from that
//     of its argument.
//   - The parts can be checked. Most places where a part can go have an *expected type*: that of the selected field of
//     a record, of the next argument of a constructor, of the elements of a list, and so on, or at the outermost level
//     the type given when the builder was made. A part that is found not to fit is refused, with a message that, if a
//     container is open, gives the path to where the build stood. After its first refusal a builder is *spent*: it
//     accepts nothing more.
//
// Where the finished parts are kept, and where new objects are allocated, is decided by the builder's *store*, a
// template argument. There are three. `HeapStore`, below, allocates in the Elm heap, for C++ code on the thread that
// owns the heap. `DirectStore` (`DirectStore.hpp`) also allocates there, for a builder that lives across many calls
// made by a host. `snapshot::SnapshotStore` (`SnapshotStore.hpp`) writes the same object layouts into memory outside
// the heap, and needs no heap.
//
// A container is made when it is closed, from parts that are already finished. The call that opens a container returns
// before the container's parts are given, so containers that are still open do not make the builder's own calls nest
// deeper, and nor does the length of a list.

#ifndef ECO_DYNAMIC_BUILDER_H
#define ECO_DYNAMIC_BUILDER_H

#include "Heap.hpp"
#include "RootedSlots.hpp"
#include "TypeGraph.hpp"
#include "TypeInfo.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Elm {

namespace ext {
struct Buffer;   // ExternalBody.hpp
}

namespace dyn {

/// Why a builder was spent, or `None` if it was not.
///
/// The values equal those of the `ECO_BUILD_*` codes of `eco_embed.h`, to which they are converted by a cast, so they
/// must not be renumbered. The builder itself gives only `Type`, `Cancelled`, `NoSpace`, `Overrun` and `Incomplete`.
/// The others are for a caller of `refuse` or `abandon` with reasons of its own.
///
/// `Type` covers most calls that do not fit the state of the build, not only a part of the wrong type. `Incomplete`
/// is given when a container is closed, or the value asked for, with parts missing or too many, or while a container is
/// still open. `Cancelled` and `Overrun` say what a fill function returned: `BasicBuilder::kFillCancel`, or more than
/// its capacity.
enum class BuildError : uint8_t {
    None = 0, Type, Expired, Cancelled, NoSpace, NotInCallback, NotAPort, WrongPort, Overrun, Incomplete, InFill,
    DirectFinish
};

/// The type id that stands for "any JSON value", the expected type inside a JSON array or object. It is not an id in
/// the type graph.
constexpr uint32_t kJsonAny = 0xFFFFFFFEu;

/// The store that allocates in the Elm heap.
///
/// Its functions make one Elm value each, and may collect unless the result is an embedded constant. Those that take a
/// `Stack` make the value from the `n` elements of it from `base`, in order. Boxed values given to them must be
/// current. A function that makes an object keeps the values it is given rooted while it allocates. The word it
/// returns is not rooted, so it is stale after the next call that may collect.
///
/// The calling thread must have a heap. The slot kinds are those of `Heap.hpp`: 0 for a boxed value, and 1, 2 and 3
/// for a raw Int, Float and Char.
struct HeapStore {
    /// The rooted sequence that holds finished parts. Its lifetime must nest with every other use of the thread's root
    /// stacks, as `alloc::RootedSlots` says.
    using Stack = alloc::RootedElems;
    /// Returns whether the store has run out of memory, which this one never reports: a full heap aborts the process.
    bool failed() const { return false; }
    /// Returns a List, which may mix slot kinds.
    HPointer list(const Stack& s, size_t base, size_t n);
    /// Returns an elm/core Array. Every element must have the slot kind `kind`.
    HPointer array(const Stack& s, size_t base, size_t n, u8 kind);
    /// Returns a tuple. `n` must be 2 or 3, which is not checked.
    HPointer tuple(const Stack& s, size_t base, size_t n);
    /// Returns a record whose slots, in layout order, are the elements.
    HPointer record(const Stack& s, size_t base, size_t n);
    /// Returns the value of the constructor with the tag `ctor` and the elements as its fields: a `Custom`, or for no
    /// fields the null-cons word of index `ctor`.
    HPointer custom(u16 ctor, const Stack& s, size_t base, size_t n);
    /// Returns a `Custom` with the tag `ctor` and the one field `v`, of slot kind `kind`.
    HPointer custom1(u16 ctor, Unboxable v, u8 kind);
    /// Returns an elm/core Dict of `n` entries, taken from the start of `kv` as key, value, key, value and so on. The
    /// keys must be in ascending order with no two equal, which is not checked.
    HPointer dict(const Stack& kv, size_t n);
    /// Returns an `ElmArray`, the runtime's flat array object, of elements that must all be boxed.
    HPointer jsArray(const Stack& s, size_t base, size_t n);
    /// Returns a String holding a copy of the `n` UTF-16 units at `units`, with the requirements of
    /// `alloc::allocString`.
    HPointer stringUtf16(const u16* units, size_t n);
    /// Returns a String holding the text of the `n` bytes of UTF-8 at `utf8`, decoded as `alloc::allocStringFromUTF8`
    /// says.
    HPointer stringUtf8(const char* utf8, size_t n);
    /// Returns a Bytes value of `n` bytes that are still to be written, and sets `*out` to where they go, or to null if
    /// `n` is 0. The caller must write all of them before the next call that may collect. An `n` above `UINT32_MAX`
    /// aborts.
    HPointer bytes(size_t n, u8** out);
    /// Returns a Bytes value of the first `n` bytes of the Bytes value `b`, which must have at least `n`. It is a copy.
    HPointer shrinkBytes(HPointer b, size_t n);
    /// Returns a String (if `isString`, of `n` UTF-16 units) or a Bytes value (of `n` bytes) with the contents of
    /// `buf`, and takes over the caller's reference on `buf`.
    ///
    /// If an object holding the contents would reach the allocator's large-object threshold, the value reads the memory
    /// in place and keeps the reference. Otherwise it is a copy, and the reference is dropped before this returns.
    HPointer lent(bool isString, ext::Buffer* buf, size_t n);
    /// Returns `v`, of slot kind `kind`, as a boxed word. A raw Int, Float or Char needs an object of its own, which
    /// aborts unless the process permits such objects (`BoxPolicy.hpp`).
    HPointer box(Unboxable v, u8 kind);
    /// Returns a `Dynamic` of type `typeId` that holds `v` in the slot kind `kind`. A raw value stays raw.
    HPointer dynamic(uint32_t typeId, Unboxable v, u8 kind);
    /// Sets `*out` to the bits that stand for the value `s` in this store, and returns true. The heap store shares the
    /// value, so they are its own bits. A store that copies the value may fail: it then returns false, with the reason
    /// in the string.
    bool copyValue(tg::Slot s, uint64_t* out, std::string*) {
        *out = s.bits;
        return true;
    }
};

/// A builder of one Elm value from a stream of parts, most of them checked against the type expected in
/// their place.
///
/// A part is a value given by a `put` call, or a container: a `begin` call, the container's own parts, and `end`. The
/// calls that add a part or open a container return whether they succeeded. The first failure spends the builder.
/// Every later call that returns a `bool` then returns false, and `error` and `errorCode` keep the reason for the first
/// one. Until it is destroyed or `abandon` is called, a spent builder may keep values built so far alive.
///
/// Some places have no expected type. Among them are the outermost level of a builder that was made without a root type
/// or whose value is already built, a record in which no field is selected, and the place after the last part of a
/// tuple, or of a constructor that has an object of its own and was begun by `beginCtor`. Most calls then skip the type
/// check. A part that does not belong there may be refused only by a later `end` or `finish`.
///
/// A type graph must be registered, and must not be replaced during the build. A builder does not guard itself against
/// use by two threads at once, and its store may restrict it to one thread. With `HeapStore` and `DirectStore`, any
/// call that makes an object may collect. A builder cannot be copied or moved.
///
/// `Store` must provide everything that `HeapStore` does, with the same meanings, and its `Stack` the functions of
/// `alloc::RootedElems` that the builder uses. A store whose functions may collect must keep the elements of every live
/// `Stack` current, and each function must keep its own arguments current while it allocates. Once `failed` returns
/// true, it must go on doing so. The member functions are defined in `DynamicBuilder.cpp`, which instantiates the class
/// for `HeapStore`, `DirectStore` and `snapshot::SnapshotStore`; another store needs a line there.
template <class Store>
class BasicBuilder {
public:
    /// The store's sequence of values with their slot kinds.
    using Stack = typename Store::Stack;

    /// Creates a builder for a value of type `rootType`. With `tg::kNoType` the outermost part is not checked, and
    /// must name its own type if it is a container. JSON containers, JSON null, a `Dynamic` and `putCtor` are refused
    /// there, because they need an expected type.
    explicit BasicBuilder(Store store = Store{}, uint32_t rootType = tg::kNoType)
        : store_(std::move(store)), rootType_(rootType) {}
    BasicBuilder(const BasicBuilder&) = delete;
    BasicBuilder& operator=(const BasicBuilder&) = delete;

    // Values. Each becomes the value of the selected field, the next part of the open container, or the whole result.

    /// Puts an Int, or a JSON number where a `Json.Value` is expected.
    bool putInt(int64_t v);
    /// Puts a Float, or a JSON number where a `Json.Value` is expected, NaN becoming JSON null.
    bool putFloat(double v);
    /// Puts a Char. `codePoint` is not checked.
    bool putChar(uint32_t codePoint);
    /// Puts a Bool, or a JSON boolean where a `Json.Value` is expected.
    bool putBool(bool v);
    /// Puts the unit value, `()`.
    bool putUnit();
    /// Puts the String `s`, or a JSON string where a `Json.Value` is expected.
    ///
    /// `s` may be in any of a String's forms, and "" is the Empty constant. It must be current. The word is stored as
    /// it is, whatever the store, so a value built outside the heap must be given a String that is also outside it.
    bool putString(HPointer s);
    /// Puts a String copied from the `n` bytes of UTF-8 at `utf8`, or a JSON string where a `Json.Value` is expected.
    /// Malformed input is not refused, and what it becomes depends on the store. `utf8` may be null only if `n` is 0.
    bool putStringUtf8(const char* utf8, size_t n);
    /// Puts a String copied from the `n` UTF-16 units at `units`, or a JSON string where a `Json.Value` is expected.
    /// `units` must not point into a heap object that a collection may move, and may be null only if `n` is 0. `n` must
    /// be at most `UINT32_MAX`, which is not checked.
    bool putStringUtf16(const u16* units, size_t n);
    /// Puts the boxed value `v` as it is, without checking its type.
    ///
    /// `v` must be current, must be of the expected type, and must not be put where a raw Int, Float or Char or the key
    /// of a JSON object belongs. Of these mistakes the builder finds only a boxed word where a raw one belongs in a
    /// record, a List or an Array. As for `putString`, the word is stored whatever the store.
    bool putValue(HPointer v);
    /// Puts the value `s`. Its type must be the expected one, or, if the compiler erased that one, the first type
    /// inside it that is not erased. A Set counts as not erased. Where JSON is expected, the type of a `Json.Value` and
    /// `kJsonAny` stand for each other.
    ///
    /// `s` must be current. The store decides whether the value is copied or shared, and may refuse one it cannot copy.
    /// In a JSON object the caller must give the key first, which this call does not check.
    bool putValueSlot(tg::Slot s);
    /// The value a fill function returns to give up. The build then fails with `BuildError::Cancelled`.
    static constexpr size_t kFillCancel = static_cast<size_t>(-1);
    /// Puts a Bytes value copied from the `n` bytes at `data`, which must not point into a heap object that a
    /// collection may move. `data` may be null only if `n` is 0. `n` must be at most `UINT32_MAX`: the heap stores
    /// abort for more, and the snapshot store does not check it.
    bool putBytes(const uint8_t* data, size_t n);
    /// Puts a Bytes value that `fill` writes in place. `capacity` is limited as `n` is for `putBytes`.
    ///
    /// `fill(out, capacity, user)` must write at most `capacity` bytes at `out` and return how many it wrote, or
    /// `kFillCancel`. The value has that many bytes. `out` is null if `capacity` is 0, and is valid only during the
    /// call. A result above `capacity` fails with `BuildError::Overrun`.
    ///
    /// `fill` is called once, on this thread, before this returns, unless the call is refused first: because the
    /// builder is spent, another type is expected, or the store has run out of memory. It must not do anything that may
    /// collect, because that could move the bytes. It runs in a `HostFillScope`, which makes an `AllowCollectScope`
    /// refuse.
    bool putBytesFill(size_t capacity, size_t (*fill)(uint8_t*, size_t, void*), void* user);
    /// Puts a Bytes value that `fill` writes in place while it reads the Bytes value `src`.
    ///
    /// The call is `fill(in, inLen, out, capacity, user)`, where the `inLen` bytes at `in` are those of `src`. `in` is
    /// null if `src` is empty, and is valid only during the call. `src` must have the type Bytes, or an erased type
    /// around it, and is otherwise refused before `fill` is called. The rest is as for `putBytesFill`. `src` must be
    /// current when this is called. It is kept current while the new value is allocated, so `in` is right even if that
    /// moved it.
    bool putBytesFillFrom(tg::Slot src, size_t capacity,
                          size_t (*fill)(const uint8_t*, size_t, uint8_t*, size_t, void*), void* user);
    /// Puts a Bytes value of the `n` bytes at `data`, memory that the caller lends. A null `data` is refused unless `n`
    /// is 0. `n` must be at most `UINT32_MAX`, which is not checked.
    ///
    /// A value that reaches the allocator's large-object threshold reads the memory in place. A smaller one is copied.
    /// In both cases the memory must stay valid and unchanged until `release(ctx)` is called, which may be after this
    /// returns, or, if `release` is null, for as long as anything may read it. `release` is called at most once, when
    /// nothing reads the memory any more; `ext::ReleaseFn` says on which thread and with what restrictions, and
    /// `ext::unref` whether it is queued or runs at once.
    ///
    /// If this returns false, `release` is not called and the memory stays the caller's, with one exception. In a
    /// record with no field selected the memory is taken before the part is refused, so `release` is called as after a
    /// success.
    bool putBytesLent(const uint8_t* data, size_t n, void (*release)(void*), void* ctx);
    /// Puts a String of the `n` UTF-16 units at `units`, memory that the caller lends as for `putBytesLent`, or a JSON
    /// string where a `Json.Value` is expected.
    bool putStringUtf16Lent(const u16* units, size_t n, void (*release)(void*), void* ctx);
    /// Puts the constructor named `ctorName` of the expected type, or, if the compiler erased that one, of the first
    /// type inside it that is not erased. A Set counts as not erased. The constructor must take no arguments.
    bool putCtor(std::string_view ctorName);

    // Containers, each closed by `end` unless its comment says otherwise. `typeId` is the container's type. It must be
    // the expected one, or, if the compiler erased that one, as it may a type with one constructor of one field, the
    // first type inside it that is not erased. A Set counts as not erased here. `tg::kNoType` stands for that inner
    // type, or for the expected type if it is not erased, and is refused where no type is expected.

    /// Begins a List, whose elements follow.
    bool beginList(uint32_t typeId);
    /// Begins an elm/core Array, whose elements follow.
    bool beginArray(uint32_t typeId);
    /// Begins a tuple, whose elements follow in order.
    bool beginTuple(uint32_t typeId);
    /// Begins a record. Each field follows, in any order, as a `selectField` or `selectSlot` and then its value. Every
    /// field must be given, once.
    bool beginRecord(uint32_t typeId);
    /// Selects the field `name` of the record being built, for the next part to fill. The field must not have been
    /// given already. The fields are searched one by one.
    bool selectField(std::string_view name);
    /// Selects a field as `selectField` does, by its slot: its index in the layout order that the type graph lists the
    /// fields in.
    bool selectSlot(uint32_t slot);
    /// Begins the constructor named `ctorName` of a custom type. Its arguments follow in order, and then `end`. A
    /// constructor without arguments is complete at once and must have no `end`.
    ///
    /// If the expected type is one that the compiler erased, other than a Set, `tg::kNoType` stands for that type when
    /// `ctorName` is its constructor, and otherwise for the type inside, so the argument may also be given alone. A Set
    /// must be begun with `beginSet`: by its constructor, the value is wrong if the compiler erased the type.
    bool beginCtor(uint32_t typeId, std::string_view ctorName);
    /// Begins a constructor as `beginCtor` does, by its position among the constructors that the type graph lists for
    /// the type. `tg::kNoType` stands for the expected type, also if the compiler erased that one.
    ///
    /// A type of kind `Nullable` has no such list. For one, the position is that of the declaration
    /// (`nullableNullFirst`).
    bool beginCtorIndex(uint32_t typeId, uint32_t index);
    /// Begins a `Just`, whose value and then `end` follow, or, if `just` is false, puts `Nothing`, which has no `end`.
    bool beginMaybe(uint32_t typeId, bool just);
    /// Begins an elm/core Dict. Its entries follow in any order, each a key and then its value. Of entries with equal
    /// keys the last one given is kept.
    bool beginDict(uint32_t typeId);
    /// Begins an elm/core Set, whose elements follow in any order. Of equal elements the last one given is kept.
    bool beginSet(uint32_t typeId);
    /// Begins a `Dynamic`, where one is expected. It holds one value of type `inner`, which follows. It is refused if
    /// `inner` is not in the type graph, is a function type, or is marked as holding functions
    /// (`tg::isFunctionBearing`).
    bool beginDynamic(uint32_t inner);

    // JSON. The calls that put a value or begin a container are accepted only where a `Json.Value` is expected.

    /// Puts JSON null.
    bool putJsonNull();
    /// Begins a JSON array, whose elements follow.
    bool beginJsonArray();
    /// Begins a JSON object. Its members follow, each a `jsonKey` call and then the value.
    ///
    /// The members are kept in JavaScript's order: keys that are array indexes (`json::arrayIndexOf`) first, ascending,
    /// then the others in the order given. A key given twice keeps its first place and its last value. The time that
    /// `end` takes grows with the square of the number of members, because each key is compared with those before it.
    bool beginJsonObject();
    /// Gives the key of the next member of the JSON object being built, copied from the `n` bytes of UTF-8 at `utf8`,
    /// which are read as `putStringUtf8` reads them, with the requirements of that call.
    bool jsonKeyUtf8(const char* utf8, size_t n);
    /// Gives the key of the next member of the JSON object being built, copied from the `n` UTF-16 units at `units`,
    /// with the requirements of `putStringUtf16`.
    bool jsonKeyUtf16(const u16* units, size_t n);
    /// Closes the container that was opened last and is still open, and makes its value the next part of the one around
    /// it, or the result. Fails if the container has not the parts it needs.
    bool end();

    /// Sets `*out` to the finished value as a boxed word, and returns true. Fails if a container is open, or if not
    /// exactly one value was built. After a failure `*out` must not be used.
    ///
    /// If the value is an Int, Float or Char, boxing it makes an object that the process may forbid, which aborts
    /// (`BoxPolicy.hpp`); `finishSlot` avoids that. The word is not rooted. The builder is not spent.
    bool finish(HPointer* out);
    /// Sets `*out` to the finished value as a slot, an Int, Float or Char raw unless it was put boxed, and returns
    /// true. It fails as `finish` does.
    ///
    /// The type in the slot is the root type given to the constructor, so it is `tg::kNoType` if none was given. A heap
    /// word in the slot is not rooted. Nothing is allocated, and the builder is not spent.
    bool finishSlot(tg::Slot* out);

    /// Returns why the builder was spent, with the path to the part being built, or an empty text if it is not. The
    /// reference is valid as long as the builder is, and the text changes only when the builder is spent.
    ///
    /// The path is left out if no container was open. In it, `_` is the outermost value, `.f` the field `f`, `[i]` the
    /// part at `i`, `.C[i]` argument `i` of the constructor `C`, and `.Just` the value in a `Just` that `beginMaybe`
    /// began. An entry of a Dict is `{key i}` or `{value i}`, and a member of a JSON object is `{i}`. A constructor
    /// of one argument that has no object of its own, other than a Set's, appears as `[i]`, without its name.
    ///
    /// For the innermost open container `i` is the number of parts, or of whole entries, given before the failure. So
    /// when `end` refuses a part given earlier, it is not that part's place. For an outer container `i` also counts
    /// what the containers inside it hold, so it may be too high, and a Dict's `key` and `value` may be confused.
    const std::string& error() const { return error_; }
    /// Returns the kind of failure that spent the builder, or `BuildError::None` if it is not spent.
    BuildError errorCode() const { return code_; }
    /// Spends the builder with `code` and `message`, for a caller that refuses a part for a reason of its own, and
    /// returns false. An earlier failure is kept instead. `code` must not be `BuildError::None`, which would leave the
    /// builder usable.
    bool refuse(BuildError code, std::string message) { return fail(std::move(message), code); }
    /// Spends the builder as `refuse` does and drops every value it holds, so that they are no longer kept alive for
    /// it. An earlier failure is kept as the reason.
    void abandon(BuildError code, std::string message) {
        fail(std::move(message), code);
        stack_.truncate(0);
        frames_.clear();
    }
    /// Returns the type expected of the next part, or `tg::kNoType` where there is none. Inside a JSON array or object
    /// it is `kJsonAny`, even when a key must come first.
    ///
    /// In a `Dynamic`, a constructor of one argument that has no object of its own, other than a Set's, and a `Just`
    /// that `beginMaybe` began for a `Maybe` without a compact form, it is the type of the one value inside even after
    /// that has been given.
    uint32_t expectedType() const;
    /// Returns the store. The reference is valid as long as the builder is.
    Store& store() { return store_; }

private:
    /// What kind of container a frame stands for.
    ///
    /// `Ctor` is a constructor with an object of its own. `Just` is one of a `Maybe` that the compiler gave no compact
    /// form, begun by `beginMaybe`. `Wrap` is a constructor of one argument that has no object of its own: the
    /// constructor of an erased type other than a Set, or the one with a field of a `Nullable` type, whose value is the
    /// argument's word, or a bare one of a `Tagged` type, whose value is that word with the constructor's id added.
    enum class FrameKind : uint8_t { List, Array, Tuple, Record, Ctor, Just, Dict, Set, Wrap, Dynamic, JsonArray,
                                     JsonObject };
    /// A container that is open. Its parts are the elements of `stack_` from `base` on, up to the `base` of the frame
    /// opened next, if there is one. In a record they are its slots, with a placeholder for each field not given yet.
    /// Those of a Dict and of a JSON object are keys and values in turn.
    struct Frame {
        FrameKind kind;
        uint32_t typeId;     ///< `tg::kNoType` for JSON.
        uint32_t base;
        uint32_t expected;   ///< Tuple, Record, Ctor, Just: the number of parts wanted. Not used for the others.
        uint16_t ctorId = 0;     ///< Ctor, Just, a tagged Wrap: the tag of the constructor.
        int32_t selected = -1;   ///< Record: the slot chosen for the next part, or -1.
        uint32_t filled = 0;     ///< Record: the number of fields given.
        std::vector<bool> seen;  ///< Record: whether each slot was given.
        bool tagged = false;      ///< Ctor, Wrap: whether the word of the result carries `ctorId` in bits 43-52.
        bool boxedOnly = false;   ///< Wrap: whether a raw argument is refused.
        const EcoCtorInfo* ctor = nullptr;   ///< Ctor: its entry, which the type graph owns. Null for the others.
        uint32_t elemType = tg::kNoType;     ///< The type of an element, a Dict's key, or the one value inside.
        uint32_t valueType = tg::kNoType;    ///< Dict: the type of the values.
        bool keyNext = true;                 ///< JsonObject: whether a key must come next.
    };

    /// Spends the builder with `code` and `message`, to which it adds the path, unless it is already spent. Returns
    /// false.
    bool fail(std::string message, BuildError code = BuildError::Type);
    /// Adds the finished part `v`, of slot kind `kind`, to the open container, or makes it the result. Every part goes
    /// through here except the keys of JSON objects. Fails if the store has failed, and in a record if no field is
    /// selected or the field has another slot kind.
    bool push(Unboxable v, uint8_t kind);
    /// Adds the boxed part `v` as `push` does.
    bool pushBoxed(HPointer v);
    /// Returns whether `typeId` is of a kind that has constructors, and otherwise fails with a message that starts
    /// with `what`.
    bool customKindOk(uint32_t typeId, const char* what);
    /// Returns the slot kind in which a field of type `typeId` is stored: 1, 2 or 3 for an Int, Float or Char, also
    /// inside erased types, and otherwise 0.
    uint8_t staticKind(uint32_t typeId) const;
    /// Checks that a value of the primitive type `prim`, which messages call `what`, may come next. Sets `*json` to
    /// whether it must be made into a JSON value.
    bool expectPrim(EcoPrimKind prim, const char* what, bool* json);
    /// Checks that a container of type `*typeId`, which messages call `what`, may come next. If `*typeId` is
    /// `tg::kNoType`, sets it to the expected type, or, if that one is erased, to the first type inside it that is not
    /// (a Set counts as not erased), and fails if there is no expected type or it is `kJsonAny`.
    bool expectType(uint32_t* typeId, const char* what);
    /// Returns whether the store still has memory, and otherwise fails with `BuildError::NoSpace`.
    bool storeOk();
    /// Returns the path to the part being built, in the form `error` describes, or an empty text if no container is
    /// open.
    std::string path() const;
    /// Adds the raw Int (`kind` 1) or Float (`kind` 2) `v` as a JSON number, or as JSON null if it is NaN. A failure
    /// shows only in `code_`.
    void jsonNumber(Unboxable v, uint8_t kind);
    /// Returns the array form of `JsonValue.hpp` for the `n` JSON values of `s` from `base`.
    HPointer arrayForm(const Stack& s, size_t base, size_t n);

    Store store_;
    uint32_t rootType_;
    std::vector<Frame> frames_;   ///< The open containers, outermost first.
    /// The parts of the open containers, with placeholders for the fields of a record not given yet, or the result.
    Stack stack_;
    std::string error_;
    BuildError code_ = BuildError::None;
};

/// A builder that allocates in the calling thread's Elm heap.
///
/// It must be used and destroyed on the thread that made it, and its lifetime must nest with every other use of the
/// thread's root stacks, as `alloc::RootedSlots` says.
using Builder = BasicBuilder<HeapStore>;

}  // namespace dyn
}  // namespace Elm

#endif  // ECO_DYNAMIC_BUILDER_H
