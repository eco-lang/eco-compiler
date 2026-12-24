// A C++20 layer over `eco/eco_embed.h`, the C interface through which a host application runs a program compiled by Eco
// as a library. It does nothing that the C functions cannot, but makes the safe way to use them the easy way. The terms
// used here (eco thread, port, delivery, borrowed and owned cursor, snapshot and direct builder) are defined there.
//
// Values are read through `Value`, a cursor. A port's type is fixed when the program is compiled, so reading the wrong
// kind, a missing field or a cursor that is no longer valid is a programming error, and throws an `eco::Error`. Values
// are kept as `Owned`, and built with a `Builder`. Building from data that arrives at run time can fail as an ordinary
// outcome, so a build error is not thrown: the first one is remembered, and `Builder::finish` or a send reports it.
//
// A `Port` is a handle, resolved from the port's name once. `Port::subscribe` takes any callable and returns a
// `Subscription`, which unsubscribes when it is destroyed. The callable itself is deleted by the runtime, once no
// delivery can reach it, so ending a subscription never frees a callback that is still running. An exception that
// leaves a callback is caught and given to the callback error handler (`setCallbackErrorHandler`), and the delivery
// goes on with the next subscriber.
//
// Callbacks normally run on the eco thread while the program waits for them. No garbage collection runs during a
// delivery except inside the calls of a direct builder (`Builder::direct`). Until the first such call the payload's
// cursor, and the memory read in place through it, stay valid. After it, cursors made earlier may be stale and throw
// `StaleValue`, and that memory must not be read. `callbackPayload` and `Pin` give fresh cursors.

#ifndef ECO_EMBED_HPP
#define ECO_EMBED_HPP

#include "eco_embed.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <mutex>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eco {

/// The base of the exceptions this layer defines. Its text is the reason the C interface gave, where there is one.
class Error : public std::runtime_error {
public:
    /// Takes the text of `what()`.
    using std::runtime_error::runtime_error;
};
/// The exception for a read that does not fit the value: the wrong kind, a missing field or an index out of range. It
/// is also thrown for a value that cannot be pinned, and for `callbackPayload` and `Pin` outside a delivery.
class TypeError : public Error {
public:
    /// Takes the text of `what()`.
    using Error::Error;
};
/// The exception for a borrowed cursor made before a collection that a direct builder's call has since run. The value
/// must be taken again.
class StaleValue : public Error {
public:
    /// Takes the text of `what()`.
    using Error::Error;
};
/// The exception for a borrowed cursor whose delivery has returned or that is used off the eco thread, and for a cursor
/// at nothing.
class ExpiredValue : public Error {
public:
    /// Takes the text of `what()`.
    using Error::Error;
};

/// What a value or a type is: the C kinds `ECO_INT` to `ECO_OPAQUE`, with the same numbers.
enum class Kind {
    Int = ECO_INT, Float, Char, Bool, Unit, String, Bytes, List, Array, Tuple, Record, Maybe, Custom, Dict, Set, Json,
    Dynamic, Opaque
};
/// What a `Json.Value`, or a part of one, is: the C kinds `ECO_JSON_NULL` to `ECO_JSON_OBJECT`, with the same numbers.
enum class JsonKind { Null = ECO_JSON_NULL, Bool, Int, Float, String, Array, Object };
/// The outcome of a read: the `ECO_VALUE_*` codes, with the same numbers.
enum class Status {
    Ok = ECO_VALUE_OK, Expired, Stale, NotPinnable, WrongKind, NoSuchField, OutOfRange, Nothing, NotInCallback
};
/// The outcome of a build so far: the `ECO_BUILD_*` codes, with the same numbers.
enum class BuildStatus {
    Ok = ECO_BUILD_OK, Type, Expired, Cancelled, NoSpace, NotInCallback, NotAPort, WrongPort, Overrun, Incomplete, InFill,
    DirectFinish
};
/// The result by which a fill function says that there is no payload after all.
inline constexpr std::size_t kFillCancel = ECO_FILL_CANCEL;

namespace detail {

/// Throws the exception for the failed read status `status`, with the calling thread's last error as its text:
/// `ExpiredValue`, `StaleValue`, or `TypeError` for every other code.
[[noreturn]] inline void throwStatus(int status) {
    const char* why = eco_last_error();
    switch (status) {
        case ECO_VALUE_EXPIRED: throw ExpiredValue(why);
        case ECO_VALUE_STALE: throw StaleValue(why);
        default: throw TypeError(why);
    }
}
/// Throws for the calling thread's last value status, unless that is `ECO_VALUE_OK` or `ECO_VALUE_NOTHING`.
inline void checkRead() {
    const int s = eco_last_value_status();
    if (s != ECO_VALUE_OK && s != ECO_VALUE_NOTHING) throwStatus(s);
}
/// Throws for the read status `s`, unless it is `ECO_VALUE_OK` or `ECO_VALUE_NOTHING`.
inline void checkCode(int s) {
    if (s != ECO_VALUE_OK && s != ECO_VALUE_NOTHING) throwStatus(s);
}

/// A character type: `char`, `wchar_t`, `char8_t`, `char16_t` or `char32_t`, but not `signed char` or `unsigned char`.
template <class T>
concept CharType = std::is_same_v<std::remove_cv_t<T>, char> || std::is_same_v<std::remove_cv_t<T>, wchar_t> ||
                   std::is_same_v<std::remove_cv_t<T>, char8_t> || std::is_same_v<std::remove_cv_t<T>, char16_t> ||
                   std::is_same_v<std::remove_cv_t<T>, char32_t>;
/// An integral type that is neither `bool` nor a `CharType`.
template <class T>
concept IntLike = std::is_integral_v<T> && !std::is_same_v<std::remove_cv_t<T>, bool> && !CharType<T>;
/// A type that converts to a `std::string_view` or a `std::u16string_view`.
template <class T>
concept StringLike = std::is_convertible_v<T, std::string_view> || std::is_convertible_v<T, std::u16string_view>;

}  // namespace detail

