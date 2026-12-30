//===- Spawn.hpp - the runtime's spawn interface, in Eco::System ----------===//
//
// The ChildProcess code of eco/system starts child processes with `spawnChild`, which belongs to the runtime and lives
// in another namespace, `Elm::platform`. This header makes that function, and the types and constants of its
// interface, usable in `Eco::System` without qualification. It declares no function, type or constant of its own.
//
// Each name below is documented on its declaration in `platform/Spawn.hpp` (runtime/src/platform), a different header
// with the same file name. That header declares more than is brought in here, such as `registerProcessHandle`. Code
// that needs one of the others names it in `Elm::platform`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CHILD_PROCESS_SPAWN_HPP
#define ECO_SYSTEM_CHILD_PROCESS_SPAWN_HPP

#include "platform/Spawn.hpp"

namespace Eco::System {

using Elm::platform::kShellNone;
using Elm::platform::kShellDefault;
using Elm::platform::kShellCustom;
using Elm::platform::kEnvInherit;
using Elm::platform::kEnvMerge;
using Elm::platform::kEnvReplace;
using Elm::platform::SpawnSpec;
using Elm::platform::StdioMode;
using Elm::platform::SpawnedChild;
using Elm::platform::spawnChild;

} // namespace Eco::System

#endif // ECO_SYSTEM_CHILD_PROCESS_SPAWN_HPP
