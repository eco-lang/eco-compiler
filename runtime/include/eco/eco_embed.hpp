// A C++20 layer over `eco/eco_embed.h`, the interface through which a host application runs a program compiled
// by Eco as a library. It adds nothing the C functions cannot do; it makes the safe way to use them the easy way
// (plans/native-port-values.md, "The C++ layer").
//
// Values are read through `Value`, a cursor whose reads throw an `eco::Error` on a programming error (the wrong
// kind, a missing field, a cursor whose callback has returned). They are kept as `Owned` values and built with a
// `Builder`, which never throws: its first error sticks and comes back from `finish` or a send.
//
// A `Port` is a handle, resolved from its name once, cheap to copy, valid for the life of the process and usable on
// any thread. An outgoing port's `subscribe` takes any callable and returns a `Subscription`, which unsubscribes
// when it is destroyed. The runtime, not the `Subscription`, deletes the callable, once no delivery can reach it,
// so ending a subscription never frees a callback that is still running. An exception thrown by a callback is
// caught at the boundary and handed to the callback error handler (`setCallbackErrorHandler`), which by default
// prints it; the delivery goes on with the next subscriber.
//
// Callbacks run on the eco thread while the program waits for them. No garbage collection runs during one except
// inside a direct builder's calls (`Builder::direct`): until the first such call the payload's cursor, and spans
// read from it, stay valid; after it they throw StaleValue, and `callbackPayload()` and `Pin` give fresh ones.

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

// ================================================================================================================
// Values (plans/native-port-values.md, "The C++ layer")
//
// A thin layer over the C value API. Reads throw: a port's type is fixed when the program is compiled, so reading
// the wrong kind, a missing field, or a stale or expired cursor is a programming error (`eco::TypeError`,
// `eco::StaleValue`, `eco::ExpiredValue`). Builders never throw: building from dynamic data can fail as an ordinary
// outcome, so a builder's first error sticks, later calls do nothing, and `finish()` (or a send) reports it.
// ================================================================================================================

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
// A read of the wrong kind, a missing field or constructor, an index out of range.
class TypeError : public Error {
public:
    using Error::Error;
};
// A collection ran since the cursor was made (a direct build): take the value again.
class StaleValue : public Error {
public:
    using Error::Error;
};
// The cursor's delivery has returned, or this is not the eco thread.
class ExpiredValue : public Error {
public:
    using Error::Error;
};

enum class Kind {
    Int = ECO_INT, Float, Char, Bool, Unit, String, Bytes, List, Array, Tuple, Record, Maybe, Custom, Dict, Set, Json,
    Dynamic, Opaque
};
enum class JsonKind { Null = ECO_JSON_NULL, Bool, Int, Float, String, Array, Object };
enum class Status {
    Ok = ECO_VALUE_OK, Expired, Stale, NotPinnable, WrongKind, NoSuchField, OutOfRange, Nothing, NotInCallback
};
enum class BuildStatus {
    Ok = ECO_BUILD_OK, Type, Expired, Cancelled, NoSpace, NotInCallback, NotAPort, WrongPort, Overrun, Incomplete, InFill,
    DirectFinish
};
inline constexpr std::size_t kFillCancel = ECO_FILL_CANCEL;

namespace detail {

[[noreturn]] inline void throwStatus(int status) {
    const char* why = eco_last_error();
    switch (status) {
        case ECO_VALUE_EXPIRED: throw ExpiredValue(why);
        case ECO_VALUE_STALE: throw StaleValue(why);
        default: throw TypeError(why);
    }
}
// Throws for the calling thread's last value status, unless it says the read succeeded.
inline void checkRead() {
    const int s = eco_last_value_status();
    if (s != ECO_VALUE_OK && s != ECO_VALUE_NOTHING) throwStatus(s);
}
inline void checkCode(int s) {
    if (s != ECO_VALUE_OK && s != ECO_VALUE_NOTHING) throwStatus(s);
}

template <class T>
concept CharType = std::is_same_v<std::remove_cv_t<T>, char> || std::is_same_v<std::remove_cv_t<T>, wchar_t> ||
                   std::is_same_v<std::remove_cv_t<T>, char8_t> || std::is_same_v<std::remove_cv_t<T>, char16_t> ||
                   std::is_same_v<std::remove_cv_t<T>, char32_t>;
template <class T>
concept IntLike = std::is_integral_v<T> && !std::is_same_v<std::remove_cv_t<T>, bool> && !CharType<T>;
template <class T>
concept StringLike = std::is_convertible_v<T, std::string_view> || std::is_convertible_v<T, std::u16string_view>;

}  // namespace detail

