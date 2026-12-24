// A host application includes `eco/eco_embed.hpp` in its own sources, under its own compiler flags. A header that needs
// another one included first can break such a build, as can one that gives a warning where warnings are errors, and a
// template can hide an error until something instantiates it. Compiling this file is the test for those faults: the
// object is never linked, and nothing here runs.
//
// The `embed-header-cxx` target compiles it as C++20 with warnings as errors, and the `test` target depends on that.
// The embedding header must stay the first and only include. The standard library names used below come through it.
//
// What compiling it establishes:
// - The header compiles with nothing included before it, and without the warnings that the target turns on.
// - The calls in `ecoHeaderCheckCxx` resolve to one overload each, and the templates they use instantiate:
//   `Port::subscribe`; `Port::emit`, with a fill that returns a `std::size_t` and one that returns an optional;
//   `Builder::record`; `Builder::field`, with an `int` and a string literal; and the forms of `Builder::putBytesLent`
//   and `Builder::putStringLent` that take an owner.
//
// Among what is not tested: what any of these calls does; the templates `Builder::list`, `Builder::dict` and
// `Builder::putBytesFill`; `Port::emit` with a fill that takes a `std::span<uint8_t>`; a program made of several
// sources that include the header; and that the header needs no internal header of the runtime, because the target's
// include path also holds directories of the runtime's sources.
#include <eco/eco_embed.hpp>

/// Uses the embedding API so that the compiler checks the calls and instantiates the templates among them. It is never
/// called, and the calls are not a usage example: `lent`, for one, is given several values where a port takes one.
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
