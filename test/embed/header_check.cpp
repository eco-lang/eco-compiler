// Compiles <eco/eco_embed.hpp> alone, as C++20 with warnings as errors, to show it is self-contained and that
// its templates instantiate (plans/native-bytes-ports-2.md §4 step 9, plans/native-port-values.md). Built by the
// embed-header-cxx target; never linked or run.
#include <eco/eco_embed.hpp>

int ecoHeaderCheckCxx() {
    const eco::Port out("frameOut");
    const eco::Port in("frameIn");
    const eco::Port orders("ordersIn");
    eco::Subscription a = out.subscribe([&in](const eco::Value& v) {
        const std::span<const uint8_t> bytes = v.asBytes();
        eco::Owned kept = v.retain();
        in.emit(bytes.size(), [bytes](std::span<std::byte> dst) {
            for (std::size_t i = 0; i < bytes.size(); ++i) dst[i] = std::byte{bytes[i]};
            return bytes.size();
        });
        (void)kept;
    });
    in.sendBuffer(std::vector<uint8_t>(4));
    in.emit(8, [](std::span<std::byte>) { return std::optional<std::size_t>(); });
    eco::Builder b(orders);
    b.record([](eco::Builder& r) { r.field("id", 1).field("sku", "apple"); });
    std::vector<uint8_t> blob(1 << 16);
    const std::span<const uint8_t> view(blob);
    eco::Builder lent(orders);
    lent.putBytesLent(view, std::move(blob));
    std::u16string text(10000, u'x');
    const std::u16string_view units(text);
    lent.putStringLent(units, std::move(text));
    lent.putBytesLent(view, nullptr, nullptr);
    const eco::SendResult sent = orders.send(std::move(b));
    eco::setCallbackErrorHandler([](const eco::Port& port, const std::exception* e) { (void)port; (void)e; });
    return static_cast<int>(sent.code) + (eco::inDelivery() ? 1 : 0);
}
