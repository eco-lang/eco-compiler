//===- UdpManager.hpp - The C++ effect manager of Socket.Udp --------------===//
//
// An Elm program subscribes to the datagrams of a bound UDP socket with `Socket.Udp.onMessage`. On the native backend
// this component keeps those subscriptions. It is an effect manager written in C++, a set of closures registered with
// `PlatformRuntime`, which hands it the program's current subscriptions when the program starts and again after each
// message that the program handles. Each such handover is called an *update* here.
//
// Subscriptions are to sockets, by socket id. Each has a *tagger*, the function that turns a datagram into a message
// for the program. Every update replaces all the taggers held, and `Udp` is then told to bring its sockets in line. A
// datagram that `Udp` passes to the manager goes to each tagger of its socket, in subscription order. The sockets, the
// datagrams and the choice between a waiting `receive` and the subscriptions belong to `Udp`. The two call each other:
// the functions `Udp` calls, `udpManagerHasSubscribers` and `udpManagerDeliver`, are declared in Udp.hpp and defined
// here.
//
// Compiled Elm code makes the subscriptions that the manager reads, so the two must agree on the layout. In
// `system-kernel/src/Socket/Udp.elm`, with the alias `DatagramArg` written out, a subscription is
//
//     type MySub msg = OnMessage Int (( Bytes, ( String, Int ) ) -> msg)
//
// The argument of the tagger is a *DgramT*, the datagram as `( data, ( fromAddress, fromPort ) )`, which `Udp` builds.
// The constants below give both layouts. A constructor's tag is its zero-based index in the declaration. A *kind mask*
// has two bits for each slot, slot 0 lowest: 0 for a heap reference and 1 for a raw Int, one stored as its bits. The
// constants must change whenever the Elm types do, and nothing checks that they agree.
//
// The manager has no commands. On Windows a subscription ends the process with an error message. Everything here
// belongs on the eco thread, the thread that runs Elm code, and there is no lock.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_UDP_MANAGER_HPP
#define ECO_SYSTEM_SOCKET_UDP_MANAGER_HPP

#include <cstdint>

namespace Eco::System {

namespace UdpManager {

/// The constructor tag of `OnMessage`, the only constructor of `MySub`.
constexpr uint16_t CTOR_ON_MESSAGE = 0;
/// The slot of an `OnMessage` value that holds the socket id, a raw Int.
constexpr int ON_MESSAGE_SOCKET_FIELD = 0;
/// The slot of an `OnMessage` value that holds the tagger closure.
constexpr int ON_MESSAGE_TAGGER_FIELD = 1;
/// The kind mask of an `OnMessage` value: a raw Int, then a heap reference.
constexpr uint64_t ON_MESSAGE_MASK = 0x1;

/// The kind mask of a DgramT's outer pair, `( data, from )`: two heap references.
constexpr uint32_t DGRAM_T_MASK = 0;
/// The kind mask of a DgramT's inner pair, `( fromAddress, fromPort )`: a heap reference, then a raw Int.
constexpr uint32_t DGRAM_FROM_MASK = 0x4;

} // namespace UdpManager

} // namespace Eco::System

extern "C" {
/// Registers the effect manager with `PlatformRuntime` under the name "Socket.Udp", and returns unit as an encoded heap
/// word.
///
/// It must be called before the program's effect managers are started, because `PlatformRuntime::setupEffects` starts
/// only the managers that are registered by then. The compiler puts the call in the generated function
/// `@__eco_register_ports`, which the generated `@main` calls before the program's own `main`. It allocates, so it may
/// collect. A C++ exception inside it ends the process through `Eco::Kernel::reportFatal`. Eco thread only.
uint64_t Eco_System_registerManager_Socket_Udp();
}

#endif // ECO_SYSTEM_SOCKET_UDP_MANAGER_HPP
