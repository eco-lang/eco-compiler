//===- SystemManager.hpp - The C++ effect manager of `System` -------------===//
//
// An Elm program learns that it has run out of work, or that the process was sent SIGINT or SIGTERM, by subscribing
// through the `System` effect module (`system-kernel/src/System.elm`). In a natively compiled program the manager
// functions written in that module are not used: this component, a set of C++ closures registered under the name
// "System", takes their place. It runs the module's one command and reports its three subscriptions.
//
// The manager reads the module's `MySub` values by constructor tag and field position, and its `MyCmd` values by field
// position alone, taking each to be an `Execute`. The constants below mirror the Elm declarations:
//
//     type MyCmd msg = Execute (Task Never ())          -- tag 0, field 0: the task
//     type MySub msg
//         = OnEmptyEventLoop msg                        -- tag 0, field 0: the msg
//         | OnSignalInterrupt msg                       -- tag 1, field 0: the msg
//         | OnSignalTerminate msg                       -- tag 2, field 0: the msg
//
// A constructor's tag is its zero-based position in the declaration. The task is a heap word. The msg may be
// a raw Int, Float or Char, so it must be read with its slot kind. Nothing checks the constants against the Elm file;
// a change to either must be made to both.
//
// What the manager does with them:
//
//   * `Execute task` spawns `task` as a process of its own, whose result is ignored.
//   * `OnSignalInterrupt msg` and `OnSignalTerminate msg` send `msg` to the program for each SIGINT or SIGTERM that
//     `SignalService` delivers. While such a subscription is listened for, the signal does not end the process.
//   * `OnEmptyEventLoop msg` sends `msg` when the event loop is empty, which is the scheduler's quiescent point: no
//     process to step, no hold and no async source ready. It does so only while the subscription is *armed*. That is
//     one flag for the whole program. It starts set, a delivery clears it, and `rearmEmptyEventLoop` sets it
//     again; neither new work nor a new subscription does. (A heap reset, which only tests make, also sets it, by
//     discarding the manager's state.) The JavaScript kernel (`src/Eco/Kernel/System.js`) must follow the same rule.
//
// When several subscriptions of one kind exist, each msg is sent in subscription order, and the scheduler is drained
// after each. No subscription here takes a hold, so none keeps the program running.
//
// In embed mode none of the three fires, because `SignalService` installs no handlers and the scheduler calls no
// quiescence listeners. On Windows the two signal subscriptions never fire. Where a signal cannot be listened for, it
// keeps the effect it had, and nothing is reported.
//
// Everything here belongs on the eco thread, the one thread that runs Elm code.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SYSTEM_SYSTEM_MANAGER_HPP
#define ECO_SYSTEM_SYSTEM_SYSTEM_MANAGER_HPP

#include <cstdint>

namespace Eco::System::SystemManager {

/// The constructor tag of `Execute`, the only `MyCmd` constructor.
constexpr uint16_t CTOR_EXECUTE = 0;
/// The field of an `Execute` command that holds its task.
constexpr int EXECUTE_TASK_FIELD = 0;

/// The constructor tag of `OnEmptyEventLoop`.
constexpr uint16_t CTOR_ON_EMPTY_EVENT_LOOP = 0;
/// The constructor tag of `OnSignalInterrupt`, the SIGINT subscription.
constexpr uint16_t CTOR_ON_SIGNAL_INTERRUPT = 1;
/// The constructor tag of `OnSignalTerminate`, the SIGTERM subscription.
constexpr uint16_t CTOR_ON_SIGNAL_TERMINATE = 2;
/// The field of every `MySub` constructor that holds its msg. The msg may be a raw Int, Float or Char, so it must
/// be read with its slot kind.
constexpr int SUB_MSG_FIELD = 0;
/// The number of `MySub` constructors. A subscription with a tag at or above it is ignored.
constexpr int SUB_CTOR_COUNT = 3;

/// Arms the empty-event-loop subscription, so that `OnEmptyEventLoop` delivers the next time the event loop is empty.
///
/// With no such subscription the arming stays in force. Arming when already armed changes nothing. Must be called on
/// the eco thread.
void rearmEmptyEventLoop();

} // namespace Eco::System::SystemManager

extern "C" {
/// Registers this manager's closures with `PlatformRuntime` under the name "System", and returns the encoded Unit
/// word. May collect.
///
/// Must be called on the eco thread, before the program's effects are set up: `PlatformRuntime::registerManager` says
/// what happens to a manager registered later. A C++ exception inside it ends the process through
/// `Eco::Kernel::reportFatal`.
uint64_t Eco_System_registerManager_System();
}

#endif // ECO_SYSTEM_SYSTEM_SYSTEM_MANAGER_HPP
