//===- TlsExports.cpp - C exports of Eco.Kernel.Tls -----------------------===//
//
// The Elm module `Socket.Tls` opens TLS connections and listeners through the kernel module `Eco.Kernel.Tls`. This file
// defines that module's functions as C symbols, for code that calls them by symbol. JavaScript output uses `Tls.js`.
//
// An export only makes a Task. The work is done by a body declared in `Tls.hpp`, each time the Task runs. The body gets
// one captured value, so an export with several arguments packs them into a tuple, the payload.
//
// The comment on each export ends with its Elm type. An Int argument arrives as an `int64_t`. Any other argument, and
// the Task returned, is the `uint64_t` word of a heap value, which `dec` and `enc` convert.
//
// No OpenSSL header is included here, so this file also builds on Windows, where the Tasks fail with `ENOTSUP`.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Tls/Tls.hpp"

using namespace Eco::System;

namespace {

/// Returns a new 3-tuple of the heap values whose words are `a`, `b` and `c`, none of which may be a raw Int, Float or
/// Char. A GC point; the three values are rooted while the tuple is allocated.
HPointer triplePayload(uint64_t a, uint64_t b, uint64_t c) {
    HPointer aHP = dec(a);
    HPointer bHP = dec(b);
    HPointer cHP = dec(c);
    Elm::StackRootGuard g(&aHP, &bHP, &cHP);
    return alloc::tuple3(alloc::boxed(aHP), alloc::boxed(bHP), alloc::boxed(cHP), 0);
}

} // namespace

extern "C" {

/// Returns a Task that opens a TLS connection, with the arguments that `tlsConnectBody` describes.
///
///     connect : ( String, Int, Int ) -> ( Bool, Int ) -> ( String, ( Int, String ), List String )
///         -> Task ( String, String ) ( Int, ( Int, Int ), ( ( Int, String, Int ), ( Int, String, Int ) ) )
uint64_t Eco_Kernel_Tls_connect(uint64_t target, uint64_t settings, uint64_t tls) {
    ECO_KERNEL_GUARD(
        HPointer payload = triplePayload(target, settings, tls);
        return enc(makeAsyncBinding<tlsConnectBody>(payload));
    )
}

/// Returns a Task that opens a TLS listener, with the arguments that `tlsListenBody` describes.
///
///     listen : ( String, Int ) -> ( Int, Bool ) -> ( String, String, List String )
///         -> Task ( String, String ) ( Int, ( Int, String, Int ) )
uint64_t Eco_Kernel_Tls_listen(uint64_t target, uint64_t settings, uint64_t tls) {
    ECO_KERNEL_GUARD(
        HPointer payload = triplePayload(target, settings, tls);
        return enc(makeAsyncBinding<tlsListenBody>(payload));
    )
}

/// Returns a Task that reports what the TLS handshake of the connection with id `connId` negotiated, as `tlsInfoBody`
/// describes. The Task captures the id as a raw Int, not as a heap value.
///
///     info : Int -> Task ( String, String ) ( String, Maybe String, String )
uint64_t Eco_Kernel_Tls_info(int64_t connId) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<tlsInfoBody>(static_cast<uint64_t>(connId), Elm::PK_Int));
    )
}

} // extern "C"