/// A type of the program's type graph, by its id. It is a plain value, cheap to copy.
///
/// A `Type` may also be no type: a default one is, and so is what a failed lookup returns. Its functions then return no
/// name, no type, or 0. The names it returns belong to the program's image, and are valid while that stays loaded.
class Type {
public:
    /// Makes the `Type` that is no type.
    Type() = default;
    /// Wraps `id`, which is not checked.
    explicit Type(eco_type id) : id_(id) {}
    /// Returns the id, `ECO_TYPE_NONE` for no type.
    eco_type id() const noexcept { return id_; }
    /// Returns whether the id is other than `ECO_TYPE_NONE`. It does not check that the id names a type.
    explicit operator bool() const noexcept { return id_ != ECO_TYPE_NONE; }
    /// Returns whether both have the same id.
    bool operator==(const Type& o) const noexcept { return id_ == o.id_; }
    /// Returns the kind of the type. If the id names no type it is 0, which is none of the enumerators.
    Kind kind() const { return static_cast<Kind>(eco_type_kind(id_)); }
    /// Returns the qualified name (`Module.Name`) of a custom type, or null for any other type.
    const char* name() const { return eco_type_name(id_); }
    /// Returns the type as Elm source shows it, such as `List Int`. This is the text `lookup` takes.
    std::string print() const {
        const std::size_t n = eco_type_print(id_, nullptr, 0);
        std::string out(n, '\0');
        eco_type_print(id_, out.data(), n + 1);
        return out;
    }
    /// Returns the type that `print` gives as `printed`, or no type if there is none.
    static Type lookup(std::string_view printed) { return Type(eco_type_lookup_n(printed.data(), printed.size())); }
    /// Returns the number of type arguments: those of a custom type, 1 for a List and the number of elements for a
    /// tuple, otherwise 0.
    uint32_t argCount() const { return eco_type_arg_count(id_); }
    /// Returns the `i`th type argument, or no type if there is none.
    Type arg(uint32_t i) const { return Type(eco_type_arg(id_, i)); }
    /// Returns the number of fields of a record type, or 0 for any other type.
    uint32_t fieldCount() const { return eco_type_field_count(id_); }
    /// Returns the name of a record type's `i`th field in name order, or an empty view if there is none.
    std::string_view fieldName(uint32_t i) const {
        const char* n = eco_type_field_name(id_, i);
        return n ? std::string_view(n) : std::string_view();
    }
    /// Returns the type of a record type's `i`th field in name order, or no type if there is none.
    Type field(uint32_t i) const { return Type(eco_type_field(id_, i)); }
    /// Returns the index in name order of a record type's field `name`, if it has one.
    std::optional<uint32_t> fieldIndex(std::string_view name) const {
        const uint32_t i = eco_type_field_index_n(id_, name.data(), name.size());
        return i == 0xFFFFFFFFu ? std::nullopt : std::optional<uint32_t>(i);
    }
    /// Returns the number of constructors of a custom type, or 0 for any other type, Bool included.
    uint32_t ctorCount() const { return eco_type_ctor_count(id_); }
    /// Returns the name of the `c`th constructor in declaration order, or an empty view if there is none.
    std::string_view ctorName(uint32_t c) const {
        const char* n = eco_type_ctor_name(id_, c);
        return n ? std::string_view(n) : std::string_view();
    }
    /// Returns the number of arguments of the `c`th constructor, or 0 if there is no such constructor.
    uint32_t ctorArity(uint32_t c) const { return eco_type_ctor_arity(id_, c); }
    /// Returns the type of argument `i` of the `c`th constructor, or no type if there is none.
    Type ctorArg(uint32_t c, uint32_t i) const { return Type(eco_type_ctor_arg(id_, c, i)); }
    /// Returns the index in declaration order of the constructor `name`, if there is one.
    std::optional<uint32_t> ctorIndex(std::string_view name) const {
        const uint32_t i = eco_type_ctor_index_n(id_, name.data(), name.size());
        return i == 0xFFFFFFFFu ? std::nullopt : std::optional<uint32_t>(i);
    }

private:
    eco_type id_ = ECO_TYPE_NONE;
};

/// The name of a record field, for reading that field from many values of one record type without looking the name up
/// each time. It is typically a constant at namespace scope.
///
/// It remembers the field's index in the last record type it was used with. It may be used by several threads at once.
class Field {
public:
    /// Copies `name`.
    explicit Field(std::string_view name) : name_(name) {}
    /// Copies the name, but not the remembered index.
    Field(const Field& o) : name_(o.name_) {}
    /// Returns the name, valid as long as this `Field`.
    std::string_view name() const noexcept { return name_; }
    /// Returns the index in name order of the field in the record type `t`, or 0xFFFFFFFF if `t` has no such field.
    uint32_t indexIn(Type t) const {
        const uint64_t key = (uint64_t(eco_type_generation() & 0xFFFF) << 48) | (uint64_t(t.id()) << 16);
        const uint64_t c = cache_.load(std::memory_order_acquire);
        if ((c & ~uint64_t(0xFFFF)) == key && c != 0) return static_cast<uint32_t>(c & 0xFFFF);
        const uint32_t i = eco_type_field_index_n(t.id(), name_.data(), name_.size());
        if (i < 0xFFFF) cache_.store(key | i, std::memory_order_release);
        return i;
    }

private:
    std::string name_;
    /// The last index found, in one word so that it is read and written whole: the low 16 bits of the type graph's
    /// generation, the type id (32 bits) and the index (16 bits). 0 is an empty cache. An index of 0xFFFF or more is
    /// not kept.
    mutable std::atomic<uint64_t> cache_{0};
};

class Owned;

/// A cursor: a position at a value, or at a part of one, through which it is read. It is cheap to copy.
///
/// It holds no reference on what it reads. A borrowed cursor is valid only in the delivery that made it, until a
/// collection. An owned one is valid while an `Owned` of the value lives, which nothing checks. A default `Value` is at
/// nothing and reads as an expired one.
///
/// Every read but `status` throws if it fails: `ExpiredValue` or `StaleValue` if the cursor is no longer valid, and
/// `TypeError` if the read does not fit the value.
class Value {
public:
    /// Makes a cursor at nothing.
    Value() = default;
    /// Copies the C cursor `v`.
    explicit Value(const eco_value& v) : v_(v) {}
    /// Returns the C cursor, valid as long as this `Value`.
    const eco_value& raw() const noexcept { return v_; }

    /// Returns the kind of the value, `Kind::Json` for every part of a JSON value.
    Kind kind() const {
        const int k = eco_value_kind(&v_);
        detail::checkRead();
        return static_cast<Kind>(k);
    }
    /// Returns which JSON form a `Json.Value`, or a part of one, has.
    JsonKind jsonKind() const {
        const int k = eco_value_json_kind(&v_);
        detail::checkRead();
        return static_cast<JsonKind>(k);
    }
    /// Returns the type of the value, or no type for a part of a JSON value.
    Type type() const {
        const eco_type t = eco_value_type(&v_);
        detail::checkRead();
        return Type(t);
    }
    /// Returns whether the cursor may be read: `Ok`, `Expired` or `Stale`. Never throws.
    Status status() const noexcept { return static_cast<Status>(eco_value_status(&v_)); }

