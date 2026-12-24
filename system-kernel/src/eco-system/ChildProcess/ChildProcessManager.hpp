//===- ChildProcessManager.hpp - The C++ effect manager of ChildProcess -===//
//
// An Elm program starts a long-lived child process with `ChildProcess.spawn`, a command, and learns of the child
// twice: once it has started, and once its end is reported. This header is the native side of the `ChildProcess` effect
// manager that carries those commands out: the numbers by which it reads the commands, and the export that
// registers it.
//
// An *effect manager* is a set of closures (init, onEffects, onSelfMsg, cmdMap, subMap) registered under a string
// key, here "ChildProcess", before the program starts. The Elm module `ChildProcess` (ChildProcess.elm) declares
// the manager's one command:
//
//     type MyCmd msg
//         = Spawn
//             ( ( String, List String )
//             , ( ( Int, String ), ( Bool, String ) )
//             , ( ( Int, List ( String, String ) ), Int, Int )
//             )
//             (( Process.Id, Maybe ( Int, Int, Int ) ) -> msg)
//             (( Int, Int ) -> msg)
//
// The first field, the *spec*, is `( ( program, args ), ( ( shellKind, customShell ), ( inheritCwd, cwd ) ),
// ( ( envMode, pairs ), runDurationMs, connectionKind ) )`. The second, *onInit*, makes the message that reports
// the start, from the id of the Elm process that stands for the child and, for an External connection, the stream
// ids of the child's stdin, stdout and stderr. The third, *onExit*, makes the message that reports the end from
// `( exitCode, signal )`.
//
// A *connection* kind says how the child's standard input, output and error are connected, and whether the child
// keeps the program running.
//
// The C++ manager reads a command by constructor number and field position, so the constants below must match the
// Elm declaration, and the connection kinds the numbers its `connectionKind` returns. Constructors are numbered from
// 0 in declaration order. Nothing compares the two sides when they are built. When a command is decoded, an `assert`
// checks `SPEC_TRIPLE_MASK` and none of the other constants; a Release build leaves it out by default.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CHILD_PROCESS_CHILD_PROCESS_MANAGER_HPP
#define ECO_SYSTEM_CHILD_PROCESS_CHILD_PROCESS_MANAGER_HPP

#include <cstdint>

namespace Eco::System::ChildProcessManager {

/// The constructor number of `MyCmd`'s `Spawn`.
constexpr uint16_t CTOR_SPAWN = 0;
/// The field of a `Spawn` that holds the spec.
constexpr int SPAWN_SPEC_FIELD = 0;
/// The field of a `Spawn` that holds the onInit function.
constexpr int SPAWN_ON_INIT_FIELD = 1;
/// The field of a `Spawn` that holds the onExit function.
constexpr int SPAWN_ON_EXIT_FIELD = 2;

/// The slot-kind mask of the spec's third tuple, `( ( envMode, pairs ), runDurationMs, connectionKind )`, with two
/// bits for each slot, the first slot lowest: a boxed slot (0), then two raw Ints (1 each).
constexpr uint32_t SPEC_TRIPLE_MASK = 0x14;

/// The connection kind whose child shares the program's stdin, stdout and stderr. The manager treats a number that is
/// none of the four kinds as this one.
constexpr int64_t CONN_INTEGRATED = 0;
/// The connection kind whose child's stdin, stdout and stderr are pipes, handed to the program as streams.
constexpr int64_t CONN_EXTERNAL = 1;
/// The connection kind whose child's stdin, stdout and stderr are the null device.
constexpr int64_t CONN_IGNORED = 2;
/// The connection kind whose child's stdin, stdout and stderr are the null device, whose child is started in a new
/// session or process group, and which does not itself keep the program running. A runDuration limit does, even here,
/// until it expires or the child's end is reported.
constexpr int64_t CONN_DETACHED = 3;

} // namespace Eco::System::ChildProcessManager

extern "C" {
/// Registers the `ChildProcess` effect manager, which has commands and no subscriptions, and returns the encoded
/// `()`.
///
/// The manager carries out the `Spawn` commands it is given in their order. Each starts a child and creates the Elm
/// process that stands for it, which ends when the child's end is reported, unless it is killed first. Killing that
/// process sends the child SIGTERM, and the child's end is still reported. The manager then sends the program the
/// onInit message, and, once the child has ended, the onExit message with the child's `( exitCode, signal )`. If
/// waiting for the child fails, onExit gets `( -1, 0 )` instead, possibly while the child still runs. When spawning
/// fails (the start reports an errno), the program still gets the onInit message, with stream ids 0 for an External
/// connection, followed at once by onExit `( -errno, 0 )`. A program a shell cannot run is reported as an ordinary
/// exit instead. On Windows a `Spawn` ends the program with a fatal error.
///
/// Must be called on the eco thread, the thread that runs the Elm scheduler, before the program's effect managers are
/// started. It allocates on the Elm heap. A C++ exception inside it ends the program with a fatal error.
uint64_t Eco_System_registerManager_ChildProcess();
}

#endif // ECO_SYSTEM_CHILD_PROCESS_CHILD_PROCESS_MANAGER_HPP
