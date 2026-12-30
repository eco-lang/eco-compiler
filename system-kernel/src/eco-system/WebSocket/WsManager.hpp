//===- WsManager.hpp - The C++ effect manager of WebSocket ----------------===//
//
// An Elm program learns what arrives on a WebSocket through subscriptions, and this component is the effect manager
// that serves them in native code. (JavaScript output runs the Elm manager in `src/WebSocket.elm`, and the JVM has a
// Java one.) It is registered under the key "WebSocket".
//
// `src/WebSocket.elm` declares the subscription type, in its "EFFECT MANAGER" section:
//
//     type MySub msg
//         = OnMessage Int (( Int, String, Bytes ) -> msg)
//         | OnClose Int (( Int, String, Bool ) -> msg)
//
// Both constructors name a WebSocket by its id, the key of its entry in `WsTables`, and carry a *tagger*: the function
// that turns what the subscription reports into a message for the program. An `OnMessage` tagger is given
// `( tag, text, bytes )` for each message, where `tag` is the chunk's `ChannelResult::tag`. A text message fills `text`
// and leaves `bytes` empty, and a binary one the reverse. An `OnClose` tagger is given `( code, reason, clean )`, the
// `WsCloseInfo` of the WebSocket's end. The constants below mirror that declaration. Constructor tags are the
// zero-based declaration indexes, and nothing checks them against the Elm file, so the two must be kept in sync by
// hand.
//
// Messages are not queued here. A WebSocket's received messages are its readable stream, and while some `OnMessage`
// subscription names the WebSocket the manager keeps a subscription reader attached to that readable (`attachReader`),
// which hands each message to every `OnMessage` tagger. When the last such subscription goes, the reader is detached,
// and messages not yet handed over wait on the readable for an ordinary read. Attaching fails while the readable is in
// use, for instance by a parked read. The manager is not told when it becomes free. While an `OnMessage` subscription
// still names the WebSocket, it tries again each time it is given the program's subscriptions, and when the WebSocket
// ends.
//
// The end of a WebSocket, its *close*, is reported to the manager by `wsManagerOnClosed`. While a reader is attached
// that has not yet seen the readable's end, the close waits for it, so that the messages received before the end are
// delivered first. With no reader attached the close does not wait, even if messages are left on the readable. A close
// that finds no `OnClose` subscriber is held, in the WebSocket's `WsTables` entry or, once that is erased, in its
// record among the recently closed WebSockets, for as long as the record lasts. It is delivered once an `OnClose`
// subscription names the WebSocket and no reader holds it back. A close is delivered at most once, to all the
// `OnClose` subscribers of that moment; a later one receives nothing.
//
// A subscribed WebSocket keeps the program running, through at most one Scheduler hold (a liveness count). The hold is
// wanted while an `OnMessage` subscription names a WebSocket that has not ended, or whose attached reader has not yet
// seen the readable's end, and while an `OnClose` subscription names one whose close has not been delivered. A
// WebSocket with neither an entry in `WsTables` nor an undelivered close in a recently closed record has none.
//
// Everything here must be called on the eco thread, the thread that runs Elm code.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_MANAGER_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_MANAGER_HPP

#include <cstdint>

namespace Eco::System {

namespace WsManager {

/// The constructor tag of `OnMessage`.
constexpr uint16_t CTOR_ON_MESSAGE = 0;
/// The constructor tag of `OnClose`.
constexpr uint16_t CTOR_ON_CLOSE = 1;
/// The field of a `MySub` that holds the WebSocket id, a raw Int in both constructors.
constexpr int SUB_WS_FIELD = 0;
/// The field of a `MySub` that holds the tagger.
constexpr int SUB_TAGGER_FIELD = 1;
/// The slot kinds of the fields of a `MySub`, as `alloc::custom` takes them: the id is a raw Int and the tagger a heap
/// word.
constexpr uint64_t SUB_MASK = 0x1;

/// The slot kinds of the `( tag, text, bytes )` tuple given to an `OnMessage` tagger, as `alloc::tuple3` takes them:
/// `tag` is a raw Int and the other two are heap words.
constexpr uint32_t MESSAGE_ARG_MASK = 0x1;
/// The slot kinds of the `( code, reason, clean )` tuple given to an `OnClose` tagger, as `alloc::tuple3` takes them:
/// `code` is a raw Int and the other two are heap words, the Bool included.
constexpr uint32_t CLOSE_ARG_MASK = 0x1;

} // namespace WsManager

/// Tells the manager that WebSocket `wsId` has ended. Its entry must already be marked `closed` and hold the
/// `WsCloseInfo`; without such an entry, nothing is delivered.
///
/// Delivers the close to the `OnClose` subscribers, running the scheduler after each message, unless there are none, it
/// was already delivered, or an attached reader has not yet seen the readable's end. Then updates the WebSocket's hold
/// and, if no subscription, reader or hold of this manager is left for it, asks `wsTablesRetire` to erase its entry.
/// Calls Elm code, and may erase the entry, so a `WsEntry*` the caller holds may be stale afterwards. Eco thread only.
void wsManagerOnClosed(int64_t wsId);

/// Returns whether some subscription, of either kind, names WebSocket `wsId`. Eco thread only.
bool wsManagerHasSubscribers(int64_t wsId);

} // namespace Eco::System

extern "C" {
/// Registers this effect manager under "WebSocket", as `PlatformRuntime::registerManager` describes, and returns the
/// Unit value, encoded. The manager has no commands. Allocates; eco thread only.
///
/// Compiled programs call it by name: the compiler builds the symbol from `Eco_System_registerManager_` and the name of
/// the Elm module.
uint64_t Eco_System_registerManager_WebSocket();
}

#endif // ECO_SYSTEM_WEBSOCKET_WS_MANAGER_HPP
