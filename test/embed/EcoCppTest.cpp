// eco_embed.hpp is the C++ layer through which a host process reads and builds the values of an Elm program it embeds.
// These tests exist because a fault there would let a host's mistake go unreported: a read of the wrong kind that gives
// some value instead of throwing, a failed build that is taken for a good one, or an argument that converts silently to
// a type the host did not mean.
//
// There is no compiled program. Each test starts with an empty heap and registers a hand-made type graph, `OrderTypes`,
// for its own length. The types are those of a small worked example: the host is given an order, decides on it
// (`decide`), and builds the verdict (`writeVerdict`). Orders and verdicts are both built with snapshot builders, so
// they are `eco::Owned` values outside the Elm heap.
//
// What the tests establish:
//
//   - At compile time: `Builder::put` accepts the integer, floating-point, Bool, UTF-8 and UTF-16 text types listed,
//     and does not accept the character types, `nullptr`, the other pointers listed, or a lambda.
//   - One order for each of the four outcomes is built and read, and its verdict is built and reads back as expected.
//   - Reading a String as an Int, and reading a field the record does not have, throw `TypeError`.
//   - A part of the wrong type fails the builder. The error names the part's place, and `finish` returns nothing.
//   - An unsigned 2^63 is refused for an Int.
//   - Retaining the root of a copied `Owned` gives the same owned value.
//
// Among what is not tested:
//
//   - an order with no lines or several, an unknown sku, and a total equal to the credit limit;
//   - the sku or total inside the reason for a rejection, and a second error in a builder that has failed;
//   - `StaleValue` and `ExpiredValue`, and using one `Field` with two record types;
//   - reads and builds of Char, Bool, Bytes, tuples, Arrays, Dicts, Sets, JSON and Dynamic values;
//   - when an owned value is freed;
//   - `Pin`, direct builders, ports and subscriptions.

#include "EcoCppTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/SnapshotSpace.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../allocator/TypeGraphFixture.hpp"

#include <eco/eco_embed.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;

