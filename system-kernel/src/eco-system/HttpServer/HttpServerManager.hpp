//===- HttpServerManager.hpp - The C++ effect manager of Http.Server ------===//
//
// An Elm program serves HTTP through the `Http.Server` module, whose commands and subscriptions need an effect manager
// to carry them out. On the native backend this component is that manager. It is registered under the module name
// "Http.Server", and takes the place of the manager functions written in Elm in `src/Http/Server.elm`.
//
// `PlatformRuntime` says what an effect manager is and when each of its closures is called. Two of its terms matter
// here. The *router* is the value a manager passes to `sendToApp` to send the program a message. A *tagger* is the Elm
// function a subscription carries, which turns an event into such a message.
//
// The manager has one command and one subscription:
//   * `Respond task` carries the kernel task that writes one response. The manager runs each such task in a process of
//     its own.
//   * `OnRequest serverId tagger` asks for the requests of one server. The manager keeps the taggers of every server
//     that is subscribed to.
//
// `HttpTables` owns the servers and their requests, and decides when a request is delivered. It reaches the manager
// through `HttpManagerHooks`, to ask whether a server has a subscriber and to hand over a request. The manager
// delivers a request by building one Elm value from it, the *tagger argument*, calling every tagger of the server on
// that value, and sending each result to the program.
//
// The tagger argument is `( ( method, absoluteUrl ), ( headers, body ), ( responseKey, flags, upgradeToken ) )`.
// `headers` is a list with one `( name, [ value ] )` entry for each element of `RequestData::headers`, in the same
// order, so a name can occur more than once. `body` is a `Bytes`. `responseKey` is the key by which `HttpTables` knows
// the request. `absoluteUrl` is `RequestData::url`, `upgradeToken` is `RequestData::upgrade`, and `method` and `flags`
// are the members of those names.
//
// The constants below describe the heap layouts of these Elm values, which the C++ code reads and builds directly. A
// constructor tag is the zero-based index of the constructor in its Elm type declaration. The tags and fields must
// agree with `MyCmd`, `MySub` and `RequestArg` in `src/Http/Server.elm`, and nothing checks that they do. A mask gives
// the kind of each slot in 2 bits, lowest slot first: 0 for a heap word and 1 for a raw Int, which is the number itself
// and not a reference.
//
// Everything here must run on the eco thread, the thread that runs Elm code; nothing is locked. On Windows an
// `OnRequest` subscription ends the program with a fatal error.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_MANAGER_HPP
#define ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_MANAGER_HPP

#include <cstdint>

namespace Eco::System {

namespace HttpServerManager {

/// The constructor tag of `Respond`, the only constructor of `MyCmd`.
constexpr uint16_t CTOR_RESPOND = 0;
/// The field of `Respond` that holds its task, a heap word.
constexpr int RESPOND_TASK_FIELD = 0;

/// The constructor tag of `OnRequest`, the only constructor of `MySub`.
constexpr uint16_t CTOR_ON_REQUEST = 0;
/// The field of `OnRequest` that holds the server id, a raw Int.
constexpr int ON_REQUEST_SERVER_FIELD = 0;
/// The field of `OnRequest` that holds the tagger, a heap word.
constexpr int ON_REQUEST_TAGGER_FIELD = 1;
/// The slot kinds of an `OnRequest` value: field 0 a raw Int, field 1 a heap word.
constexpr uint64_t ON_REQUEST_MASK = 0x1;

/// The slot kinds of the outer triple of the tagger argument: all three heap words.
constexpr uint32_t TAGGER_ARG_MASK = 0;
/// The slot kinds of the `( responseKey, flags, upgradeToken )` triple: slots 0 and 1 raw Ints, slot 2 a heap
/// word.
constexpr uint32_t TAGGER_KEY_MASK = 0x5;

/// The bits of `flags` that hold the HTTP version: 0 for HTTP/1.0, 1 for HTTP/1.1, 2 for HTTP/2.
constexpr int64_t FLAG_VERSION_MASK = 0x3;
/// The bit of `flags` that is set when the request came over TLS.
constexpr int64_t FLAG_TLS = 0x4;

} // namespace HttpServerManager

} // namespace Eco::System

extern "C" {
/// Registers the manager under "Http.Server" with `PlatformRuntime`, replacing the closures of any manager already
/// registered under that name, and installs its `HttpManagerHooks` in `HttpTables`. Returns the encoded unit value. May
/// collect.
///
/// It must be called on the eco thread, and before the program starts its managers: `PlatformRuntime::registerManager`
/// says what becomes of one registered later. A C++ exception ends the program with a fatal error.
uint64_t Eco_System_registerManager_Http_Server();
}

#endif // ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_MANAGER_HPP