/**
 * A type of the program's type graph.
 */
class Type {
public:
    Type() = default;
    explicit Type(eco_type id) : id_(id) {}
    eco_type id() const noexcept { return id_; }
    explicit operator bool() const noexcept { return id_ != ECO_TYPE_NONE; }
    bool operator==(const Type& o) const noexcept { return id_ == o.id_; }
    Kind kind() const { return static_cast<Kind>(eco_type_kind(id_)); }
    // "Module.Name", or nullptr for a structural type.
    const char* name() const { return eco_type_name(id_); }
    // The printed type, as `Dynamic.typeName` gives it.
    std::string print() const {
        const std::size_t n = eco_type_print(id_, nullptr, 0);
        std::string out(n, '\0');
        eco_type_print(id_, out.data(), n + 1);
        return out;
    }
    static Type lookup(std::string_view printed) { return Type(eco_type_lookup_n(printed.data(), printed.size())); }
    uint32_t argCount() const { return eco_type_arg_count(id_); }
    Type arg(uint32_t i) const { return Type(eco_type_arg(id_, i)); }
    uint32_t fieldCount() const { return eco_type_field_count(id_); }
    std::string_view fieldName(uint32_t i) const {
        const char* n = eco_type_field_name(id_, i);
        return n ? std::string_view(n) : std::string_view();
    }
    Type field(uint32_t i) const { return Type(eco_type_field(id_, i)); }
    std::optional<uint32_t> fieldIndex(std::string_view name) const {
        const uint32_t i = eco_type_field_index_n(id_, name.data(), name.size());
        return i == 0xFFFFFFFFu ? std::nullopt : std::optional<uint32_t>(i);
    }
    uint32_t ctorCount() const { return eco_type_ctor_count(id_); }
    std::string_view ctorName(uint32_t c) const {
        const char* n = eco_type_ctor_name(id_, c);
        return n ? std::string_view(n) : std::string_view();
    }
    uint32_t ctorArity(uint32_t c) const { return eco_type_ctor_arity(id_, c); }
    Type ctorArg(uint32_t c, uint32_t i) const { return Type(eco_type_ctor_arg(id_, c, i)); }
    std::optional<uint32_t> ctorIndex(std::string_view name) const {
        const uint32_t i = eco_type_ctor_index_n(id_, name.data(), name.size());
        return i == 0xFFFFFFFFu ? std::nullopt : std::optional<uint32_t>(i);
    }

private:
    eco_type id_ = ECO_TYPE_NONE;
};

/**
 * A record field's name, resolved to its index the first time it is read from a record type and cached for that
 * type: a typical namespace-scope constant. The cache is one atomic word, (graph generation, type id, index).
 */
class Field {
public:
    explicit Field(std::string_view name) : name_(name) {}
    Field(const Field& o) : name_(o.name_) {}
    std::string_view name() const noexcept { return name_; }
    // The field's index in `t` (name order), or 0xFFFFFFFF.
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
    mutable std::atomic<uint64_t> cache_{0};
};

class Owned;

/**
 * A cursor at a value: borrowed (the program's heap, during a delivery) or owned. Cheap to copy.
 */
class Value {
public:
    Value() = default;
    explicit Value(const eco_value& v) : v_(v) {}
    const eco_value& raw() const noexcept { return v_; }

