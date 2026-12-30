//===- SocketExports.cpp - C exports of Eco.Kernel.Socket (stream) --------===//
//
// The functions here are the stream-socket and lookup kernels of `Eco.Kernel.Socket` that natively compiled Elm code
// calls, by C symbol name. The Elm wrappers that call them are in Socket.elm, Socket/Tcp.elm and Socket/Unix.elm, and
// the argument types here follow the wrappers' annotations: an Int arrives as an `int64_t`, and a Bool, String or tuple
// as the bits of a heap word, in a `uint64_t`.
//
// Each function only makes a Task. The work is done by a *body*, declared in Socket.hpp, which is called each time the
// Task runs and is given one captured value, the *payload*. A function therefore packs its arguments into a payload
// and wraps it with the body. The bodies unpack these layouts, and nothing checks that the two sides agree:
//
//   lookup, unixConnect              the String itself
//   tcpConnect, tcpListen,
//   unixListen                       a 2-tuple of the two arguments, both heap words (mask 0)
//   accept, closeListener,
//   close, reset, peerCredentials    the id, captured raw: its bits, with no heap object
//   setNoDelay                       a 2-tuple of the Bool, a heap word, and the raw Int id (mask 0x4)
//   setKeepAlive                     a 2-tuple of the raw Int seconds and the raw Int id (mask 0x5)
//
// A tuple's mask gives the kind of each slot in two bits, slot 0 lowest: 0 is a heap word and 1 a raw Int.
//
// Every exported function allocates on the Elm heap, so a call may run a collection. A C++ exception inside one ends
// the process, as `ECO_KERNEL_GUARD` describes.
//
// The line above each function gives its Elm type, with these names for the tuples in it:
//
//   FErr       ( code, message ), two Strings
//   Endpoint   ( kind, text, port ), an Int, a String and an Int; kind is 0 for TCP and 1 for Unix
//   ConnT      ( id, ( readableId, writableId ), ( local, remote ) ), Int ids and two Endpoints
//   ListenT    ( id, bound ), an Int id and an Endpoint
//   CredT      ( pid, uid, gid ), three Ints
//
//===----------------------------------------------------------------------===//

#include "eco-system/Socket/Socket.hpp"

using namespace Eco::System;

namespace {

/// Returns the 2-tuple `( a, b )`, where `a` and `b` are the bits of heap words. The caller need not root either one
/// unless it uses it again afterwards. The result is not rooted.
HPointer pairPayload(uint64_t a, uint64_t b) {
    HPointer aHP = dec(a);
    HPointer bHP = dec(b);
    Elm::StackRootGuard g(&aHP, &bHP);
    return alloc::tuple2(alloc::boxed(aHP), alloc::boxed(bHP), 0);
}

} // namespace

extern "C" {

// lookup : String -> Task FErr (List String)
/// Returns a Task that resolves the host name `name` to its addresses as text, as `socketLookupBody` describes.
uint64_t Eco_Kernel_Socket_lookup(uint64_t name) {
    ECO_KERNEL_GUARD(return enc(makeAsyncBinding<socketLookupBody>(dec(name)));)
}

// tcpConnect : ( String, Int, Int ) -> ( Bool, Int ) -> Task FErr ConnT
/// Returns a Task that connects to a TCP address, as `socketTcpConnectBody` describes.
///
/// `target` is `( address, port, timeoutMs )` and `settings` is `( noDelay, keepAliveSec )`. Their values mean what the
/// `ConnectSpec` members of the same names do.
uint64_t Eco_Kernel_Socket_tcpConnect(uint64_t target, uint64_t settings) {
    ECO_KERNEL_GUARD(
        HPointer payload = pairPayload(target, settings);
        return enc(makeAsyncBinding<socketTcpConnectBody>(payload));
    )
}

// unixConnect : String -> Task FErr ConnT
/// Returns a Task that connects to the Unix socket at `path`, as `socketUnixConnectBody` describes.
uint64_t Eco_Kernel_Socket_unixConnect(uint64_t path) {
    ECO_KERNEL_GUARD(return enc(makeAsyncBinding<socketUnixConnectBody>(dec(path)));)
}

// tcpListen : ( String, Int ) -> ( Int, Bool ) -> Task FErr ListenT
/// Returns a Task that listens on a TCP address, as `socketTcpListenBody` describes.
///
/// `target` is `( address, port )` and `settings` is `( backlog, ipv6Only )`. Their values mean what the parameters of
/// `tcpListenOn` with the same names do.
uint64_t Eco_Kernel_Socket_tcpListen(uint64_t target, uint64_t settings) {
    ECO_KERNEL_GUARD(
        HPointer payload = pairPayload(target, settings);
        return enc(makeAsyncBinding<socketTcpListenBody>(payload));
    )
}

// unixListen : String -> ( Bool, Int ) -> Task FErr ListenT
/// Returns a Task that listens on a Unix socket at `path`, as `socketUnixListenBody` describes.
///
/// `settings` is `( removeExisting, mode )`. Their values mean what the parameters of `unixListenOn` with the same
/// names do; a negative mode leaves the socket file's permissions alone.
uint64_t Eco_Kernel_Socket_unixListen(uint64_t path, uint64_t settings) {
    ECO_KERNEL_GUARD(
        HPointer payload = pairPayload(path, settings);
        return enc(makeAsyncBinding<socketUnixListenBody>(payload));
    )
}

// accept : Int -> Task FErr ConnT
/// Returns a Task that accepts one connection on listener `listenerId`, as `socketAcceptBody` describes.
uint64_t Eco_Kernel_Socket_accept(int64_t listenerId) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<socketAcceptBody>(static_cast<uint64_t>(listenerId), Elm::PK_Int));
    )
}

