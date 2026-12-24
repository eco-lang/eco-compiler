#pragma once

// The tests of eco/system's C++ services are too many for one source file, yet they share one binary,
// `eco-system-core-test`. This header is what ties the sources together.
//
// Besides EcoSystemCoreTest.cpp, which has `main` and tests of its own, each source is an *area*: a file
// `<Area>Test.cpp` that covers one part of eco/system and defines two functions.
//
//   * `run<Area>Tests()` runs the area's tests, which count their checks with `CoreCheck.hpp`. `main` calls it with
//     the runtime already set up, after the tests of EcoSystemCoreTest.cpp and before `testReactorQuiesce`, which
//     stops the socket event loop for good.
//   * `register<Area>Scenarios()` adds the area's child scenarios with `ChildScenario::add`. A child scenario is a
//     function that runs in a fresh process, for a test that needs services nobody has used yet, or that may crash.
//     `main` registers them all before it sets up the runtime, in the child as well as in the parent. By convention a
//     scenario is named "<area>/<what>".
//
// `kCoreAreas` lists the areas. A new one needs an entry there, a `CORE_DECLARE_AREA` line here, and its name in the
// list in system-kernel/CMakeLists.txt.
//
// Run with `--only <area>`, the binary runs one area without the tests of EcoSystemCoreTest.cpp, apart from the
// self-test of the child-scenario harness. `--list-scenarios` prints the scenario names, and `--child <name>` runs
// one scenario.

#include "../ChildScenario.hpp"
#include "CoreCheck.hpp"

#include <string>
#include <vector>

/// Sets up the Elm heap for the calling thread and creates the Scheduler, which makes that thread the eco thread, the
/// one that may use both.
///
/// In the parent process `main` has called it before any area runs. A child scenario starts without a runtime, so one
/// that needs it must call this itself, after setting any environment variable that the runtime is to read.
void initCoreRuntime();

/// The arguments `main` received, the program name included. `main` sets it before it registers or runs anything, in a
/// child process too, so a test can compare what the System kernel reports as the program's arguments with it.
extern std::vector<std::string> g_coreMainArgv;

/// Declares the two functions of the area `Area`, `run<Area>Tests` and `register<Area>Scenarios`. It is a macro
/// because it builds the names. It ends in a semicolon, so a use needs none.
#define CORE_DECLARE_AREA(Area)    \
    void run##Area##Tests();       \
    void register##Area##Scenarios();

CORE_DECLARE_AREA(WebSocket)
CORE_DECLARE_AREA(HeapReset)
CORE_DECLARE_AREA(Stream)
CORE_DECLARE_AREA(ChildProcess)
CORE_DECLARE_AREA(Signal)
CORE_DECLARE_AREA(HttpServer)
CORE_DECLARE_AREA(Terminal)
CORE_DECLARE_AREA(Tls)
CORE_DECLARE_AREA(Watch)
CORE_DECLARE_AREA(FileSystem)
CORE_DECLARE_AREA(CoreServices)
CORE_DECLARE_AREA(FdChannel)
CORE_DECLARE_AREA(Socket)
CORE_DECLARE_AREA(Zlib)
CORE_DECLARE_AREA(SystemArgs)

#undef CORE_DECLARE_AREA

/// One area as `main` sees it: its name and its two functions, neither of which is null.
struct CoreArea {
    const char* name;             ///< The argument that `--only` takes.
    void (*run)();
    void (*registerScenarios)();
};

/// Every area, in the order in which `main` registers their scenarios and runs their tests.
inline constexpr CoreArea kCoreAreas[] = {
    {"websocket", runWebSocketTests, registerWebSocketScenarios},
    {"heap-reset", runHeapResetTests, registerHeapResetScenarios},
    {"stream", runStreamTests, registerStreamScenarios},
    {"child-process", runChildProcessTests, registerChildProcessScenarios},
    {"signal", runSignalTests, registerSignalScenarios},
    {"http-server", runHttpServerTests, registerHttpServerScenarios},
    {"terminal", runTerminalTests, registerTerminalScenarios},
    {"tls", runTlsTests, registerTlsScenarios},
    {"watch", runWatchTests, registerWatchScenarios},
    {"filesystem", runFileSystemTests, registerFileSystemScenarios},
    {"core-services", runCoreServicesTests, registerCoreServicesScenarios},
    {"fd-channel", runFdChannelTests, registerFdChannelScenarios},
    {"socket", runSocketTests, registerSocketScenarios},
    {"zlib", runZlibTests, registerZlibScenarios},
    {"system-args", runSystemArgsTests, registerSystemArgsScenarios},
};