    Kind kind() const {
        const int k = eco_value_kind(&v_);
        detail::checkRead();
        return static_cast<Kind>(k);
    }
    JsonKind jsonKind() const {
        const int k = eco_value_json_kind(&v_);
        detail::checkRead();
        return static_cast<JsonKind>(k);
    }
    Type type() const {
        const eco_type t = eco_value_type(&v_);
        detail::checkRead();
        return Type(t);
    }
    // Never throws.
    Status status() const noexcept { return static_cast<Status>(eco_value_status(&v_)); }

    int64_t asInt() const {
        const int64_t v = eco_value_int(&v_);
        detail::checkRead();
        return v;
    }
    double asFloat() const {
        const double v = eco_value_float(&v_);
        detail::checkRead();
        return v;
    }
    bool asBool() const {
        const int v = eco_value_bool(&v_);
        detail::checkRead();
        return v != 0;
    }
    char32_t asChar() const {
        const uint32_t v = eco_value_char(&v_);
        detail::checkRead();
        return static_cast<char32_t>(v);
    }
    // The String as UTF-8 (an unpaired surrogate as U+FFFD): a copy.
    std::string asString() const {
        const std::size_t n = eco_value_string_utf8(&v_, nullptr, 0);
        detail::checkRead();
        std::string out(n, '\0');
        eco_value_string_utf8(&v_, out.data(), n + 1);
        return out;
    }
    // The String's length in UTF-16 units.
    std::size_t stringLength() const {
        const std::size_t n = eco_value_string_length(&v_);
        detail::checkRead();
        return n;
    }
    enum class Encoding { Utf16 = ECO_ENC_UTF16, Ascii = ECO_ENC_ASCII, Utf8 = ECO_ENC_UTF8 };
    struct Segment {
        const void* units;
        std::size_t length;
        Encoding encoding;
    };
    // Calls `f(Segment)` with each run of the String as it is stored, without copying; `f` may return false to stop.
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
    // The bytes of a Bytes value, in place: valid as the cursor is, never to be written.
    std::span<const uint8_t> asBytes() const {
        const uint8_t* d = nullptr;
        std::size_t n = 0;
        eco_value_bytes(&v_, &d, &n);
        detail::checkRead();
        return std::span<const uint8_t>(d, n);
    }
    uint32_t size() const {
        const uint32_t n = eco_value_count(&v_);
        detail::checkRead();
        return n;
    }
    // A record's field by name.
    Value operator[](std::string_view field) const {
        eco_value out;
        detail::checkCode(eco_value_field_n(&v_, field.data(), field.size(), &out));
        return Value(out);
    }
    Value operator[](const char* field) const { return (*this)[std::string_view(field)]; }
    // A record's field, by a cached key.
    Value operator[](const Field& f) const {
        const uint32_t i = f.indexIn(type());
        if (i == 0xFFFFFFFFu) throw TypeError("eco: no field `" + std::string(f.name()) + "`");
        return (*this)[i];
    }
    // A tuple's element, a constructor's argument, an Array's element, a record's field in name order.
    Value operator[](uint32_t i) const {
        eco_value out;
        detail::checkCode(eco_value_at(&v_, i, &out));
        return Value(out);
    }
    Value operator[](int i) const { return (*this)[static_cast<uint32_t>(i)]; }
    // A Maybe: nullopt for Nothing.
    std::optional<Value> maybe() const {
        eco_value out;
        const int rc = eco_value_just(&v_, &out);
        if (rc == ECO_VALUE_NOTHING) return std::nullopt;
        detail::checkCode(rc);
        return Value(out);
    }
    std::string_view ctorName() const {
        const char* n = eco_value_ctor_name(&v_);
        detail::checkRead();
        return n ? std::string_view(n) : std::string_view();
    }
    uint32_t ctorIndex() const {
        const uint32_t i = eco_value_ctor_index(&v_);
        detail::checkRead();
        return i;
    }
    // A Dynamic's payload, read at its own type.
    Value dynamicPayload() const {
        eco_value out;
        detail::checkCode(eco_value_dynamic(&v_, &out));
        return Value(out);
    }

