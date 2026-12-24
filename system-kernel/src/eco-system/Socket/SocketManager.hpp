//===- SocketManager.hpp - The C++ effect manager of Socket ---------------===//
//
// An Elm program that wants a listener's connections as messages subscribes with `Socket.onConnection`. On the native
// backend this component carries those subscriptions out: it is the *effect manager* of the Elm module `Socket`
// (system-kernel/src/Socket.elm), in the sense that `platform/PlatformRuntime.hpp` gives the term. The manager
// functions written in that module are then not run.
//
// The manager knows which subscriptions exist, and `SocketTables` knows the listeners and their connections. At each
// dispatch of the program's subscriptions the manager replaces what it holds and has `SocketTables` bring the
// listeners in line. When a connection is to go to a listener's subscribers, `SocketTables` hands it back through
// `socketManagerDeliver`, and every subscription to that listener gives the program one message. That function and
// `socketManagerHasSubscribers` are declared in `SocketTables.hpp` and defined here.
//
// The manager reads the subscriptions directly from the Elm heap, so it depends on how the compiler lays out the type
// they have in `Socket.elm`:
//
//     type MySub msg = OnConnection Int (ConnArg -> msg)
//
// The `Int` is the listener's id. The function is the *tagger*, which turns a connection into the program's message.
// It is given a *ConnT*, the tuple `( connId, ( readableId, writableId ), ( local, remote ) )`. `readableId` and
// `writableId` name the connection's two streams, and `local` and `remote` are endpoints, each a tuple
// `( kind, text, port )`.
//
// The constants below describe those values as the heap holds them. A *mask* gives each field two bits, field 0 in the
// lowest two: `0b01` for an Int held raw, `0b00` for a heap word. Nothing checks that the constants agree with the Elm
// module, so a change to one must be made to the other.
//
// On Windows any `OnConnection` subscription ends the process with a fatal error, because a subscription has no way to
// report a failure to the program.
//
// Everything here runs on the eco thread, the one that runs Elm code, and takes no lock.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_SOCKET_MANAGER_HPP
#define ECO_SYSTEM_SOCKET_SOCKET_MANAGER_HPP

#include <cstdint>

namespace Eco::System {

namespace SocketManager {

/// The constructor index of `OnConnection`: its zero-based position among the constructors of `MySub`, of which it is
/// the only one.
constexpr uint16_t CTOR_ON_CONNECTION = 0;
/// The index of the field of an `OnConnection` that holds the listener's id, a raw Int.
constexpr int ON_CONNECTION_LISTENER_FIELD = 0;
/// The index of the field of an `OnConnection` that holds the tagger, a function from a ConnT to a message.
constexpr int ON_CONNECTION_TAGGER_FIELD = 1;
/// The mask of an `OnConnection`: the listener's id is raw, the tagger a heap word.
constexpr uint64_t ON_CONNECTION_MASK = 0x1;

/// The mask of a ConnT's outer tuple: the connection's id is raw, the two inner tuples are heap words.
constexpr uint32_t CONN_T_MASK = 0x1;
/// The mask of a ConnT's `( readableId, writableId )`: both are raw.
constexpr uint32_t CONN_IDS_MASK = 0x5;
/// The mask of a ConnT's `( local, remote )`: both are heap words.
constexpr uint32_t CONN_ENDPOINTS_MASK = 0;
/// The mask of an endpoint `( kind, text, port )`: the kind and the port are raw, the text a heap word.
constexpr uint32_t EP_T_MASK = 0x11;

} // namespace SocketManager

} // namespace Eco::System

extern "C" {
/// Registers the manager with `PlatformRuntime` under the home "Socket", and returns the encoded unit value. May
/// collect.
///
/// The compiler makes this symbol's name from the module's name, and has a program that uses the manager call it before
/// the program's effect managers are started. A C++ exception inside ends the process with a fatal error.
uint64_t Eco_System_registerManager_Socket();
}

#endif // ECO_SYSTEM_SOCKET_SOCKET_MANAGER_HPP