    /// Returns an Int, or a JSON integer.
    int64_t asInt() const {
        const int64_t v = eco_value_int(&v_);
        detail::checkRead();
        return v;
    }
    /// Returns a Float, or a JSON number, integers included. An Elm Int is not accepted.
    double asFloat() const {
        const double v = eco_value_float(&v_);
        detail::checkRead();
        return v;
    }
    /// Returns a Bool, or a JSON boolean.
    bool asBool() const {
        const int v = eco_value_bool(&v_);
        detail::checkRead();
        return v != 0;
    }
    /// Returns the code point of a Char.
    char32_t asChar() const {
        const uint32_t v = eco_value_char(&v_);
        detail::checkRead();
        return static_cast<char32_t>(v);
    }
    /// Returns a String, or a JSON string, as UTF-8, with U+FFFD for an unpaired surrogate.
    std::string asString() const {
        const std::size_t n = eco_value_string_utf8(&v_, nullptr, 0);
        detail::checkRead();
        std::string out(n, '\0');
        eco_value_string_utf8(&v_, out.data(), n + 1);
        return out;
    }
    /// Returns the length of a String, or a JSON string, in UTF-16 code units.
    std::size_t stringLength() const {
        const std::size_t n = eco_value_string_length(&v_);
        detail::checkRead();
        return n;
    }
    /// How the units of a segment are encoded: `uint16_t` UTF-16 code units, which may include unpaired surrogates,
    /// bytes below 0x80, or the bytes of UTF-8 text.
    enum class Encoding { Utf16 = ECO_ENC_UTF16, Ascii = ECO_ENC_ASCII, Utf8 = ECO_ENC_UTF8 };
    /// One run of the text of a String or a JSON string.
    struct Segment {
        /// The first unit, valid only during the call the segment is given to.
        const void* units;
        /// The number of units, not bytes.
        std::size_t length;
        Encoding encoding;
    };
    /// Calls `f(Segment)` for each run of a String, or a JSON string, in order. The runs of stored text are given as
    /// they are stored, without converting them. A JSON string that stands for a Char is given as UTF-16. If `f`
    /// returns `bool`, false stops the walk. A direct builder and `Port::emit` refuse to be used from inside `f`. An
    /// exception from `f` is not caught here.
    template <class F>
    void forEachSegment(F&& f) const {
        using Fn = std::remove_reference_t<F>;
        auto thunk = [](const void* p, std::size_t n, int enc, void* u) -> int {
            Fn& fn = *static_cast<Fn*>(u);
            const Segment s{p, n, static_cast<Encoding>(enc)};
            if constexpr (std::is_same_v<std::invoke_result_t<Fn&, Segment>, bool>) {
                return fn(s) ? 0 : 1;
            } else {
                fn(s);
                return 0;
            }
        };
        detail::checkCode(eco_value_string_segments(&v_, thunk, &f));
    }
    /// Returns the bytes of a Bytes value, in place. They are valid for as long as this cursor is, and must not be
    /// written.
    std::span<const uint8_t> asBytes() const {
        const uint8_t* d = nullptr;
        std::size_t n = 0;
        eco_value_bytes(&v_, &d, &n);
        detail::checkRead();
        return std::span<const uint8_t>(d, n);
    }
    /// Returns the number of children: a tuple's elements, a record's fields, a constructor's arguments, the elements
    /// of a List, Array or Set, the entries of a Dict, or the elements or members of a JSON array or object. It walks a
    /// List, Dict, Set or JSON value to count.
    uint32_t size() const {
        const uint32_t n = eco_value_count(&v_);
        detail::checkRead();
        return n;
    }
    /// Returns the field `field` of a record, or the value of that member of a JSON object.
    Value operator[](std::string_view field) const {
        eco_value out;
        detail::checkCode(eco_value_field_n(&v_, field.data(), field.size(), &out));
        return Value(out);
    }
    /// Does the same for a NUL-terminated name, which must not be null.
    Value operator[](const char* field) const { return (*this)[std::string_view(field)]; }
    /// Returns the field `f` of a record. Unlike a name given as text, it does not work on a JSON object.
    Value operator[](const Field& f) const {
        const uint32_t i = f.indexIn(type());
        if (i == 0xFFFFFFFFu) throw TypeError("eco: no field `" + std::string(f.name()) + "`");
        return (*this)[i];
    }
    /// Returns child `i`, counting from 0: an element of a tuple, List, Array or JSON array, a record's field in name
    /// order, a constructor's argument, or the value of a JSON object's member. It walks a List or a JSON value from
    /// its start, so use `elements` to visit every one.
    Value operator[](uint32_t i) const {
        eco_value out;
        detail::checkCode(eco_value_at(&v_, i, &out));
        return Value(out);
    }
    /// Does the same for an `int`. A negative index is out of range.
    Value operator[](int i) const { return (*this)[static_cast<uint32_t>(i)]; }
    /// Returns the payload of a Maybe, or `std::nullopt` for `Nothing`.
    std::optional<Value> maybe() const {
        eco_value out;
        const int rc = eco_value_just(&v_, &out);
        if (rc == ECO_VALUE_NOTHING) return std::nullopt;
        detail::checkCode(rc);
        return Value(out);
    }
    /// Returns the name of the constructor a custom type's value was made with, valid while the program's image stays
    /// loaded.
    std::string_view ctorName() const {
        const char* n = eco_value_ctor_name(&v_);
        detail::checkRead();
        return n ? std::string_view(n) : std::string_view();
    }
    /// Returns the index, in the declaration of its type, of the constructor a custom type's value was made with.
    uint32_t ctorIndex() const {
        const uint32_t i = eco_value_ctor_index(&v_);
        detail::checkRead();
        return i;
    }
    /// Returns the value a Dynamic holds, to be read at that value's own type.
    Value dynamicPayload() const {
        eco_value out;
        detail::checkCode(eco_value_dynamic(&v_, &out));
        return Value(out);
    }

    /// The children of a container, to be visited with a range-based `for`: each a `Value`, or a key and value pair if
    /// `Pairs`. The algorithms and views of `std::ranges` do not accept it.
    ///
    /// It holds a cursor, so it is valid only as long as that is. Each `begin` starts a new walk. Starting or advancing
    /// one throws as a read does.
    template <bool Pairs>
    class Range {
    public:
        /// What the range yields.
        using Item = std::conditional_t<Pairs, std::pair<Value, Value>, Value>;
        /// A single-pass iterator. Copies share one walk, so advancing one advances the walk for all, though each keeps
        /// the item it last read.
        class iterator {
        public:
            /// Makes the end iterator.
            iterator() = default;
            /// Starts a walk over the container at `v` and reads its first item.
            explicit iterator(const eco_value& v) : it_(eco_iter_new(&v), &eco_iter_free) {
                if (!it_) detail::checkRead();
                ++*this;
            }
            /// Returns the current item, valid until this iterator is advanced or destroyed. The end iterator has none.
            const Item& operator*() const { return cur_; }
            /// Returns a pointer to the current item, valid as `operator*`'s result is.
            const Item* operator->() const { return &cur_; }
            /// Reads the next item, or becomes the end iterator if there is none.
            iterator& operator++() {
                eco_value a, b;
                const int rc = eco_iter_next(it_.get(), &a, Pairs ? &b : nullptr);
                if (rc < 0) detail::throwStatus(-rc);
                if (rc == 0) {
                    it_.reset();
                } else if constexpr (Pairs) {
                    cur_ = Item(Value(a), Value(b));
                } else {
                    cur_ = Value(a);
                }
                return *this;
            }
            /// Returns whether both are on the same walk, or both are at the end.
            bool operator==(const iterator& o) const { return it_ == o.it_; }
            /// Returns whether they are on different walks, or only one is at the end.
            bool operator!=(const iterator& o) const { return it_ != o.it_; }

        private:
            /// The walk, null at the end.
            std::shared_ptr<eco_iter> it_;
            Item cur_{};
        };
        /// Makes the range of the container at `v`, which is not checked until `begin`.
        explicit Range(const eco_value& v) : v_(v) {}
        /// Starts a walk and returns an iterator at its first item.
        iterator begin() const { return iterator(v_); }
        /// Returns the end iterator.
        iterator end() const { return iterator(); }

    private:
        eco_value v_;
    };
    /// Returns the elements of a List, Array, Set or JSON array, or the keys of a Dict or JSON object, as a range.
    Range<false> elements() const { return Range<false>(v_); }
    /// Returns the entries of a Dict or JSON object as a range of key and value pairs. It must not be used on another
    /// container: that is not refused, and the second value of each pair is then uninitialised.
    Range<true> entries() const { return Range<true>(v_); }

    /// Returns an owned value equal to this one: another reference if this cursor is at the root of an owned value,
    /// otherwise a copy. Throws a plain `Error` on any failure, whether the cursor is no longer valid, the value holds
    /// a function or is a part of a JSON value that does not exist on its own, or the memory reserved for owned values
    /// is used up.
    Owned retain() const;

private:
    eco_value v_{};
};

