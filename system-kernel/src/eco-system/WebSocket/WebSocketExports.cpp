//===- WebSocketExports.cpp - C exports of Eco.Kernel.WebSocket -----------===//
//
// The Elm module `WebSocket` opens and uses WebSockets through the kernel module `Eco.Kernel.WebSocket`. This file
// defines that module's functions as C symbols, which natively compiled Elm code calls. JavaScript output uses
// `WebSocket.js`, and JVM output `WebSocket.java`.
//
// Apart from `acceptFor`, which returns its String at once, an export only makes a Task. The work is done by a body
// declared in `WebSocket.hpp`, each time the Task runs. The body gets one captured value, so an export with several
// arguments packs them into a tuple, the payload, whose layout the body's comment gives. On Windows no WebSocket can be
// opened; `WebSocket.hpp` says what the bodies do there.
//
// Two kinds of id appear below. A handshake id names a connection, or an HTTP/2 stream, whose opening request or
// response has been read and which is not yet a WebSocket. A WebSocket id names a WebSocket that `open` made. They are
// separate number series.
//
// The comment on each export ends with its Elm type. An Int argument arrives as an `int64_t`. Any other argument, and
// the result, is the `uint64_t` word of a heap value, which `dec` and `enc` convert. A Task that can fail does so with
// `( code, message )`.
//
// Three functions of the kernel module have no symbol here: `attachMessageListener`, `attachCloseListener` and
// `holdClose`. Only the Elm code of the "WebSocket" effect manager calls them, and `WsManager.cpp` replaces that code
// with a C++ manager.
//
//===----------------------------------------------------------------------===//

#include "eco-system/WebSocket/WebSocket.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"

using namespace Eco::System;

namespace {

/// Returns the payload of `dial`: a new 3-tuple of the heap values whose words are `target`, `tls` and `request`. A GC
/// point; the three values are rooted while the tuple is allocated.
HPointer dialPayload(uint64_t target, uint64_t tls, uint64_t request) {
    HPointer a = dec(target);
    HPointer b = dec(tls);
    HPointer c = dec(request);
    Elm::StackRootGuard g({&a, &b, &c});
    return alloc::tuple3(alloc::boxed(a), alloc::boxed(b), alloc::boxed(c), 0);
}

/// Returns the payload of `open`: the new tuple `( ( id, response ), params, ( fromWire, toWire ) )`, with `id` stored
/// as a raw Int and the other arguments given as the words of heap values. A GC point; those values are rooted while
/// the tuples are allocated.
HPointer openPayload(int64_t id, uint64_t response, uint64_t params, uint64_t fromWire,
                     uint64_t toWire) {
    HPointer r = dec(response);
    HPointer p = dec(params);
    HPointer f = dec(fromWire);
    HPointer t = dec(toWire);
    HPointer first = alloc::listNil();
    HPointer fns = alloc::listNil();
    Elm::StackRootGuard g({&r, &p, &f, &t, &first, &fns});
    first = alloc::tuple2(alloc::unboxedInt(id), alloc::boxed(r), 0x1);
    fns = alloc::tuple2(alloc::boxed(f), alloc::boxed(t), 0);
    return alloc::tuple3(alloc::boxed(first), alloc::boxed(p), alloc::boxed(fns), 0);
}

} // namespace

extern "C" {

/// Returns a Task that makes a new random `Sec-WebSocket-Key` on each run and gives it with the
/// `Sec-WebSocket-Accept` value that answers it. The body is `wsHandshakeKeyBody`.
///
/// `Task Never ( String, String )`
uint64_t Eco_Kernel_WebSocket_handshakeKey() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<wsHandshakeKeyBody>(alloc::unit()));
    )
}

/// Returns the `Sec-WebSocket-Accept` value that answers the `Sec-WebSocket-Key` value `key`, as `wsAcceptFor` computes
/// it. The result is a String, not a Task.
///
/// `String -> String`
uint64_t Eco_Kernel_WebSocket_acceptFor(uint64_t key) {
    ECO_KERNEL_GUARD(
        std::string accept = wsAcceptFor(toStdString(dec(key)));
        return enc(alloc::allocStringFromUTF8(accept));
    )
}

/// Returns a Task that connects to a WebSocket server, sends the opening request and gives the response with a new
/// handshake id. The body is `wsDialBody`.
///
/// `( List String, Int, Int ) -> ( ( Bool, String ), ( Int, String ), ( Bool, Bool ) )
/// -> ( String, List ( String, String ) )
/// -> Task ( String, String ) ( Int, ( Int, Bool ), List ( String, List String ) )`
uint64_t Eco_Kernel_WebSocket_dial(uint64_t target, uint64_t tls, uint64_t request) {
    ECO_KERNEL_GUARD(
        HPointer payload = dialPayload(target, tls, request);
        return enc(makeAsyncBinding<wsDialBody>(payload));
    )
}