    // The elements of a List, Array, Set or JSON array, or the entries of a Dict or JSON object, as an input range.
    template <bool Pairs>
    class Range {
    public:
        using Item = std::conditional_t<Pairs, std::pair<Value, Value>, Value>;
        class iterator {
        public:
            iterator() = default;
            explicit iterator(const eco_value& v) : it_(eco_iter_new(&v), &eco_iter_free) {
                if (!it_) detail::checkRead();
                ++*this;
            }
            const Item& operator*() const { return cur_; }
            const Item* operator->() const { return &cur_; }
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
            bool operator==(const iterator& o) const { return it_ == o.it_; }
            bool operator!=(const iterator& o) const { return it_ != o.it_; }

        private:
            std::shared_ptr<eco_iter> it_;
            Item cur_{};
        };
        explicit Range(const eco_value& v) : v_(v) {}
        iterator begin() const { return iterator(v_); }
        iterator end() const { return iterator(); }

    private:
        eco_value v_;
    };
    Range<false> elements() const { return Range<false>(v_); }
    Range<true> entries() const { return Range<true>(v_); }

    // An owned copy (or another reference to an owned root). Throws `eco::Error` if the value holds a function.
    Owned retain() const;

private:
    eco_value v_{};
};

/**
 * A value held outside the program's heap: refcounted, immutable, any thread. Copying adds a reference.
 */
class Owned {
public:
    Owned() = default;
    explicit Owned(eco_owned_value* o) noexcept : o_(o) {}   // takes the reference
    Owned(const Owned& x) noexcept : o_(x.o_) {
        if (o_) eco_value_ref(o_);
    }
    Owned(Owned&& x) noexcept : o_(std::exchange(x.o_, nullptr)) {}
    Owned& operator=(Owned x) noexcept {
        std::swap(o_, x.o_);
        return *this;
    }
    ~Owned() {
        if (o_) eco_value_unref(o_);
    }
    explicit operator bool() const noexcept { return o_ != nullptr; }
    // A cursor at the root, valid while this Owned or a copy lives.
    Value root() const {
        eco_value v;
        eco_value_root(o_, &v);
        return Value(v);
    }
    Type type() const { return root().type(); }
    eco_owned_value* get() const noexcept { return o_; }
    // Gives up the reference without dropping it.
    eco_owned_value* release() noexcept { return std::exchange(o_, nullptr); }

private:
    eco_owned_value* o_ = nullptr;
};

inline Owned Value::retain() const {
    eco_owned_value* o = eco_value_retain(&v_);
    if (!o) throw Error(eco_last_error());
    return Owned(o);
}

// ---- Inside an outgoing callback ----

// A fresh cursor at the payload of the delivery running on this thread. A direct builder's calls may collect,
// after which cursors read before throw StaleValue; this one, made after, reads the payload where it now is. Throws
// eco::Error outside a delivery.
inline Value callbackPayload() {
    eco_value v;
    if (const int rc = eco_callback_payload(&v); rc != ECO_VALUE_OK) detail::checkCode(rc);
    return Value(v);
}

/**
 * A value kept for the rest of the delivery, whatever collects in it: `get()` gives a fresh cursor at it. Made from
 * a borrowed cursor that is fresh at the time (read, pin, then build). Throws eco::Error outside a delivery, for an
 * owned value (which needs no pin) and for a synthetic Json.Value node.
 */
class Pin {
public:
    explicit Pin(const Value& v) {
        if (const int rc = eco_value_pin(&v.raw(), &h_); rc != ECO_VALUE_OK) detail::checkCode(rc);
    }
    Value get() const {
        eco_value v;
        if (const int rc = eco_handle_value(h_, &v); rc != ECO_VALUE_OK) detail::checkCode(rc);
        return Value(v);
    }
    eco_handle handle() const noexcept { return h_; }

private:
    eco_handle h_ = 0;
};

class Port;

/**
 * Builds one value of a program type from its parts, checked as it goes. Never throws: the first error sticks.
 */