/// A reference to an owned value: an immutable copy of an Elm value outside the program's heap, which any thread may
/// read.
///
/// `Value::retain` and `Builder::finish` make one. Copying adds a reference, and the value is freed with its last one.
/// A default or moved-from `Owned` is empty. Distinct `Owned` objects may be used on different threads at once, even
/// when they refer to one value.
class Owned {
public:
    /// Makes an empty one.
    Owned() = default;
    /// Takes over the caller's reference to `o`, which may be null.
    explicit Owned(eco_owned_value* o) noexcept : o_(o) {}
    /// Adds a reference to `x`'s value.
    Owned(const Owned& x) noexcept : o_(x.o_) {
        if (o_) eco_value_ref(o_);
    }
    /// Takes over `x`'s reference and leaves `x` empty.
    Owned(Owned&& x) noexcept : o_(std::exchange(x.o_, nullptr)) {}
    /// Drops the reference held and takes over `x`'s, which is a copy of what was assigned unless that was moved.
    Owned& operator=(Owned x) noexcept {
        std::swap(o_, x.o_);
        return *this;
    }
    ~Owned() {
        if (o_) eco_value_unref(o_);
    }
    /// Returns whether it holds a value.
    explicit operator bool() const noexcept { return o_ != nullptr; }
    /// Returns a cursor at the whole value, valid while this `Owned` or a copy of it lives. For an empty one, reading
    /// the cursor throws `ExpiredValue`.
    Value root() const {
        eco_value v;
        eco_value_root(o_, &v);
        return Value(v);
    }
    /// Returns the type of the value. Throws `ExpiredValue` if this is empty.
    Type type() const { return root().type(); }
    /// Returns the C handle without adding a reference, valid while this `Owned` or a copy of it lives, or null if this
    /// is empty.
    eco_owned_value* get() const noexcept { return o_; }
    /// Hands the reference over to the caller, who must drop it, and leaves this empty. Returns null if it was empty.
    eco_owned_value* release() noexcept { return std::exchange(o_, nullptr); }

private:
    /// The value, with one reference held on it, or null.
    eco_owned_value* o_ = nullptr;
};

inline Owned Value::retain() const {
    eco_owned_value* o = eco_value_retain(&v_);
    if (!o) throw Error(eco_last_error());
    return Owned(o);
}

// ---- Inside a delivery ----

/// Returns a fresh cursor at the payload of the delivery in progress on this thread. It is the way back to the payload
/// after a direct builder's call has made the earlier cursors stale. Throws `TypeError` outside a delivery.
inline Value callbackPayload() {
    eco_value v;
    if (const int rc = eco_callback_payload(&v); rc != ECO_VALUE_OK) detail::checkCode(rc);
    return Value(v);
}

/// A borrowed value kept reachable until the current delivery returns, whatever is collected.
///
/// It is only a number, so it is cheap to copy and nothing happens when it is destroyed. It is of use only in the
/// delivery that made it: in a later one it may name another value, which nothing checks.
class Pin {
public:
    /// Pins the value at `v`, which must be fresh: read, pin, then build. Throws `TypeError` outside a delivery, for an
    /// owned value, which needs no pin, and for a part of a JSON value that does not exist on its own. Throws
    /// `StaleValue` or `ExpiredValue` if `v` is no longer valid.
    explicit Pin(const Value& v) {
        if (const int rc = eco_value_pin(&v.raw(), &h_); rc != ECO_VALUE_OK) detail::checkCode(rc);
    }
    /// Returns a fresh cursor at the value. Throws `TypeError` outside a delivery, or in a later one that has not
    /// pinned as many values.
    Value get() const {
        eco_value v;
        if (const int rc = eco_handle_value(h_, &v); rc != ECO_VALUE_OK) detail::checkCode(rc);
        return Value(v);
    }
    /// Returns the C handle.
    eco_handle handle() const noexcept { return h_; }

private:
    eco_handle h_ = 0;
};

class Port;

/// Makes one value of a type of the program from its parts, checking each against the type expected in its place.
///
/// A build error is not thrown. The first one is kept, `status` and `error` report it, and whatever is added afterwards
/// does not change it. The functions that add a part return the builder, so that calls can be chained. Exceptions still
/// come from the functions the caller passes in, from a `Pin` that cannot be read, and from failed allocations.
///
/// A snapshot builder makes an owned value, and may be used on any thread, by one at a time. A direct builder
/// (`direct`) writes into the program's heap. Destroying a builder frees the C builder it still holds, with what that
/// has built, which for a direct builder must happen on the eco thread. It can be moved but not copied. Moving from it,
/// sending it and releasing it take the C builder away, and so does `finish`, unless the build had already failed.
/// After any of these, no more parts are to be added to it unless another builder is assigned to it.
class Builder {
public:
    /// Makes a snapshot builder for a value of type `t`. If `t` is no type, `ok` is true until the first part is added
    /// or `finish` is called, which then fails with `BuildStatus::Type`.
    explicit Builder(Type t) : b_(eco_builder_new(t.id())) {}
    /// Makes a snapshot builder for `p`'s payload type. If `p` is not a registered incoming port, it has already failed
    /// with `BuildStatus::NotAPort`.
    explicit Builder(const Port& p);
    /// Returns a direct builder for `p`'s payload type, which writes straight into the program's heap. It may be used
    /// only inside the delivery that makes it, on the eco thread, and can only be sent, to `p`: `finish` refuses it.
    ///
    /// Any of its calls may collect, which makes earlier borrowed cursors stale. So read what is needed and `Pin` what
    /// will be put first. It has already failed with `BuildStatus::NotAPort` if `p` is not a registered incoming port,
    /// and with `BuildStatus::NotInCallback` outside a delivery.
    static Builder direct(const Port& p);
    /// Takes over `o`'s build and error.
    Builder(Builder&& o) noexcept
        : b_(std::exchange(o.b_, nullptr)), status_(o.status_), error_(std::move(o.error_)) {}
    /// Discards the build held, and takes over `o`'s build and error.
    Builder& operator=(Builder&& o) noexcept {
        if (this != &o) {
            if (b_) eco_builder_free(b_);
            b_ = std::exchange(o.b_, nullptr);
            status_ = o.status_;
            error_ = std::move(o.error_);
        }
        return *this;
    }
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;
    ~Builder() {
        if (b_) eco_builder_free(b_);
    }

    // ---- Scalars ----

    /// Puts an Int, or a number where a `Json.Value` is expected. An unsigned value above the largest Int fails with
    /// `BuildStatus::Type`.
    template <class T>
        requires detail::IntLike<T>
    Builder& put(T v) {
        if constexpr (std::is_unsigned_v<T>) {
            if (static_cast<unsigned long long>(v) > 0x7FFFFFFFFFFFFFFFull)
                return refuse("eco: an unsigned value above the largest Int");
        }
        return call(eco_put_int(b_, static_cast<int64_t>(v)));
    }
    /// Puts a Float, or a number where a `Json.Value` is expected, NaN becoming JSON null.
    template <class T>
        requires std::is_floating_point_v<T>
    Builder& put(T v) { return call(eco_put_float(b_, static_cast<double>(v))); }
    /// Puts a Bool, or a boolean where a `Json.Value` is expected.
    Builder& put(bool v) { return call(eco_put_bool(b_, v ? 1 : 0)); }
    /// Puts a String, or a string where a `Json.Value` is expected, copied from UTF-8. Invalid UTF-8 is not refused.
    Builder& put(std::string_view utf8) { return call(eco_put_string_utf8(b_, utf8.data(), utf8.size())); }
    /// Does the same for a NUL-terminated text, which must not be null.
    Builder& put(const char* utf8) { return put(std::string_view(utf8)); }
    /// Does the same for a NUL-terminated text, which must not be null.
    Builder& put(char* utf8) { return put(std::string_view(utf8)); }
    /// Puts a String, or a string where a `Json.Value` is expected, copied from UTF-16.
    Builder& put(std::u16string_view utf16) {
        return call(eco_put_string_utf16(b_, reinterpret_cast<const uint16_t*>(utf16.data()), utf16.size()));
    }
    /// Does the same for a NUL-terminated text, which must not be null.
    Builder& put(const char16_t* utf16) { return put(std::u16string_view(utf16)); }
    /// Deleted, so that any other pointer is an error rather than a Bool.
    template <class T>
    Builder& put(T*) = delete;
    /// Deleted: `nothing` and `jsonNull` say what is meant.
    Builder& put(std::nullptr_t) = delete;
    /// Deleted for a character, which could mean a Char or an Int: use `putChar`, or convert it to `int`.
    template <class T>
        requires detail::CharType<T>
    Builder& put(T) = delete;
    /// Deleted for lambdas and other class types, so that none is put as a Bool through its `operator bool`.
    template <class T>
        requires(std::is_class_v<std::remove_cvref_t<T>> && !detail::StringLike<T>)
    Builder& put(T&&) = delete;
    /// Puts a Char. The code point is not checked.
    Builder& putChar(char32_t c) { return call(eco_put_char(b_, static_cast<uint32_t>(c))); }
    /// Puts the unit value, `()`.
    Builder& putUnit() { return call(eco_put_unit(b_)); }

