// A C++ program that runs src/Orders.elm (plans/native-port-values.md, Appendix A): each order the program sends
// is read in place through a cursor, decided in C++, and answered with a Verdict, a custom type, built for the
// port's type and sent back.
//
//     make orders && ./orders
//
// The verdict is built with a direct builder, straight into the program's heap from inside the callback, with no
// copy. Its calls may collect, so `decide` reads everything it needs from the order first, into plain C++ values,
// and `writeVerdict` builds from those alone. The same `writeVerdict` fills a snapshot builder (`eco::Builder
// {orderVerdict}`) on any other thread.

#include <eco/eco_embed.hpp>

#include <cstdio>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>

namespace {

const std::unordered_map<std::string, int64_t> kStock{{"apple", 10}, {"pear", 0}, {"plum", 3}};
constexpr double kCreditLimit = 500.0;

eco::Port submitOrder{"submitOrder"};
eco::Port orderVerdict{"orderVerdict"};
eco::Port finished{"finished"};

const eco::Field kId{"id"}, kLines{"lines"}, kSku{"sku"}, kQuantity{"quantity"}, kUnitPrice{"unitPrice"},
    kCoupon{"coupon"};

// What C++ decided, in C++ terms. Reading ends before building starts.
struct Decision {
    enum class Kind { Accepted, OutOfStock, OverLimit, Held } kind = Kind::Accepted;
    int64_t id = 0;
    double total = 0.0;
    std::string detail;   // the SKU, or the hold note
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

// Writes a Verdict from plain C++ data, so it fills a direct or a snapshot builder alike.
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

int main(int argc, char** argv) {
    std::promise<int64_t> accepted;

    // On the eco thread, with `order` borrowed from the Elm heap for this call only.
    eco::Subscription onOrder = submitOrder.subscribe([](const eco::Value& order) {
        const Decision d = decide(order);                              // 1. read in place
        eco::Builder verdict = eco::Builder::direct(orderVerdict);    // 2. build straight into the heap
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
