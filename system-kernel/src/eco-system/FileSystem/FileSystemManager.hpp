//===- FileSystemManager.hpp - The C++ effect manager of `FileSystem` ----===//
//
// An Elm program that wants to know when files change subscribes with `FileSystem.watch` or
// `FileSystem.watchRecursive`. On the native backend this component carries those subscriptions out: it is the
// *effect manager* of the Elm module `FileSystem` (system-kernel/src/FileSystem.elm), in the sense that
// `platform/PlatformRuntime.hpp` gives the term. The manager functions written in that module are then not run.
//
// Each time the program's subscriptions are dispatched, the manager starts and stops watches so that they match, and
// it sends the program a message for each event of a watch. `Fs::WatchService` notices the changes themselves, and
// its header says what an event reports and when. Subscriptions with the same path text and the same `recursive`
// flag share one watch, and each of its events goes to all of them.
//
// The manager reads the subscriptions directly from the Elm heap, so it depends on how the compiler lays out the
// type they have in `FileSystem.elm`:
//
//     type MySub msg = Watch String Bool (( Int, Maybe String ) -> msg)
//
// All three fields hold heap words, in declaration order. The function in the last field is the *tagger*, which turns
// an event into the program's message. It is given the tuple `( kind, relativePath )`. `kind` is `KIND_CHANGED` or
// `KIND_MOVED`, held as a raw Int. `relativePath` is `Just` a path relative to the watched one, with `/` separators, or
// `Nothing` when the event names no entry. The constants below mirror these two agreements with the Elm module. Nothing
// checks that the two sides agree, so a change to one must be made to the other.
//
// A watch keeps the program from ending for lack of work until no subscription asks for it, even if the watched path
// has been deleted meanwhile. A path that cannot be watched gives no events, does not keep the program running, and
// reports no error. It is not tried again while a subscription with the same path text and flag remains. On Windows,
// where nothing can be watched, any `Watch` subscription ends the process with a fatal error.
//
// Everything here runs on the eco thread, the one that runs Elm code.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_FILESYSTEM_FILESYSTEM_MANAGER_HPP
#define ECO_SYSTEM_FILESYSTEM_FILESYSTEM_MANAGER_HPP

#include <cstdint>

namespace Eco::System::FileSystemManager {

/// The constructor index of `Watch`, the only constructor of `MySub`. The compiler numbers constructors from 0 in
/// declaration order.
constexpr uint16_t CTOR_WATCH = 0;
/// The index of the field of a `Watch` that holds the watched path, an Elm `String`.
constexpr int WATCH_PATH_FIELD = 0;
/// The index of the field of a `Watch` that holds the `recursive` flag, an Elm `Bool`.
constexpr int WATCH_RECURSIVE_FIELD = 1;
/// The index of the field of a `Watch` that holds the tagger, a function of type `( Int, Maybe String ) -> msg`.
constexpr int WATCH_TAGGER_FIELD = 2;

/// The event kind meaning that an entry's contents or attributes changed. The Elm module turns it into `Changed`.
///
/// This and `KIND_MOVED` name the numbers that `Fs::WatchEvent::kind` holds, which reach the tagger unchanged.
constexpr int KIND_CHANGED = 0;
/// The event kind meaning that an entry was created, deleted, renamed or replaced, or, in an event with no path, that
/// changes may have been lost. The Elm module turns it into `Moved`.
constexpr int KIND_MOVED = 1;

} // namespace Eco::System::FileSystemManager

extern "C" {
/// Registers this effect manager with `PlatformRuntime` under the name "FileSystem", and returns the encoded unit
/// value. May collect. A C++ exception ends the process with a fatal error.
///
/// It must be called on the eco thread, and before `PlatformRuntime::setupEffects`, which starts the managers
/// registered by then. The compiler builds the function's name from the Elm module's name and emits the call.
uint64_t Eco_System_registerManager_FileSystem();
}

#endif // ECO_SYSTEM_FILESYSTEM_FILESYSTEM_MANAGER_HPP
