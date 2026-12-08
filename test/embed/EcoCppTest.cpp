/**
 * Tests for the C++ value layer of eco_embed.hpp (plans/native-port-values.md, "The C++ layer", step 3.7): reads
 * that throw, builders with a sticky error, the overload set of `Builder::put`, and Appendix A's `decide` and
 * `writeVerdict` run against values of its types.
 */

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

// ---- The overload set of Builder::put, pinned at compile time ----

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
inline auto aLambda = [](eco::Builder&) {};
static_assert(!Puttable<decltype(aLambda)>);

// ---- Appendix A's types and functions ----

struct OrderTypes {
    FixtureGraph fg;
    uint32_t tInt, tFloat, tString, tMaybeString, tLine, tListLine, tOrder, tReason, tAccepted, tListString, tVerdict;
    OrderTypes() {
        tInt = fg.prim(EcoPrimKind::Int);
        tFloat = fg.prim(EcoPrimKind::Float);
        tString = fg.prim(EcoPrimKind::String);
        tMaybeString = fg.custom("Maybe.Maybe", {{"Just", 0, {tString}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                                 EcoBuiltin::Maybe, 0, {tString});
        // { sku : String, quantity : Int, unitPrice : Float }: the unboxed fields first in layout order.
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

const std::unordered_map<std::string, int64_t> kStock{{"apple", 10}, {"pear", 0}, {"plum", 3}};
constexpr double kCreditLimit = 500.0;
const eco::Field kId{"id"}, kLines{"lines"}, kSku{"sku"}, kQuantity{"quantity"}, kUnitPrice{"unitPrice"},
    kCoupon{"coupon"};

struct Decision {
    enum class Kind { Accepted, OutOfStock, OverLimit, Held } kind = Kind::Accepted;
    int64_t id = 0;
    double total = 0.0;
    std::string detail;
};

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

void test_appendix_a() {
    initAllocator();
    OrderTypes t;
    ScopedGraph scope(t.fg.finish());
    TEST_ASSERT(verdictOf(t, order(t, 1, "apple", 3, 0.5, nullptr)) == "Accepted 1 1.500000");
    TEST_ASSERT(verdictOf(t, order(t, 2, "pear", 1, 2.0, nullptr)) == "Rejected 2 OutOfStock");
    TEST_ASSERT(verdictOf(t, order(t, 3, "plum", 2, 400.0, nullptr)) == "Rejected 3 OverLimit");
    TEST_ASSERT(verdictOf(t, order(t, 4, "apple", 1, 0.5, "VIP10")) == "Held 4 coupon VIP10 needs approval");
}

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
    // A wrong part spends the builder; later calls do nothing; finish reports it.
    eco::Builder b{eco::Type(t.tVerdict)};
    b.ctor("Rejected", [&](eco::Builder& a) { a.put(1.5).put(2); });
    TEST_ASSERT(!b.ok() && b.status() == eco::BuildStatus::Type);
    TEST_ASSERT(b.error().find("Rejected[0]") != std::string::npos);
    TEST_ASSERT(!b.finish());
    // An unsigned value above the largest Int is refused, not wrapped.
    eco::Builder big{eco::Type(t.tInt)};
    big.put(static_cast<uint64_t>(1) << 63);
    TEST_ASSERT(!big.ok());
    // Field caches work for two record types with the same field names.
    eco::Builder a2{eco::Type(t.tAccepted)};
    a2.record([](eco::Builder& x) { x.field("orderId", 5).field("total", 2.0); });
    eco::Owned acc = a2.finish();
    TEST_ASSERT(acc.root()[kId.name() == "id" ? eco::Field("orderId") : eco::Field("x")].asInt() == 5);
    // Copy shares the reference; retain of an owned root adds one.
    eco::Owned copy = o;
    eco::Owned again = copy.root().retain();
    TEST_ASSERT(again.get() == o.get());
}

}  // namespace

void registerEcoCppTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoCpp: Appendix A's decide and writeVerdict", test_appendix_a));
    suite.add(Testing::TestCase("EcoCpp: reads throw, builders keep their first error", test_reads_throw_and_builders_stick));
}
