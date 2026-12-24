// An example of a C++ program that exchanges typed Elm values, such as records and custom types, with an Elm program
// through its ports. It runs `src/Orders.elm`, which sends out orders as records. C++ decides each one and answers with
// a `Verdict`, an Elm custom type.
//
//     make orders && ./orders
//
// The answer is made inside the callback that receives the order, on the thread that runs the Elm program (the eco
// thread). There the order is read through a cursor, an `eco::Value`, which reads the Elm value where it lies in the
// program's heap. The verdict is written by a direct builder, which puts the new value straight into that heap, with no
// intermediate value to copy when it is delivered.
//
// The two do not mix freely. Any call of a direct builder may run a garbage collection, after which the order's cursor
// is stale and a read through it throws. So the work has two steps: `decide` reads all that is needed into a
// `Decision`, which is plain C++ data, and `writeVerdict` builds from that alone.
//
// Because `writeVerdict` uses no cursor, it can also fill a snapshot builder, `eco::Builder{orderVerdict}`. That kind
// works on any thread, and its value is copied into the heap when it is delivered.

#include <eco/eco_embed.hpp>

#include <cstdio>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>

namespace {

/// The units in stock of each SKU. A SKU that is missing counts as out of stock. Orders are checked against these
/// numbers but do not reduce them.
const std::unordered_map<std::string, int64_t> kStock{{"apple", 10}, {"pear", 0}, {"plum", 3}};
/// The largest total an order may have, in the unit of the lines' `unitPrice`.
constexpr double kCreditLimit = 500.0;

/// The outgoing port on which the program sends each order, an `Order` record.
eco::Port submitOrder{"submitOrder"};
/// The incoming port that takes the `Verdict` on an order.
eco::Port orderVerdict{"orderVerdict"};
/// The outgoing port on which the program sends the number of accepted orders, once every order has its verdict.
eco::Port finished{"finished"};

/// The fields that `decide` reads: those of an order, and those of each of its lines.
const eco::Field kId{"id"}, kLines{"lines"}, kSku{"sku"}, kQuantity{"quantity"}, kUnitPrice{"unitPrice"},
    kCoupon{"coupon"};

/// The verdict on one order, as plain C++ data that refers to nothing in the Elm heap.
struct Decision {
    /// The four outcomes. `OutOfStock` and `OverLimit` are the two reasons of the Elm constructor `Rejected`. The
    /// others are constructors of `Verdict` themselves.
    enum class Kind { Accepted, OutOfStock, OverLimit, Held } kind = Kind::Accepted;
    int64_t id = 0;
    double total = 0.0;   ///< The price of all lines, or 0 for `OutOfStock`.
    std::string detail;   ///< The SKU for `OutOfStock`, the note for `Held`, otherwise empty.
};

/// Decides `order`, a cursor at an `Order` record, and returns the outcome.
///
/// The first line whose SKU is unknown, or that asks for more than is in stock, makes it `OutOfStock`. Each line is
/// checked on its own, so two lines for one SKU are not added up. Otherwise a total above `kCreditLimit` makes it
/// `OverLimit`, failing that a coupon makes it `Held`, and an order with neither is `Accepted`. A read that fails, such
/// as one through a stale cursor, throws an `eco::Error`.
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

/// Puts the `Verdict` for `d` into `v`, a new builder of either kind for that type.
///
/// The constructor and field names must be those of the Elm types. A part that does not fit is not reported here: `v`
/// keeps the first error, and sending it fails with the reason.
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

}  // namespace

/// Runs the Elm program, answers its orders, and prints how many were accepted.
///
/// Returns 1 if the program cannot be started, and otherwise its exit code. The wait for `finished` has no time limit,
/// and does not end if an order gets no verdict, as when a verdict is refused.
int main(int argc, char** argv) {
    // The callback of `onFinished` refers to this. It is declared before the subscriptions, and the eco thread is
    // joined before `main` returns, so no call can find it gone.
    std::promise<int64_t> accepted;

    // Subscribed before the program starts, so each call is a delivery on the eco thread, which a direct builder needs.
    // `order` is valid only during the call.
    eco::Subscription onOrder = submitOrder.subscribe([](const eco::Value& order) {
        const Decision d = decide(order);
        eco::Builder verdict = eco::Builder::direct(orderVerdict);  // `order` must not be read from here on.
        writeVerdict(d, verdict);
        if (eco::SendResult sent = orderVerdict.send(std::move(verdict)); !sent)
            std::fprintf(stderr, "verdict refused: %s\n", sent.message.c_str());
    });
    eco::Subscription onFinished = finished.subscribe([&](const eco::Value& n) { accepted.set_value(n.asInt()); });

    if (eco::start(argc, argv) != 0) {
        std::fprintf(stderr, "start failed: %s\n", eco::lastError());
        return 1;
    }
    std::printf("host: %lld accepted\n", static_cast<long long>(accepted.get_future().get()));
    eco::stop();
    return eco::join();
}