class Builder {
public:
    explicit Builder(Type t) : b_(eco_builder_new(t.id())) {}
    // A snapshot builder for `p`'s payload type; spent with `BuildStatus::NotAPort` unless `p` is a registered
    // incoming port.
    explicit Builder(const Port& p);
    // A direct builder for `p`'s payload type (eco_builder_new_direct): straight into the program's heap, only
    // inside the delivery that makes it. Elsewhere it is spent with `BuildStatus::NotInCallback`. Every call may
    // collect: read what you need and Pin what you will put first. Send it to `p`; `finish()` refuses it.
    static Builder direct(const Port& p);
    Builder(Builder&& o) noexcept
        : b_(std::exchange(o.b_, nullptr)), status_(o.status_), error_(std::move(o.error_)) {}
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
    template <class T>
        requires detail::IntLike<T>
    Builder& put(T v) {
        if constexpr (std::is_unsigned_v<T>) {
            if (static_cast<unsigned long long>(v) > 0x7FFFFFFFFFFFFFFFull)
                return refuse("eco: an unsigned value above the largest Int");
        }
        return call(eco_put_int(b_, static_cast<int64_t>(v)));
    }
    template <class T>
        requires std::is_floating_point_v<T>
    Builder& put(T v) { return call(eco_put_float(b_, static_cast<double>(v))); }
    Builder& put(bool v) { return call(eco_put_bool(b_, v ? 1 : 0)); }
    Builder& put(std::string_view utf8) { return call(eco_put_string_utf8(b_, utf8.data(), utf8.size())); }
    Builder& put(const char* utf8) { return put(std::string_view(utf8)); }
    Builder& put(char* utf8) { return put(std::string_view(utf8)); }
    Builder& put(std::u16string_view utf16) {
        return call(eco_put_string_utf16(b_, reinterpret_cast<const uint16_t*>(utf16.data()), utf16.size()));
    }
    Builder& put(const char16_t* utf16) { return put(std::u16string_view(utf16)); }
    template <class T>
    Builder& put(T*) = delete;   // any other pointer
    Builder& put(std::nullptr_t) = delete;
    template <class T>
        requires detail::CharType<T>
    Builder& put(T) = delete;    // a character: say putChar (a Char) or put(int) (an Int)
    template <class T>
        requires(std::is_class_v<std::remove_cvref_t<T>> && !detail::StringLike<T>)
    Builder& put(T&&) = delete;  // lambdas and other class types: never through operator bool
    Builder& putChar(char32_t c) { return call(eco_put_char(b_, static_cast<uint32_t>(c))); }
    Builder& putUnit() { return call(eco_put_unit(b_)); }

    // ---- Bytes ----
    Builder& putBytes(std::span<const uint8_t> b) { return call(eco_put_bytes(b_, b.data(), b.size())); }
    // Lent, not copied (`eco_put_bytes_lent`): `release(ctx)` comes once nothing reads `b` any more, and never if
    // the builder refuses.
    Builder& putBytesLent(std::span<const uint8_t> b, eco_port_release release, void* ctx) {
        return call(eco_put_bytes_lent(b_, b.data(), b.size(), release, ctx));
    }
    // Lent, kept alive by `owner` (a `std::vector`, a `std::shared_ptr`, any movable object whose move keeps `b`
    // where it is), which is moved to the heap and destroyed at the release; destroyed at once if refused.
    template <class Owner>
    Builder& putBytesLent(std::span<const uint8_t> b, Owner&& owner) {
        using O = std::decay_t<Owner>;
        auto* keep = new O(std::forward<Owner>(owner));
        const int rc = eco_put_bytes_lent(b_, b.data(), b.size(), [](void* p) { delete static_cast<O*>(p); }, keep);
        if (rc != 0) delete keep;
        return call(rc);
    }
    // A String lent as UTF-16 units, as `putBytesLent` lends bytes (`eco_put_string_utf16_lent`).
    Builder& putStringLent(std::u16string_view units, eco_port_release release, void* ctx) {
        return call(eco_put_string_utf16_lent(b_, reinterpret_cast<const uint16_t*>(units.data()), units.size(),
                                              release, ctx));
    }
    template <class Owner>
    Builder& putStringLent(std::u16string_view units, Owner&& owner) {
        using O = std::decay_t<Owner>;
        auto* keep = new O(std::forward<Owner>(owner));
        const int rc = eco_put_string_utf16_lent(b_, reinterpret_cast<const uint16_t*>(units.data()), units.size(),
                                                 [](void* p) { delete static_cast<O*>(p); }, keep);
        if (rc != 0) delete keep;
        return call(rc);
    }
    // `fill(std::span<uint8_t>)` returns the bytes it wrote, or `eco::kFillCancel`.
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
    // `fill(std::span<const uint8_t> in, std::span<uint8_t> out)` reads the Bytes `src` while it writes.
    template <class F>
    Builder& putBytesFillFrom(const Pin& src, std::size_t capacity, F&& fill) {
        return putBytesFillFrom(src.get(), capacity, std::forward<F>(fill));
    }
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
    Builder& putValue(const Value& v) { return call(eco_put_value(b_, &v.raw())); }
    // The pinned value, read fresh at the call: the way to share a payload's part in a direct build.
    Builder& putValue(const Pin& p) { return putValue(p.get()); }