    // ---- Bytes ----

    /// Puts a Bytes value copied from `b`.
    Builder& putBytes(std::span<const uint8_t> b) { return call(eco_put_bytes(b_, b.data(), b.size())); }
    /// Puts a Bytes value that reads `b` in place, from memory the caller lends until `release(ctx)` is called. The
    /// terms, and the thread `release` runs on, are those of `eco_put_bytes_lent`.
    Builder& putBytesLent(std::span<const uint8_t> b, eco_port_release release, void* ctx) {
        return call(eco_put_bytes_lent(b_, b.data(), b.size(), release, ctx));
    }
    /// Puts a Bytes value that reads `b` in place.
    ///
    /// `b` lies in memory that `owner` keeps alive, such as a `std::vector` or a `std::shared_ptr`. `owner` is moved,
    /// or copied, to the heap, which must leave `b` where it is. It is destroyed when the memory is released, or at
    /// once if the builder refuses the part.
    ///
    /// This must not be called in a record with no field selected: `owner` may then be destroyed twice.
    template <class Owner>
    Builder& putBytesLent(std::span<const uint8_t> b, Owner&& owner) {
        using O = std::decay_t<Owner>;
        auto* keep = new O(std::forward<Owner>(owner));
        const int rc = eco_put_bytes_lent(b_, b.data(), b.size(), [](void* p) { delete static_cast<O*>(p); }, keep);
        if (rc != 0) delete keep;
        return call(rc);
    }
    /// Puts a String that reads `units` in place, from memory lent on the terms of `eco_put_string_utf16_lent`.
    Builder& putStringLent(std::u16string_view units, eco_port_release release, void* ctx) {
        return call(eco_put_string_utf16_lent(b_, reinterpret_cast<const uint16_t*>(units.data()), units.size(),
                                              release, ctx));
    }
    /// Puts a String that reads `units` in place.
    ///
    /// `units` lies in memory that `owner` keeps alive, such as a `std::vector` or a `std::shared_ptr`. `owner` is
    /// moved, or copied, to the heap, which must leave `units` where it is. It is destroyed when the memory is
    /// released, or at once if the builder refuses the part.
    ///
    /// This must not be called in a record with no field selected: `owner` may then be destroyed twice.
    template <class Owner>
    Builder& putStringLent(std::u16string_view units, Owner&& owner) {
        using O = std::decay_t<Owner>;
        auto* keep = new O(std::forward<Owner>(owner));
        const int rc = eco_put_string_utf16_lent(b_, reinterpret_cast<const uint16_t*>(units.data()), units.size(),
                                                 [](void* p) { delete static_cast<O*>(p); }, keep);
        if (rc != 0) delete keep;
        return call(rc);
    }
    /// Puts a Bytes value that `fill` writes in place. `fill(std::span<uint8_t>)` is given `capacity` bytes and returns
    /// how many it wrote, or `kFillCancel`, which fails the build with `BuildStatus::Cancelled`. The span is valid only
    /// during the call. An exception from `fill` is not caught here, unlike in `Port::emit`.
    template <class F>
    Builder& putBytesFill(std::size_t capacity, F&& fill) {
        using Fn = std::remove_reference_t<F>;
        return call(eco_put_bytes_fill(
            b_, capacity,
            [](uint8_t* out, std::size_t cap, void* u) -> std::size_t {
                return (*static_cast<Fn*>(u))(std::span<uint8_t>(out, cap));
            },
            &fill));
    }
    /// Does the same as the overload for a `Value`, for a pinned Bytes value. Throws as `Pin::get` does.
    template <class F>
    Builder& putBytesFillFrom(const Pin& src, std::size_t capacity, F&& fill) {
        return putBytesFillFrom(src.get(), capacity, std::forward<F>(fill));
    }
    /// Puts a Bytes value that `fill` writes in place while it reads the Bytes value `src`, which must be valid at the
    /// call. `fill(std::span<const uint8_t> in, std::span<uint8_t> out)` returns as `putBytesFill`'s does. In a direct
    /// build this is the way to read one Bytes value while writing another, because allocating the new one may move the
    /// old.
    template <class F>
    Builder& putBytesFillFrom(const Value& src, std::size_t capacity, F&& fill) {
        using Fn = std::remove_reference_t<F>;
        return call(eco_put_bytes_fill_from(
            b_, &src.raw(), capacity,
            [](const uint8_t* in, std::size_t inLen, uint8_t* out, std::size_t cap, void* u) -> std::size_t {
                return (*static_cast<Fn*>(u))(std::span<const uint8_t>(in, inLen), std::span<uint8_t>(out, cap));
            },
            &fill));
    }

    // ---- Existing values ----

    /// Puts the value at `v`, which must be valid at the call and of the type expected here. A snapshot builder copies
    /// it. A direct builder shares a borrowed value and copies an owned one.
    Builder& putValue(const Value& v) { return call(eco_put_value(b_, &v.raw())); }
    /// Puts the pinned value. In a direct build it is the way to share a part of the payload. Throws as `Pin::get`
    /// does.
    Builder& putValue(const Pin& p) { return putValue(p.get()); }

    // ---- Structure ----
    //
    // The functions here that begin a container (`list`, `array`, `tuple`, `set`, `record`, `just`, `dict`,
    // `dynamic`, and `ctor` with arguments) take a function that puts the parts. It is called with the builder, once
    // and before the call returns, and not at all if the container is refused or the build has already failed. If it
    // then returns and no error is recorded, `eco_end` is called, so there is none to forget.