/// Returns a Task that takes over the `Socket.Connection` with id `connId`, reads an opening request from it, and
/// gives the request with a new handshake id. `timeoutMs` is the time limit in milliseconds; 0 or less sets none. The
/// body is `wsReadUpgradeBody`.
///
/// `Int -> Int -> Task ( String, String )
/// ( Int, ( String, String, String ), ( List ( String, List String ), Bool, ( Int, String, Int ) ) )`
uint64_t Eco_Kernel_WebSocket_readUpgrade(int64_t connId, int64_t timeoutMs) {
    ECO_KERNEL_GUARD(
        HPointer payload = alloc::tuple2(alloc::unboxedInt(connId), alloc::unboxedInt(timeoutMs), 0x5);
        return enc(makeAsyncBinding<wsReadUpgradeBody>(payload));
    )
}

/// Returns a Task that opens a WebSocket on the handshake `id`, and gives the new WebSocket's id, the ids of its
/// readable and writable streams, and its local and remote endpoints. The body is `wsOpenBody`.
///
/// A server's handshake is first answered with `response`; a client's sends nothing. `fromWire` and `toWire` are
/// functions: the first turns what arrives into the values of the readable stream, and the second turns the values
/// written to the writable stream into what is sent.
///
/// `Int -> ( Int, List ( String, String ) )
/// -> ( ( Int, Int, Int ), ( Int, Int, Int ), ( Int, ( Bool, Int ), ( Bool, Int ) ) )
/// -> (( Int, String, Bytes ) -> a) -> (b -> ( Int, String, Bytes ))
/// -> Task ( String, String ) ( Int, ( Int, Int ), ( ( Int, String, Int ), ( Int, String, Int ) ) )`
uint64_t Eco_Kernel_WebSocket_open(int64_t id, uint64_t response, uint64_t params,
                                   uint64_t fromWire, uint64_t toWire) {
    ECO_KERNEL_GUARD(
        HPointer payload = openPayload(id, response, params, fromWire, toWire);
        return enc(makeAsyncBinding<wsOpenBody>(payload));
    )
}

/// Returns a Task that refuses the server handshake `id` with an HTTP response made from `response`, a status, headers
/// and a body. The Task's body is `wsRejectBody`.
///
/// `Int -> ( Int, List ( String, String ), String ) -> Task Never ()`
uint64_t Eco_Kernel_WebSocket_reject(int64_t id, uint64_t response) {
    ECO_KERNEL_GUARD(
        HPointer r = dec(response);
        Elm::StackRootGuard g(&r);
        HPointer payload = alloc::tuple2(alloc::unboxedInt(id), alloc::boxed(r), 0x1);
        return enc(makeAsyncBinding<wsRejectBody>(payload));
    )
}

/// Returns a Task that drops the handshake `id` without answering it. The body is `wsAbandonBody`, which gets `id` as a
/// raw Int.
///
/// `Int -> Task Never ()`
uint64_t Eco_Kernel_WebSocket_abandon(int64_t id) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<wsAbandonBody>(static_cast<uint64_t>(id), Elm::PK_Int));
    )
}

/// Returns a Task that starts the closing handshake of the WebSocket `wsId` with `code` and the String `reason`, unless
/// one has started or the WebSocket has ended. To wait for the WebSocket to end, use the Task of `closed`. The body is
/// `wsCloseBody`.
///
/// `Int -> Int -> String -> Task Never ()`
uint64_t Eco_Kernel_WebSocket_close(int64_t wsId, int64_t code, uint64_t reason) {
    ECO_KERNEL_GUARD(
        HPointer r = dec(reason);
        Elm::StackRootGuard g(&r);
        HPointer payload = alloc::tuple3(alloc::unboxedInt(wsId), alloc::unboxedInt(code),
                                         alloc::boxed(r), 0x5);
        return enc(makeAsyncBinding<wsCloseBody>(payload));
    )
}

/// Returns a Task that waits for the WebSocket `wsId` to end and gives `( code, reason, clean )`, as `wsClosedBody`
/// describes. That body gets `wsId` as a raw Int.
///
/// `Int -> Task Never ( Int, String, Bool )`
uint64_t Eco_Kernel_WebSocket_closed(int64_t wsId) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<wsClosedBody>(static_cast<uint64_t>(wsId), Elm::PK_Int));
    )
}

/// Returns a Task that pings the WebSocket `wsId` and gives the round-trip time in milliseconds. The body is
/// `wsPingBody`, which gets `wsId` as a raw Int.
///
/// `Int -> Task ( String, String ) Int`
uint64_t Eco_Kernel_WebSocket_ping(int64_t wsId) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<wsPingBody>(static_cast<uint64_t>(wsId), Elm::PK_Int));
    )
}

/// Returns a Task that opens one outgoing message of the WebSocket `wsId`, to be written in pieces, and gives the id of
/// the writable stream for it. A `kind` of 1 is a text message; any other is binary. The body is `wsOpenOutgoingBody`.
///
/// `Int -> Int -> Task ( String, String ) Int`
uint64_t Eco_Kernel_WebSocket_openOutgoing(int64_t wsId, int64_t kind) {
    ECO_KERNEL_GUARD(
        HPointer payload = alloc::tuple2(alloc::unboxedInt(wsId), alloc::unboxedInt(kind), 0x5);
        return enc(makeBinding<wsOpenOutgoingBody>(payload));
    )
}

} // extern "C"