    // ---- Structure: each takes a function that builds the children; begin and end are paired for you ----
    template <class F>
    Builder& list(F&& children) { return nest(eco_begin_list(b_), children); }
    template <class F>
    Builder& array(F&& children) { return nest(eco_begin_array(b_), children); }
    template <class F>
    Builder& tuple(F&& children) { return nest(eco_begin_tuple(b_), children); }
    template <class F>
    Builder& set(F&& children) { return nest(eco_begin_set(b_), children); }
    template <class F>
    Builder& record(F&& fields) { return nest(eco_begin_record(b_), fields); }
    // A record field: a scalar, or a function(Builder&) that builds it.
    template <class T>
    Builder& field(std::string_view name, T&& value) {
        if (!call(eco_field_n(b_, name.data(), name.size())).ok()) return *this;
        return item(std::forward<T>(value));
    }
    template <class F>
    Builder& ctor(std::string_view name, F&& args) { return nest(eco_begin_ctor_n(b_, name.data(), name.size()), args); }
    Builder& ctor(std::string_view name) { return call(eco_put_ctor_n(b_, name.data(), name.size())); }
    Builder& ctor(const char* name) { return ctor(std::string_view(name)); }
    template <class F>
    Builder& just(F&& payload) { return nest(eco_begin_just(b_), payload); }
    Builder& nothing() { return call(eco_put_nothing(b_)); }
    template <class F>
    Builder& dict(F&& entries) { return nest(eco_begin_dict(b_), entries); }
    // A Dict entry inside `dict`: key and value, each a scalar or a function(Builder&).
    template <class K, class V>
    Builder& entry(K&& key, V&& value) {
        item(std::forward<K>(key));
        return item(std::forward<V>(value));
    }
    template <class F>
    Builder& dynamic(Type inner, F&& payload) { return nest(eco_begin_dynamic(b_, inner.id()), payload); }