    /// Puts a List, whose elements `children` puts.
    template <class F>
    Builder& list(F&& children) { return nest(eco_begin_list(b_), children); }
    /// Puts an Array, whose elements `children` puts.
    template <class F>
    Builder& array(F&& children) { return nest(eco_begin_array(b_), children); }
    /// Puts a tuple, whose elements `children` puts in order.
    template <class F>
    Builder& tuple(F&& children) { return nest(eco_begin_tuple(b_), children); }
    /// Puts a Set, whose elements `children` puts in any order. A repeated element counts once.
    template <class F>
    Builder& set(F&& children) { return nest(eco_begin_set(b_), children); }
    /// Puts a record. `fields` calls `field` once for each of its fields, in any order.
    template <class F>
    Builder& record(F&& fields) { return nest(eco_begin_record(b_), fields); }
    /// Puts the field `name` of the record being built. `value` is a scalar or a function that puts the value.
    template <class T>
    Builder& field(std::string_view name, T&& value) {
        if (!call(eco_field_n(b_, name.data(), name.size())).ok()) return *this;
        return item(std::forward<T>(value));
    }
    /// Puts the constructor `name`, whose arguments `args` puts in order. A constructor without arguments is refused,
    /// and so may be the one constructor of a type if it takes one argument: `eco_begin_ctor` says what to put then.
    template <class F>
    Builder& ctor(std::string_view name, F&& args) { return nest(eco_begin_ctor_n(b_, name.data(), name.size()), args); }
    /// Puts the constructor `name`, which must be one without arguments.
    Builder& ctor(std::string_view name) { return call(eco_put_ctor_n(b_, name.data(), name.size())); }
    /// Does the same for a NUL-terminated name, which must not be null.
    Builder& ctor(const char* name) { return ctor(std::string_view(name)); }
    /// Puts a `Just`, whose payload `payload` puts.
    template <class F>
    Builder& just(F&& payload) { return nest(eco_begin_just(b_), payload); }
    /// Puts `Nothing`.
    Builder& nothing() { return call(eco_put_nothing(b_)); }
    /// Puts a Dict. `entries` calls `entry` for each entry, in any order. A key given twice keeps its last value.
    template <class F>
    Builder& dict(F&& entries) { return nest(eco_begin_dict(b_), entries); }
    /// Puts an entry of the Dict being built. `key` and `value` are each a scalar or a function that puts the value.
    template <class K, class V>
    Builder& entry(K&& key, V&& value) {
        item(std::forward<K>(key));
        return item(std::forward<V>(value));
    }
    /// Puts a Dynamic, whose value, of type `inner`, `payload` puts. A type that holds functions is refused.
    template <class F>
    Builder& dynamic(Type inner, F&& payload) { return nest(eco_begin_dynamic(b_, inner.id()), payload); }

    // ---- JSON ----
    //
    // Other than `jsonMember`, these are accepted only where a `Json.Value` is expected.

    /// Puts JSON null.
    Builder& jsonNull() { return call(eco_json_null(b_)); }
    /// Puts a JSON boolean.
    Builder& jsonBool(bool v) { return call(eco_json_bool(b_, v ? 1 : 0)); }
    /// Puts a JSON number.
    Builder& jsonInt(int64_t v) { return call(eco_json_int(b_, v)); }
    /// Puts a JSON number, or null if `v` is NaN.
    Builder& jsonFloat(double v) { return call(eco_json_float(b_, v)); }
    /// Puts a JSON string, copied from UTF-8. Invalid UTF-8 is not refused.
    Builder& jsonString(std::string_view utf8) { return call(eco_json_string_utf8(b_, utf8.data(), utf8.size())); }
    /// Puts a JSON array, whose elements `elements` puts.
    template <class F>
    Builder& jsonArray(F&& elements) { return nest(eco_json_begin_array(b_), elements); }
    /// Puts a JSON object. `members` calls `jsonMember` for each member. Keys that are array indexes come first, in
    /// ascending order, and the rest in the order given. A key given twice keeps its first place and its last value.
    template <class F>
    Builder& jsonObject(F&& members) { return nest(eco_json_begin_object(b_), members); }
    /// Puts a member of the JSON object being built. `value` is a number, boolean or string, `nullptr` for null, or a
    /// function that puts the value.
    template <class T>
    Builder& jsonMember(std::string_view key, T&& value) {
        if (!call(eco_json_key_utf8(b_, key.data(), key.size())).ok()) return *this;
        if constexpr (std::is_same_v<std::remove_cvref_t<T>, std::nullptr_t>) {
            return jsonNull();
        } else {
            return item(std::forward<T>(value));
        }
    }

    // ---- State ----

    /// Returns whether no error has been recorded. It stays true after the builder is finished, sent or moved from
    /// without one.
    bool ok() const noexcept { return status_ == BuildStatus::Ok; }
    /// Returns the first error, or `BuildStatus::Ok`.
    BuildStatus status() const noexcept { return status_; }
    /// Returns the reason for the first error, or an empty text. The reference is valid until the builder is next
    /// changed or destroyed.
    const std::string& error() const noexcept { return error_; }
    /// Returns the value a snapshot builder has built, or an empty `Owned` if the build has failed, is not complete or
    /// is direct, with `status` and `error` saying why. If the build had failed before the call, this object keeps its
    /// C builder, so a direct one must still be destroyed on the eco thread. Call it once: a second call may return an
    /// empty `Owned` with no error.
    Owned finish() {
        if (!ok()) return Owned();
        eco_owned_value* o = eco_builder_finish(std::exchange(b_, nullptr));
        if (!o) {
            status_ = static_cast<BuildStatus>(eco_last_build_status());
            error_ = eco_last_error();
        }
        return Owned(o);
    }
    /// Returns the C builder, still held by this object and valid as long as it is, or null if there is none. An error
    /// from a C call made on it is not seen here until a later call fails too.
    eco_builder* raw() const noexcept { return b_; }
    /// Hands the C builder over to the caller, who must finish, send or free it. Returns null if there is none. An
    /// error recorded here, but not by the C builder, stays only here.
    eco_builder* release() noexcept { return std::exchange(b_, nullptr); }

private:
    /// Records `rc`, the result of a C call on `b_`, with its reason, if it is the first error.
    Builder& call(int rc) {
        if (rc != ECO_BUILD_OK && status_ == BuildStatus::Ok) {
            status_ = static_cast<BuildStatus>(rc);
            error_ = b_ ? eco_builder_error(b_) : eco_last_error();
        }
        return *this;
    }
    /// Records `BuildStatus::Type` with the reason `why`, if it is the first error. The C builder does not learn of it.
    Builder& refuse(const char* why) {
        if (status_ == BuildStatus::Ok) {
            status_ = BuildStatus::Type;
            error_ = why;
        }
        return *this;
    }
    /// Puts a structure's parts with `children` and closes it. `rc` is the result of the C call that began it. Does
    /// nothing more once there is an error.
    template <class F>
    Builder& nest(int rc, F& children) {
        if (!call(rc).ok()) return *this;
        static_assert(std::is_invocable_v<F&, Builder&>, "a structure's children are built by a function(eco::Builder&)");
        children(*this);
        if (!ok()) return *this;
        return call(eco_end(b_));
    }
    /// Puts `value`: calls it with this builder if it is a function, and puts it as a scalar otherwise.
    template <class T>
    Builder& item(T&& value) {
        using U = std::remove_cvref_t<T>;
        if constexpr (std::is_class_v<U> && !detail::StringLike<T>) {
            static_assert(std::is_invocable_v<T&, Builder&>,
                          "a field's or entry's value is a scalar or a function(eco::Builder&) that builds it");
            value(*this);
            return *this;
        } else {
            return put(std::forward<T>(value));
        }
    }

    /// The C builder, owned, or null once it is handed over.
    eco_builder* b_;
    BuildStatus status_ = BuildStatus::Ok;
    std::string error_;
};

// ---- Ports ----

/// Which way a port goes, with the numbers of `ECO_PORT_*`. A port that the program has not registered is
/// `Unregistered`.
enum class PortKind { Unregistered = ECO_PORT_UNREGISTERED, In = ECO_PORT_IN, Out = ECO_PORT_OUT };