namespace {

// ---- The overload set of Builder::put, checked at compile time ----

/// A type `T` for which `b.put(v)` compiles, `v` being a variable of type `T`. It does not say which overload is
/// chosen.
template <class T>
concept Puttable = requires(eco::Builder& b, T v) { b.put(v); };

static_assert(Puttable<int> && Puttable<long> && Puttable<long long> && Puttable<int64_t> && Puttable<size_t> &&
              Puttable<unsigned> && Puttable<short> && Puttable<uint8_t>);
static_assert(Puttable<float> && Puttable<double> && Puttable<bool>);
static_assert(Puttable<std::string> && Puttable<const std::string&> && Puttable<const char*> && Puttable<char*> &&
              Puttable<std::string_view>);
static_assert(Puttable<const char16_t*> && Puttable<std::u16string> && Puttable<std::u16string_view>);
static_assert(!Puttable<char> && !Puttable<char8_t> && !Puttable<char16_t> && !Puttable<char32_t> &&
              !Puttable<wchar_t>);
static_assert(!Puttable<std::nullptr_t> && !Puttable<int*> && !Puttable<void*> && !Puttable<const char8_t*>);
/// A function of the kind that builds a part. `put` must not accept it, and only its type is used.
inline auto aLambda = [](eco::Builder&) {};
static_assert(!Puttable<decltype(aLambda)>);

// ---- The worked example: an order and the verdict on it ----

/// The type graph of the worked example, with the id of each type in it.
///
/// An order is a record of an id, a customer, a coupon that may be absent, and a list of lines. A verdict is
/// `Accepted { orderId : Int, total : Float }`, `Rejected Int Reason` or `Held Int (List String)`, the Int being the
/// order's id. A reason is `OutOfStock String` or `OverLimit Float`.
///
/// `fg` holds the graph's arrays. `fg.finish()`, which must be called once, returns a pointer into it, so an
/// `OrderTypes` must outlive the `ScopedGraph` that registers that graph.
struct OrderTypes {
    FixtureGraph fg;
    uint32_t tInt, tFloat, tString, tMaybeString, tLine, tListLine, tOrder, tReason, tAccepted, tListString, tVerdict;
    /// Describes the types to `fg`. The graph is not complete until `fg.finish()`.
    OrderTypes() {
        tInt = fg.prim(EcoPrimKind::Int);
        tFloat = fg.prim(EcoPrimKind::Float);
        tString = fg.prim(EcoPrimKind::String);
        tMaybeString = fg.custom("Maybe.Maybe", {{"Just", 0, {tString}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                                 EcoBuiltin::Maybe, 0, {tString});
        // `record` takes the fields in the order of their slots, not of their names. In each record here the Int and
        // Float fields, which are stored raw, come first.
        tLine = fg.record({{"quantity", tInt}, {"unitPrice", tFloat}, {"sku", tString}});
        tListLine = fg.list(tLine);
        tOrder = fg.record({{"id", tInt}, {"coupon", tMaybeString}, {"customer", tString}, {"lines", tListLine}});
        tReason = fg.custom("Main.Reason", {{"OutOfStock", 0, {tString}}, {"OverLimit", 1, {tFloat}}});
        tAccepted = fg.record({{"orderId", tInt}, {"total", tFloat}});
        tListString = fg.list(tString);
        tVerdict = fg.custom("Main.Verdict", {{"Accepted", 0, {tAccepted}},
                                              {"Rejected", 1, {tInt, tReason}},
                                              {"Held", 2, {tInt, tListString}}});
    }
};

/// The quantity in stock of each sku.
const std::unordered_map<std::string, int64_t> kStock{{"apple", 10}, {"pear", 0}, {"plum", 3}};
/// The largest total an order may have without being rejected as over the limit.
constexpr double kCreditLimit = 500.0;
/// The names of the order and line fields that `decide` reads.
const eco::Field kId{"id"}, kLines{"lines"}, kSku{"sku"}, kQuantity{"quantity"}, kUnitPrice{"unitPrice"},
    kCoupon{"coupon"};

/// What `decide` makes of an order, in C++ terms, before it is written as a verdict.
struct Decision {
    enum class Kind { Accepted, OutOfStock, OverLimit, Held } kind = Kind::Accepted;
    int64_t id = 0;
    double total = 0.0;  ///< The order's total price, or 0 if it is out of stock.
    std::string detail;  ///< The sku that is unknown or short if out of stock, the note if held, otherwise empty.
};

/// Decides on the order at `order`.
///
/// The first line whose sku is unknown, or whose quantity is more than the stock, makes it out of stock. Otherwise a
/// total above `kCreditLimit` makes it over the limit, a coupon makes it held, and it is accepted if neither holds.
///
/// Throws an `eco::Error` if a read it makes of `order` fails.
Decision decide(const eco::Value& order) {
    Decision d;
    d.id = order[kId].asInt();
    for (const eco::Value& line : order[kLines].elements()) {
        std::string sku = line[kSku].asString();
        const int64_t quantity = line[kQuantity].asInt();
        const auto stock = kStock.find(sku);
        if (stock == kStock.end() || stock->second < quantity)
            return {Decision::Kind::OutOfStock, d.id, 0.0, std::move(sku)};
        d.total += static_cast<double>(quantity) * line[kUnitPrice].asFloat();
    }
    if (d.total > kCreditLimit) {
        d.kind = Decision::Kind::OverLimit;
    } else if (std::optional<eco::Value> coupon = order[kCoupon].maybe()) {
        d.kind = Decision::Kind::Held;
        d.detail = "coupon " + coupon->asString() + " needs approval";
    }
    return d;
}

/// Puts the verdict for `d` in `v`, which must expect a value of the verdict type. A build error is kept in `v`, not
/// returned or thrown.
void writeVerdict(const Decision& d, eco::Builder& v) {
    switch (d.kind) {
    case Decision::Kind::Accepted:
        v.ctor("Accepted", [&](eco::Builder& a) {
            a.record([&](eco::Builder& r) { r.field("orderId", d.id).field("total", d.total); });
        });
        break;
    case Decision::Kind::OutOfStock:
        v.ctor("Rejected", [&](eco::Builder& a) {
            a.put(d.id).ctor("OutOfStock", [&](eco::Builder& r) { r.put(d.detail); });
        });
        break;
    case Decision::Kind::OverLimit:
        v.ctor("Rejected", [&](eco::Builder& a) {
            a.put(d.id).ctor("OverLimit", [&](eco::Builder& r) { r.put(d.total); });
        });
        break;
    case Decision::Kind::Held:
        v.ctor("Held", [&](eco::Builder& a) {
            a.put(d.id).list([&](eco::Builder& notes) { notes.put(d.detail); });
        });
        break;
    }
}

/// Builds an order with the given id and one line. `coupon` is null for an order without one, and `sku` must not be
/// null. Returns an empty `Owned` if the build fails. The type graph of `t` must be registered.
eco::Owned order(const OrderTypes& t, int64_t id, const char* sku, int64_t qty, double price, const char* coupon) {
    eco::Builder b{eco::Type(t.tOrder)};
    b.record([&](eco::Builder& r) {
        r.field("id", id).field("customer", "c");
        r.field("lines", [&](eco::Builder& ls) {
            ls.list([&](eco::Builder& l) {
                l.record([&](eco::Builder& x) { x.field("sku", sku).field("quantity", qty).field("unitPrice", price); });
            });
        });
        r.field("coupon", [&](eco::Builder& c) {
            if (coupon) {
                c.just([&](eco::Builder& j) { j.put(coupon); });
            } else {
                c.nothing();
            }
        });
    });
    return b.finish();
}

/// Decides on the order `o`, builds the verdict, and returns what is read back from it: the constructor's name and the
/// order's id, then the total if accepted, the reason's constructor if rejected, or the first note if held.
///
/// Returns "ERR " and the builder's error if the verdict cannot be built. Throws `eco::ExpiredValue` if `o` is empty.
std::string verdictOf(const OrderTypes& t, const eco::Owned& o) {
    eco::Builder v{eco::Type(t.tVerdict)};
    writeVerdict(decide(o.root()), v);
    eco::Owned out = v.finish();
    if (!out) return "ERR " + v.error();
    eco::Value r = out.root();
    std::string s(r.ctorName());
    if (r.ctorName() == "Rejected") {
        s += " " + std::to_string(r[0].asInt()) + " " + std::string(r[1].ctorName());
    } else if (r.ctorName() == "Held") {
        s += " " + std::to_string(r[0].asInt()) + " " + r[1][0].asString();
    } else {
        s += " " + std::to_string(r[0]["orderId"].asInt()) + " " + std::to_string(r[0]["total"].asFloat());
    }
    return s;
}

/// Checks the text of the verdict on four orders, one for each outcome. The argument of the reason is not checked: the
/// sku that is out of stock, or the total that is over the limit.
void test_appendix_a() {
    initAllocator();
    OrderTypes t;
    ScopedGraph scope(t.fg.finish());
    TEST_ASSERT(verdictOf(t, order(t, 1, "apple", 3, 0.5, nullptr)) == "Accepted 1 1.500000");
    TEST_ASSERT(verdictOf(t, order(t, 2, "pear", 1, 2.0, nullptr)) == "Rejected 2 OutOfStock");
    TEST_ASSERT(verdictOf(t, order(t, 3, "plum", 2, 400.0, nullptr)) == "Rejected 3 OverLimit");
    TEST_ASSERT(verdictOf(t, order(t, 4, "apple", 1, 0.5, "VIP10")) == "Held 4 coupon VIP10 needs approval");
}

/// Checks reads of one order, and then builders and owned values.
///
/// A String read as an Int and a field that does not exist throw `TypeError`, an absent coupon reads as nothing, and
/// the type prints with its `id` field. A verdict whose first argument is a Float instead of an Int leaves its builder
/// with the status `BuildStatus::Type` and an error that names that argument, although another part is put after it,
/// and `finish` returns nothing. An unsigned 2^63 put for an Int leaves an error. A field reads back through a `Field`
/// made on the spot. Retaining the root of a copy of an `Owned` gives the same handle; the reference count is not
/// checked.
void test_reads_throw_and_builders_stick() {
    initAllocator();
    OrderTypes t;
    ScopedGraph scope(t.fg.finish());
    eco::Owned o = order(t, 9, "apple", 1, 1.0, nullptr);
    TEST_ASSERT(o);
    eco::Value r = o.root();
    bool threw = false;
    try {
        (void)r["customer"].asInt();
    } catch (const eco::TypeError&) {
        threw = true;
    }
    TEST_ASSERT(threw);
    threw = false;
    try {
        (void)r["nope"];
    } catch (const eco::TypeError&) {
        threw = true;
    }
    TEST_ASSERT(threw);
    TEST_ASSERT(!r[kCoupon].maybe().has_value());
    TEST_ASSERT(r.type().print().find("id : Int") != std::string::npos);
    eco::Builder b{eco::Type(t.tVerdict)};
    b.ctor("Rejected", [&](eco::Builder& a) { a.put(1.5).put(2); });
    TEST_ASSERT(!b.ok() && b.status() == eco::BuildStatus::Type);
    TEST_ASSERT(b.error().find("Rejected[0]") != std::string::npos);
    TEST_ASSERT(!b.finish());
    eco::Builder big{eco::Type(t.tInt)};
    big.put(static_cast<uint64_t>(1) << 63);
    TEST_ASSERT(!big.ok());
    eco::Builder a2{eco::Type(t.tAccepted)};
    a2.record([](eco::Builder& x) { x.field("orderId", 5).field("total", 2.0); });
    eco::Owned acc = a2.finish();
    // The condition is always true, so this reads through a new `Field`, not through `kId`.
    TEST_ASSERT(acc.root()[kId.name() == "id" ? eco::Field("orderId") : eco::Field("x")].asInt() == 5);
    eco::Owned copy = o;
    eco::Owned again = copy.root().retain();
    TEST_ASSERT(again.get() == o.get());
}

}  // namespace

void registerEcoCppTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoCpp: Appendix A's decide and writeVerdict", test_appendix_a));
    suite.add(Testing::TestCase("EcoCpp: reads throw, builders keep their first error", test_reads_throw_and_builders_stick));
}
