//===- UdpExports.cpp - C exports of Eco.Kernel.Socket (UDP) --------------===//
//
// Natively compiled Elm code calls the bind, send, receive, close and membership kernels of the module `Socket.Udp`
// through the functions here, by symbol name. Each packs its arguments into one value, the *payload*, and returns a
// Task that captures it. The matching body declared in Udp.hpp does the work, each time the Task runs. An export itself
// does no IO.
//
// The parameters follow the kernel's Elm type, given above each function: an Int arrives as a raw `int64_t`, and
// anything else (Bool, String, Bytes, tuple) as an encoded heap word. In those types `FErr` is `( code, message )`, two
// Strings, `UdpT` is `( socketId, ( address, port ) )` and `DgramT` is `( data, ( fromAddress, fromPort ) )`.
//
// The payload layouts are agreed by hand with the bodies in Udp.cpp, which read the slots by position:
//
//   udpBind          tuple2( target, settings )                         mask 0
//   udpSend          tuple3( to, data, Int socketId )                   mask 0x10
//   udpReceive,
//   udpClose         the socket id, a raw Int captured without a tuple
//   udpMembership    tuple2( ( join, group, iface ), Int socketId )     mask 0x4, and 0 for the inner tuple3
//
// A tuple's mask gives the kind of each slot in two bits, slot 0 lowest: 1 is a raw Int, and 0 is a heap word.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Socket/Udp.hpp"

using namespace Eco::System;

extern "C" {

// udpBind : ( String, Int ) -> ( Bool, Bool, Bool ) -> Task FErr UdpT
/// Returns a Task that binds a new UDP socket to `target`, an `( address, port )`, with `settings`, which are
/// `( reuseAddress, broadcast, ipv6Only )`, as `udpBindBody` describes.
uint64_t Eco_Kernel_Socket_udpBind(uint64_t target, uint64_t settings) {
    ECO_KERNEL_GUARD(
        HPointer t = dec(target);
        HPointer s = dec(settings);
        Elm::StackRootGuard g(&t, &s);
        HPointer payload = alloc::tuple2(alloc::boxed(t), alloc::boxed(s), 0);
        return enc(makeAsyncBinding<udpBindBody>(payload));
    )
}

// udpSend : ( String, Int ) -> Bytes -> Int -> Task FErr ()
/// Returns a Task that sends `data` as one datagram from socket `socketId` to `to`, an `( address, port )`, as
/// `udpSendBody` describes.
uint64_t Eco_Kernel_Socket_udpSend(uint64_t to, uint64_t data, int64_t socketId) {
    ECO_KERNEL_GUARD(
        HPointer t = dec(to);
        HPointer d = dec(data);
        Elm::StackRootGuard g(&t, &d);
        HPointer payload =
            alloc::tuple3(alloc::boxed(t), alloc::boxed(d), alloc::unboxedInt(socketId), 0x10);
        return enc(makeAsyncBinding<udpSendBody>(payload));
    )
}

// udpReceive : Int -> Task FErr DgramT
/// Returns a Task that takes the next datagram of socket `socketId`, as `udpReceiveBody` describes.
uint64_t Eco_Kernel_Socket_udpReceive(int64_t socketId) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<udpReceiveBody>(static_cast<uint64_t>(socketId), Elm::PK_Int));
    )
}

// udpClose : Int -> Task Never ()
/// Returns a Task that closes socket `socketId`, as `udpCloseBody` describes.
uint64_t Eco_Kernel_Socket_udpClose(int64_t socketId) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<udpCloseBody>(static_cast<uint64_t>(socketId), Elm::PK_Int));
    )
}

// udpMembership : Bool -> String -> String -> Int -> Task FErr ()
/// Returns a Task that makes socket `socketId` join (`join` True) or leave the multicast group `group`, on the network
/// interface that `iface` chooses, as `udpMembershipBody` describes. `group` is the text of an address, and `iface` is
/// one or empty.
uint64_t Eco_Kernel_Socket_udpMembership(uint64_t join, uint64_t group, uint64_t iface,
                                         int64_t socketId) {
    ECO_KERNEL_GUARD(
        HPointer j = dec(join);   // An embedded constant, True or False.
        HPointer gr = dec(group);
        HPointer i = dec(iface);
        HPointer args = alloc::listNil();
        Elm::StackRootGuard g({&j, &gr, &i, &args});
        args = alloc::tuple3(alloc::boxed(j), alloc::boxed(gr), alloc::boxed(i), 0);
        HPointer payload = alloc::tuple2(alloc::boxed(args), alloc::unboxedInt(socketId), 0x4);
        return enc(makeAsyncBinding<udpMembershipBody>(payload));
    )
}

} // extern "C"