/// What a send did, with the numbers the C sends return. `NotAPort` means that the port is not a registered incoming
/// port, or not one of type `Bytes` for `Port::sendBuffer`, or that the program has stopped. The `Port::send` functions
/// also give it for some values and builders, as they describe. `Rejected` means that the value was not built, or does
/// not fit the port's type.
enum class SendCode { Queued = 0, NotAPort = 1, Rejected = 2 };
/// The outcome of a send.
struct SendResult {
    SendCode code = SendCode::NotAPort;
    /// Why the send was `Rejected`. Empty when queued, and usually for `NotAPort`.
    std::string message;
    /// Returns whether the value was queued.
    explicit operator bool() const noexcept { return code == SendCode::Queued; }
};

/// What `Port::emit` did: the `ECO_EMIT_*` codes, with the same numbers.
enum class EmitResult {
    Queued = ECO_EMIT_QUEUED,
    NotAPort = ECO_EMIT_NOT_A_PORT,
    Cancelled = ECO_EMIT_CANCELLED,
    Overrun = ECO_EMIT_OVERRUN,
    Nested = ECO_EMIT_NESTED,
    NoMemory = ECO_EMIT_NO_MEMORY,
};

class Port;

namespace detail {

/// A function that receives an exception that left a callback: the port, and the exception, or null if it is not a
/// `std::exception`. It is called on the thread that ran the callback, inside the catch block, and the exception is
/// valid only during the call. Calls on different threads may overlap.
using CallbackErrorHandler = std::function<void(const Port& port, const std::exception* e)>;

/// Guards `g_handler`, for reading and writing. It is not held while the handler runs.
inline std::mutex g_handlerMutex;
/// The callback error handler, empty for the default.
inline CallbackErrorHandler g_handler;

/// Gives an exception that left a callback of `port` to the callback error handler. `e` is null if it is not a
/// `std::exception`. Prints it to stderr if no handler is set or the handler itself throws.
void reportCallbackError(eco_port* port, const std::exception* e);

/// The C callbacks of a subscription whose callable has type `Fn`. Each type has its own, and each subscription its own
/// `Box`, so that the callback and `user` pointer together identify one subscription.
template <class Fn>
struct SubscriberThunks {
    /// The callable, on the heap as the subscription's `user` pointer, with the port to name in an error.
    struct Box {
        Fn fn;
        eco_port* port;
    };
    /// Calls the callable in the `Box` at `user`, and reports an exception that leaves it.
    static void call(const eco_value* payload, void* user) {
        Box& box = *static_cast<Box*>(user);
        try {
            box.fn(Value(*payload));
        } catch (const std::exception& e) {
            reportCallbackError(box.port, &e);
        } catch (...) {
            reportCallbackError(box.port, nullptr);
        }
    }
    /// Deletes the `Box` at `user`.
    static void destroy(void* user) { delete static_cast<Box*>(user); }
};

}  // namespace detail

/// A subscription to an outgoing port, made by `Port::subscribe`. It ends when this object is destroyed or cancelled,
/// or another subscription is assigned to it. It can be moved but not copied. A default or moved-from one holds no
/// subscription.
class Subscription {
public:
    /// Makes one that holds no subscription.
    Subscription() noexcept = default;
    /// Takes over `other`'s subscription.
    Subscription(Subscription&& other) noexcept { *this = std::move(other); }
    /// Ends the subscription held, and takes over `other`'s.
    Subscription& operator=(Subscription&& other) noexcept {
        if (this != &other) {
            cancel();
            port_ = std::exchange(other.port_, nullptr);
            cb_ = std::exchange(other.cb_, nullptr);
            user_ = std::exchange(other.user_, nullptr);
        }
        return *this;
    }
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;
    ~Subscription() { cancel(); }

    /// Ends the subscription, if there is one. If the port is delivering a value at the time, on another thread or in
    /// another of its subscribers, the callable may still be called with that value.
    void cancel() noexcept {
        if (port_) eco_port_unsubscribe_value(port_, cb_, user_);
        port_ = nullptr;
        cb_ = nullptr;
        user_ = nullptr;
    }
    /// Returns whether it holds a subscription.
    explicit operator bool() const noexcept { return port_ != nullptr; }

private:
    friend class Port;
    /// Takes over the subscription of `cb` with `user` to `port`.
    Subscription(eco_port* port, eco_value_callback cb, void* user) noexcept : port_(port), cb_(cb), user_(user) {}
    /// The port subscribed to, or null for no subscription. The other two members are then null too.
    eco_port* port_ = nullptr;
    eco_value_callback cb_ = nullptr;
    /// The `Box` with the callable. The runtime deletes it, not this object.
    void* user_ = nullptr;
};

/// A port, by handle. It is cheap to copy, is valid for the rest of the process and may be used on any thread.
///
/// It may be made before the program has registered the port, or for a name it never registers. Sends then fail until
/// the port is registered. The functions that send may be called from any thread but not from the idle hook.
class Port {
public:
    /// Makes the handle of the port named `name`. Throws `std::invalid_argument` if `name` is null.
    explicit Port(const char* name) : port_(eco_port_get(name)) {
        if (!port_) throw std::invalid_argument("eco: a port name must not be null");
    }
    /// Wraps `handle`. Throws `std::invalid_argument` if it is null.
    explicit Port(eco_port* handle) : port_(handle) {
        if (!port_) throw std::invalid_argument("eco: a null port handle");
    }

    /// Returns the name, valid for the rest of the process.
    const char* name() const noexcept { return eco_port_get_name(port_); }
    /// Returns which way the port goes, or `PortKind::Unregistered`.
    PortKind kind() const noexcept { return static_cast<PortKind>(eco_port_kind(port_)); }
    /// Returns the payload type, or no type until the port is registered.
    Type type() const { return Type(eco_port_type(port_)); }
    /// Returns the C handle, never null and valid for the rest of the process.
    eco_port* handle() const noexcept { return port_; }

    /// Subscribes `onValue`, a callable taking `const eco::Value&`, to an outgoing port. The cursor it is given is
    /// valid only during the call.
    ///
    /// A port keeps the values sent on it until it has its first subscriber, except any that cannot be kept, as
    /// `eco_port_subscribe_value` describes. That subscriber is called with those kept, on the calling thread, with
    /// owned cursors, before this returns. Later calls are deliveries on the eco thread. The callable is copied or
    /// moved to the heap, and destroyed by the runtime once no delivery can reach it.
    ///
    /// Throws `std::invalid_argument` if the port is a registered incoming port.
    template <class F>
    Subscription subscribe(F&& onValue) const {
        using Fn = std::decay_t<F>;
        static_assert(std::is_invocable_v<Fn&, const Value&>, "a subscriber is a function(const eco::Value&)");
        using Thunks = detail::SubscriberThunks<Fn>;
        auto* box = new typename Thunks::Box{Fn(std::forward<F>(onValue)), port_};
        if (eco_port_subscribe_value(port_, &Thunks::call, box, &Thunks::destroy) != 0) {
            delete box;
            throw std::invalid_argument(std::string("eco: port '") + name() + "' is an incoming port");
        }
        return Subscription(port_, &Thunks::call, box);
    }