// closeListener : Int -> Task FErr ()
/// Returns a Task that closes listener `listenerId`, as `socketCloseListenerBody` describes.
uint64_t Eco_Kernel_Socket_closeListener(int64_t listenerId) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<socketCloseListenerBody>(static_cast<uint64_t>(listenerId), Elm::PK_Int));
    )
}

// close : Int -> Task Never ()
/// Returns a Task that asks for connection `connId` to be aborted, as `socketCloseBody` describes. The Task does not
/// wait for the abort.
uint64_t Eco_Kernel_Socket_close(int64_t connId) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<socketCloseBody>(static_cast<uint64_t>(connId), Elm::PK_Int));
    )
}

// reset : Int -> Task Never ()
/// Returns a Task that asks for connection `connId` to be aborted with the `reset` of `Conn::abort` set, as
/// `socketResetBody` describes. The Task does not wait for the abort.
uint64_t Eco_Kernel_Socket_reset(int64_t connId) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<socketResetBody>(static_cast<uint64_t>(connId), Elm::PK_Int));
    )
}

// setNoDelay : Bool -> Int -> Task FErr ()
/// Returns a Task that sets TCP_NODELAY to `noDelay`, a Bool, on connection `connId`, as `socketSetNoDelayBody`
/// describes.
uint64_t Eco_Kernel_Socket_setNoDelay(uint64_t noDelay, int64_t connId) {
    ECO_KERNEL_GUARD(
        HPointer b = dec(noDelay);   // not rooted: True and False are embedded constants, which do not move
        HPointer payload = alloc::tuple2(alloc::boxed(b), alloc::unboxedInt(connId), 0x4);
        return enc(makeAsyncBinding<socketSetNoDelayBody>(payload));
    )
}

// setKeepAlive : Int -> Int -> Task FErr ()
/// Returns a Task that turns TCP keep-alive on for connection `connId` with an idle time of `seconds`, or off when
/// `seconds` is 0 or less, as `socketSetKeepAliveBody` describes.
uint64_t Eco_Kernel_Socket_setKeepAlive(int64_t seconds, int64_t connId) {
    ECO_KERNEL_GUARD(
        HPointer payload =
            alloc::tuple2(alloc::unboxedInt(seconds), alloc::unboxedInt(connId), 0x5);
        return enc(makeAsyncBinding<socketSetKeepAliveBody>(payload));
    )
}

// peerCredentials : Int -> Task FErr CredT
/// Returns a Task that succeeds with the peer credentials of the Unix connection `connId`, as
/// `socketPeerCredentialsBody` describes.
uint64_t Eco_Kernel_Socket_peerCredentials(int64_t connId) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<socketPeerCredentialsBody>(static_cast<uint64_t>(connId), Elm::PK_Int));
    )
}

} // extern "C"