    // ---- Json.Value positions ----
    Builder& jsonNull() { return call(eco_json_null(b_)); }
    Builder& jsonBool(bool v) { return call(eco_json_bool(b_, v ? 1 : 0)); }
    Builder& jsonInt(int64_t v) { return call(eco_json_int(b_, v)); }
    Builder& jsonFloat(double v) { return call(eco_json_float(b_, v)); }
    Builder& jsonString(std::string_view utf8) { return call(eco_json_string_utf8(b_, utf8.data(), utf8.size())); }
    template <class F>
    Builder& jsonArray(F&& elements) { return nest(eco_json_begin_array(b_), elements); }
    template <class F>
    Builder& jsonObject(F&& members) { return nest(eco_json_begin_object(b_), members); }
    // A JSON object member: a scalar (its JSON node: number, bool, string, nullptr for null) or a function(Builder&).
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
    bool ok() const noexcept { return status_ == BuildStatus::Ok; }
    BuildStatus status() const noexcept { return status_; }
    const std::string& error() const noexcept { return error_; }
    // The value built (snapshot builders), or an empty Owned with `error()` saying why. Frees the C builder.
    Owned finish() {
        if (!ok()) return Owned();
        eco_owned_value* o = eco_builder_finish(std::exchange(b_, nullptr));
        if (!o) {
            status_ = static_cast<BuildStatus>(eco_last_build_status());
            error_ = eco_last_error();
        }
        return Owned(o);
    }
    eco_builder* raw() const noexcept { return b_; }
    // Gives up the C builder (for a send), with the error state for the caller to keep.
    eco_builder* release() noexcept { return std::exchange(b_, nullptr); }

private:
    Builder& call(int rc) {
        if (rc != ECO_BUILD_OK && status_ == BuildStatus::Ok) {
            status_ = static_cast<BuildStatus>(rc);
            error_ = b_ ? eco_builder_error(b_) : eco_last_error();
        }
        return *this;
    }
    Builder& refuse(const char* why) {
        if (status_ == BuildStatus::Ok) {
            status_ = BuildStatus::Type;
            error_ = why;
        }
        return *this;
    }
    template <class F>
    Builder& nest(int rc, F& children) {
        if (!call(rc).ok()) return *this;
        static_assert(std::is_invocable_v<F&, Builder&>, "a structure's children are built by a function(eco::Builder&)");
        children(*this);
        if (!ok()) return *this;
        return call(eco_end(b_));
    }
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

    eco_builder* b_;
    BuildStatus status_ = BuildStatus::Ok;
    std::string error_;
};

// ---- Ports ----

enum class PortKind { Unregistered = ECO_PORT_UNREGISTERED, In = ECO_PORT_IN, Out = ECO_PORT_OUT };

// What a send did. On `Rejected`, `message` says why.
enum class SendCode { Queued = 0, NotAPort = 1, Rejected = 2 };
struct SendResult {
    SendCode code = SendCode::NotAPort;
    std::string message;  // empty when queued
    explicit operator bool() const noexcept { return code == SendCode::Queued; }
};

// What `Port::emit` did, the `ECO_EMIT_*` results.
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

using CallbackErrorHandler = std::function<void(const Port& port, const std::exception* e)>;

// The callback error handler and the lock that guards it. `inline` variables, so one per program.
inline std::mutex g_handlerMutex;
inline CallbackErrorHandler g_handler;

void reportCallbackError(eco_port* port, const std::exception* e);

// The C callbacks of a subscription whose callable has type `Fn`, one set per type, so that a subscription's
// (callback, user) pair is its own.
template <class Fn>
struct SubscriberThunks {
    struct Box {
        Fn fn;
        eco_port* port;
    };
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
    static void destroy(void* user) { delete static_cast<Box*>(user); }
};

}  // namespace detail

/**
 * One subscription to an outgoing port: unsubscribes when destroyed or cancelled. Move-only.
 */
class Subscription {
public:
    Subscription() noexcept = default;
    Subscription(Subscription&& other) noexcept { *this = std::move(other); }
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

    // Ends the subscription, if there is one. A call in progress on another thread may still finish.
    void cancel() noexcept {
        if (port_) eco_port_unsubscribe_value(port_, cb_, user_);
        port_ = nullptr;
        cb_ = nullptr;
        user_ = nullptr;
    }
    // Whether this holds a subscription.
    explicit operator bool() const noexcept { return port_ != nullptr; }

private:
    friend class Port;
    Subscription(eco_port* port, eco_value_callback cb, void* user) noexcept : port_(port), cb_(cb), user_(user) {}
    eco_port* port_ = nullptr;
    eco_value_callback cb_ = nullptr;
    void* user_ = nullptr;
};

/**
 * A port, by handle: any thread, any time, valid for the life of the process. A port the program has not
 * registered yet is accepted; its sends fail until it is registered.
 */