    /// Finishes `b` and sends its value on an incoming port. `b` is consumed in every case. A direct builder is sent
    /// from inside its delivery.
    ///
    /// The result is also `SendCode::NotAPort` if `b` was made for a port that was not a registered incoming one, or if
    /// it has no error but was already finished, sent, released or moved from.
    SendResult send(Builder&& b) const {
        Builder taken = std::move(b);
        if (!taken.ok())
            return {taken.status() == BuildStatus::NotAPort ? SendCode::NotAPort : SendCode::Rejected, taken.error()};
        return result(eco_port_send_builder(port_, taken.release()));
    }
    /// Sends the value `v` holds on an incoming port, to be copied into the program's heap. An empty `v` gives
    /// `SendCode::NotAPort`.
    SendResult send(Owned v) const { return result(eco_port_send_value(port_, v.release())); }

    /// Sends `bytes`, which must be less than 4 GiB, on an incoming port of type `Bytes` without copying them first.
    /// The program reads a large payload in place for as long as it holds it, and a small one is copied when it is
    /// delivered. The vector is freed after that. If the send fails, `bytes` has its contents back.
    SendResult sendBuffer(std::vector<uint8_t>&& bytes) const {
        auto* held = new std::vector<uint8_t>(std::move(bytes));
        const int rc = eco_port_send_buffer(port_, held->data(), held->size(),
                                            [](void* p) { delete static_cast<std::vector<uint8_t>*>(p); }, held);
        if (rc != 0) {
            bytes = std::move(*held);
            delete held;
        }
        return result(rc);
    }
    /// Sends `bytes` on an incoming port of type `Bytes`, lent until `release(ctx)` is called, or copied at once if
    /// `release` is null, as `eco_port_send_buffer` describes. If the send fails, `release` is not called.
    SendResult sendBuffer(std::span<const uint8_t> bytes, eco_port_release release, void* ctx) const {
        return result(eco_port_send_buffer(port_, bytes.data(), bytes.size(), release, ctx));
    }

    /// Sends what `fill` writes on an incoming port of type `Bytes`. `fill` is given a span of `capacity` bytes, a
    /// `std::span<uint8_t>` or, if it does not take that, a `std::span<std::byte>`, valid only during the call. It
    /// returns the number of bytes it wrote as a `std::size_t`, or as a `std::optional<std::size_t>` with
    /// `std::nullopt` to send nothing.
    ///
    /// `fill` is called at most once, before this returns, and not at all if the port is not a registered incoming
    /// port of type `Bytes`. If the program has stopped, `fill` may still be called, and what it wrote is dropped.
    /// Inside a delivery the span is the new Bytes value itself, in the program's heap, when the memory can be had
    /// without a collection. If `fill` throws, nothing is sent and the exception is rethrown from here.
    template <class F>
    EmitResult emit(std::size_t capacity, F&& fill) const {
        using Fill = std::remove_reference_t<F>;
        // The span `fill` takes.
        using Span = std::conditional_t<std::is_invocable_v<Fill&, std::span<uint8_t>>, std::span<uint8_t>,
                                        std::span<std::byte>>;
        using Elem = typename Span::element_type;
        using R = std::invoke_result_t<Fill&, Span>;
        static_assert(std::is_convertible_v<R, std::size_t> || std::is_same_v<R, std::optional<std::size_t>>,
                      "a fill function returns std::size_t or std::optional<std::size_t>");
        struct Ctx {
            Fill* fill;
            std::exception_ptr error;
        } ctx{&fill, nullptr};
        eco_bytes_fill thunk = [](uint8_t* out, std::size_t cap, void* user) -> std::size_t {
            Ctx& c = *static_cast<Ctx*>(user);
            try {
                Span span(reinterpret_cast<Elem*>(out), cap);
                if constexpr (std::is_same_v<R, std::optional<std::size_t>>) {
                    std::optional<std::size_t> n = (*c.fill)(span);
                    return n ? *n : ECO_FILL_CANCEL;
                } else {
                    return static_cast<std::size_t>((*c.fill)(span));
                }
            } catch (...) {
                c.error = std::current_exception();
                return ECO_FILL_CANCEL;
            }
        };
        const int rc = eco_port_emit(port_, capacity, thunk, &ctx);
        if (ctx.error) std::rethrow_exception(ctx.error);
        return static_cast<EmitResult>(rc);
    }

private:
    /// Returns the result for `rc`, which a C send has just returned on this thread.
    static SendResult result(int rc) {
        SendResult r;
        r.code = static_cast<SendCode>(rc);
        if (rc == 2) r.message = eco_last_error();
        return r;
    }
    /// The C handle, never null.
    eco_port* port_;
};

inline Builder::Builder(const Port& p) : b_(eco_builder_for_port(p.handle())) {
    if (const int rc = eco_builder_status(b_); rc != ECO_BUILD_OK) {
        status_ = static_cast<BuildStatus>(rc);
        error_ = eco_builder_error(b_);
    }
}

inline Builder Builder::direct(const Port& p) {
    Builder b{Type()};
    eco_builder_free(b.b_);
    b.b_ = eco_builder_new_direct(p.handle());
    if (const int rc = eco_builder_status(b.b_); rc != ECO_BUILD_OK) {
        b.status_ = static_cast<BuildStatus>(rc);
        b.error_ = eco_builder_error(b.b_);
    }
    return b;
}

// ---- The application ----

/// Starts the program as `eco_app_start` does, and returns its result: 0, or an `ECO_APP_ERR_*` code. `flags` stays the
/// caller's. A null pointer or an empty `Owned` gives no flags.
inline int start(int argc, char** argv, const Owned* flags = nullptr) {
    return eco_app_start(argc, argv, flags ? flags->get() : nullptr);
}
/// Asks the program to stop, as `eco_app_stop` does, and returns without waiting. It may be called from a port's
/// callback.
inline void stop() { eco_app_stop(); }
/// Waits for the program to finish and returns its exit code, as `eco_app_join` does. It must not be called on the eco
/// thread, so not from a delivery.
inline int join() { return eco_app_join(); }
/// Returns whether the program is waiting for, or has yet to handle, something other than the host, as
/// `eco_app_is_busy` does.
inline bool isBusy() { return eco_app_is_busy() != 0; }
/// Returns the text of the calling thread's last recorded failure, or an empty text. The pointer is valid until the
/// thread's next failure, or until the thread ends.
inline const char* lastError() { return eco_last_error(); }
/// Returns the type of the flags the program takes from its host, or no type if it takes none.
inline Type flagsType() { return Type(eco_flags_type()); }
/// Returns whether the calling thread is inside a delivery. The calls a new subscriber gets for values kept before it
/// subscribed are not deliveries.
inline bool inDelivery() { return eco_in_delivery() != 0; }

/// Sets the callback error handler, which is given each exception that leaves a subscriber's callable: the port, and
/// the exception, or null if it is not a `std::exception`. It runs on the thread that ran the callable. If it throws,
/// or if none is set, the port's name and the exception's `what()` are printed to stderr. An empty `handler` restores
/// that default. May be called from any thread.
inline void setCallbackErrorHandler(std::function<void(const Port& port, const std::exception* e)> handler) {
    std::lock_guard<std::mutex> lock(detail::g_handlerMutex);
    detail::g_handler = std::move(handler);
}

inline void detail::reportCallbackError(eco_port* port, const std::exception* e) {
    CallbackErrorHandler h;
    {
        std::lock_guard<std::mutex> lock(g_handlerMutex);
        h = g_handler;
    }
    if (h) {
        try {
            h(Port(port), e);
            return;
        } catch (...) {
            // A handler that throws falls back to the default.
        }
    }
    std::fprintf(stderr, "eco: an exception escaped a callback of port '%s'%s%s\n", eco_port_get_name(port),
                 e ? ": " : "", e ? e->what() : "");
    std::fflush(stderr);
}

}  // namespace eco

#endif  // ECO_EMBED_HPP