class Port {
public:
    explicit Port(const char* name) : port_(eco_port_get(name)) {
        if (!port_) throw std::invalid_argument("eco: a port name must not be null");
    }
    explicit Port(eco_port* handle) : port_(handle) {
        if (!port_) throw std::invalid_argument("eco: a null port handle");
    }

    const char* name() const noexcept { return eco_port_get_name(port_); }
    PortKind kind() const noexcept { return static_cast<PortKind>(eco_port_kind(port_)); }
    // The payload type, or `Type()` until the port registers.
    Type type() const { return Type(eco_port_type(port_)); }
    eco_port* handle() const noexcept { return port_; }

    // Subscribes `onValue`, a callable taking `const eco::Value&`, to an outgoing port. Throws
    // `std::invalid_argument` if the port is a registered incoming port.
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

    // Sends the value `b` built; consumes it in every case.
    SendResult send(Builder&& b) const {
        Builder taken = std::move(b);
        if (!taken.ok())
            return {taken.status() == BuildStatus::NotAPort ? SendCode::NotAPort : SendCode::Rejected, taken.error()};
        return result(eco_port_send_builder(port_, taken.release()));
    }
    // Sends `v`; consumes the reference.
    SendResult send(Owned v) const { return result(eco_port_send_value(port_, v.release())); }

    // Bytes-typed incoming ports: the bytes of `bytes`, lent: a large payload is read in place for as long as the
    // program holds it, a small one copied at delivery; the vector is freed at the release.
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
    // Bytes-typed incoming ports: `bytes`, lent until `release(ctx)` (or copied at once with a null `release`), as
    // `eco_port_send_buffer` describes.
    SendResult sendBuffer(std::span<const uint8_t> bytes, eco_port_release release, void* ctx) const {
        return result(eco_port_send_buffer(port_, bytes.data(), bytes.size(), release, ctx));
    }

    // Bytes-typed incoming ports: calls `fill` once with a writable span of `capacity` bytes (`std::span<uint8_t>` or
    // `std::span<std::byte>`, whichever it takes) and sends what it wrote. `fill` returns the number of bytes written, as `std::size_t`, or as `std::optional<std::size_t>` with
    // `std::nullopt` to send nothing. Inside an outgoing callback the span is the new Bytes value itself, in the
    // program's heap. An exception thrown by `fill` cancels the emit and is rethrown from here.
    template <class F>
    EmitResult emit(std::size_t capacity, F&& fill) const {
        using Fill = std::remove_reference_t<F>;
        // The span the fill takes: `std::span<uint8_t>`, as `Builder::putBytesFill` gives, or `std::span<std::byte>`.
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
    static SendResult result(int rc) {
        SendResult r;
        r.code = static_cast<SendCode>(rc);
        if (rc == 2) r.message = eco_last_error();
        return r;
    }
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

// Starts the program, as `eco_app_start`; `flags` is borrowed (null for none).
inline int start(int argc, char** argv, const Owned* flags = nullptr) {
    return eco_app_start(argc, argv, flags ? flags->get() : nullptr);
}
// Asks the program to stop, as `eco_app_stop`. May be called from a callback.
inline void stop() { eco_app_stop(); }
// Waits for the program to finish and returns its exit code, as `eco_app_join`. Not from a callback.
inline int join() { return eco_app_join(); }
inline bool isBusy() { return eco_app_is_busy() != 0; }
inline const char* lastError() { return eco_last_error(); }
// The type of the program's host flags; `Type()` when it takes none.
inline Type flagsType() { return Type(eco_flags_type()); }
// Whether the calling thread is inside a delivery (an outgoing callback on the eco thread), not a subscribe-time
// flush or elsewhere.
inline bool inDelivery() { return eco_in_delivery() != 0; }

// Sets the function an exception that leaves a subscriber is handed to, with the port and the exception (null
// for one that is not a `std::exception`). It runs on the thread that ran the callback. An empty handler restores
// the default, which prints the port and the exception's `what()` to stderr.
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
