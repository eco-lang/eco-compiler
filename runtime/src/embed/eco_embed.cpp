// An application that embeds an Elm program, the host, starts the program and stops it from threads of its own, but the
// runtime's `Scheduler` and `PlatformRuntime` singletons must be created on the one thread that runs Elm code, the eco
// thread. This file joins the two. It implements the functions of `eco/eco_embed.h` that start, stop and wait for the
// program, and makes the eco thread.
//
// The eco thread runs the program through `eco::runProgram`, as the `main` of a native executable does. The host owns
// the process, so nothing here calls `eco::initProgramProcess` or `eco::installExitStatistics`: the host's stdio
// buffering, SIGPIPE action and signal handlers are not changed by them, and no statistics are printed at exit. The
// thread is made here, and not by `runProgram`, because the host joins it later. It gets the stack size
// `eco::kProgramStackSize`.
//
// Three things follow from the program being a guest in another program's process.
//
// First, the collector finds the heap pointers in the stack frames of compiled code through the stack map section that
// the compiler wrote with the code, and that code may be in a shared object and not in the executable. So the section
// is looked up in the loaded module that contains `eco_main`.
//
// Second, `PlatformRuntime` and `Scheduler` register their GC roots, from their constructors, with the root set of the
// thread that constructs them, and they must be in the eco thread's, whose heap the program uses. So the flags, and an
// idle hook set before the start, are recorded in `EmbedState`, and the eco thread applies them. `eco_app_stop` and
// `eco_app_is_busy` do use `Scheduler`, on whatever thread calls them. They return early if no start has been made, and
// rely on the header's rule that no other thread calls them while `eco_app_start` is in progress.
//
// Third, an embedded program must not finish just because it has nothing to do while it waits for the host. The eco
// thread takes a Host hold on the scheduler, a token that keeps the event loop running, before it runs the program,
// and `eco_app_stop` releases it. `eco_app_start` waits on a handshake that is completed by the program's ready hook,
// or by the thread as it finishes, whichever comes first.
//
// Flags are checked before any of this, on the host's thread. The compiler writes the program's types and the type of
// its flags into the constant `__eco_program_info`, and the types are registered when this code is loaded, so a host
// can look at types and build values before the start.

#include <eco/eco_embed.h>

#include "../allocator/Allocator.hpp"
#include "../allocator/RuntimeExports.h"
#include "../allocator/StackMap.hpp"
#include "../platform/PlatformRuntime.hpp"
#include "../platform/PortRuntime.hpp"
#include "../platform/ProgramStart.hpp"
#include "../platform/Scheduler.hpp"
#include "../allocator/SnapshotSpace.hpp"
#include "../allocator/TypeDesc.hpp"
#include "../allocator/TypeGraph.hpp"
#include "EcoValue.hpp"

// The C constants of eco/eco_embed.h and the runtime's enums are one set of numbers.
static_assert(ECO_PORT_UNREGISTERED == Elm::Platform::kPortUnregistered && ECO_PORT_IN == Elm::Platform::kPortIn &&
              ECO_PORT_OUT == Elm::Platform::kPortOut);
static_assert(ECO_EMIT_QUEUED == Elm::Platform::kEmitQueued && ECO_EMIT_NOT_A_PORT == Elm::Platform::kEmitNotAPort &&
              ECO_EMIT_CANCELLED == Elm::Platform::kEmitCancelled && ECO_EMIT_OVERRUN == Elm::Platform::kEmitOverrun &&
              ECO_EMIT_NESTED == Elm::Platform::kEmitNested && ECO_EMIT_NO_MEMORY == Elm::Platform::kEmitNoMemory);
static_assert(ECO_FILL_CANCEL == Elm::Platform::kFillCancel);

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>   // _beginthreadex
#else
#include <pthread.h>
#endif
#include <vector>

#include "../platform/StackMapSection.hpp"

/// The Host hold that keeps the event loop from returning while the program waits for the host, or `kNoHold` when none
/// is held. The eco thread stores it before it runs `eco_main`. `eco_app_stop` takes it, on whatever thread calls it,
/// and releases it.
static std::atomic<Elm::Platform::HoldToken> g_lifetime{Elm::Platform::kNoHold};

// `__eco_program_info` is a constant that the compiler writes into every program with a `main`. It gives the program's
// types and the type of the flags the program takes from its host, so that both are known before the eco thread exists.
// The reference to it, like the one to `eco_main`, means that this file links only with a compiled program.
//
// It has one of two layouts, which the compiler and the two structs below agree on by hand:
//
// - Version 1, `EcoProgramInfoV1`, is for a program whose types were compiled into one table, `__eco_type_graph`.
// - Version 2, `EcoProgramInfoV2`, is for a program that has a descriptor for each type, from which the runtime builds
//   the table and gives each type its id.
//
// The first 32-bit word tells them apart. It is 2 in version 2. Version 1 begins with a pointer that is null or
// 8-aligned, so on a little-endian target, which is assumed here, its first word is never 2.

/// The version 1 layout of `__eco_program_info`.
struct EcoProgramInfoV1 {
    const Elm::EcoTypeGraph* graph;  ///< A constant of the program's image, or null if the program has no table.
    uint32_t flags_type;             ///< The type id of the host flags, or `ECO_TYPE_NONE`.
    uint32_t reserved;               ///< Written as 0.
};
/// The version 2 layout of `__eco_program_info`. Its pointers are to globals of the program's image.
struct EcoProgramInfoV2 {
    uint32_t version;  ///< Always 2.
    uint32_t root_count;
    const void* const* roots;            ///< `root_count` pointers to `Elm::EcoTypeDesc`, for `registerTypeDescs`.
    const Elm::EcoTypeDesc* flags_desc;  ///< The type of the host flags, or null if the program takes none.
};
/// What the compiler recorded about the program, declared in its version 1 layout. Read a version 2 one through
/// `programInfoV2`.
extern "C" const EcoProgramInfoV1 __eco_program_info;

/// Returns whether the first 32-bit word of `__eco_program_info` is 2, the mark of the version 2 layout.
static bool programInfoIsV2() {
    uint32_t first;
    std::memcpy(&first, &__eco_program_info, sizeof first);
    return first == 2;
}
/// Returns `__eco_program_info` in its version 2 layout, which it must have. The reference is valid while the program's
/// module stays loaded.
static const EcoProgramInfoV2& programInfoV2() {
    return *reinterpret_cast<const EcoProgramInfoV2*>(&__eco_program_info);
}

/// Registers the program's types with the runtime, so that the type and builder functions work before the start. Always
/// returns true, so that a static variable can be initialized with it.
///
/// Version 1 registers its table only if no type graph is registered yet. Version 2 registers its descriptors at each
/// call. The program's `__eco_init_globals` registers the same types again as the program starts. A repeated
/// registration keeps the first graph and writes no type ids, on the conditions `Elm::tg::registerTypeDescs` gives.
/// They hold here unless something changes the array of roots or resets a descriptor's id.
static bool ensureGraph() {
    if (programInfoIsV2()) {
        const EcoProgramInfoV2& info = programInfoV2();
        if (info.roots && info.root_count > 0) eco_register_type_descs(info.roots, info.root_count);
    } else if (__eco_program_info.graph && Elm::tg::graph() == nullptr) {
        Elm::tg::setGraph(__eco_program_info.graph);
    }
    return true;
}

/// Returns the program's type graph, or null if there is none: the table itself in version 1, and in version 2 the
/// graph registered with the runtime, after registering the program's own again. The graph of a version 1 program is
/// part of the program's image. One built from descriptors is never freed.
static const Elm::EcoTypeGraph* programGraph() {
    if (!programInfoIsV2()) return __eco_program_info.graph;
    ensureGraph();
    return Elm::tg::graph();
}

/// Returns the type id of the flags the program takes from its host, or `ECO_TYPE_NONE` if it takes none. In version 2
/// this is the id that registration wrote into the flags descriptor, so the types are registered first.
static uint32_t programFlagsType() {
    if (!programInfoIsV2()) return __eco_program_info.flags_type;
    ensureGraph();
    const Elm::EcoTypeDesc* d = programInfoV2().flags_desc;
    return d ? d->runtime_id : ECO_TYPE_NONE;
}
/// The result of a call of `ensureGraph`, always true and never read. Initializing it registers the program's types
/// when this code is loaded.
[[maybe_unused]] static const bool g_graphAtLoad = ensureGraph();

extern "C" {
/// Registers the program's module-level globals as GC roots, apart from the slots that cache top-level constants and
/// string literals, and its types with the runtime.
///
/// It is generated with the program, and a program that has nothing to register has none. The declaration is weak, so
/// where the linker accepts a weak symbol that nothing defines, the function's address is then null.
__attribute__((weak)) void __eco_init_globals();
/// Runs the compiled program's `main` and returns the Elm value it produces, which is not an exit status.
int64_t eco_main();
// Defined by the Elm kernel, which holds the contract in `KernelExports.h`.
void eco_register_all_effect_managers();
// Defined by the Eco kernel, which holds the contract in its own `KernelExports.h`.
void Eco_Kernel_register_all_gc_roots();
}  // extern "C"

namespace {

/// Makes the stack map section of the loaded module whose image contains `addr`, an executable or a shared object, the
/// content of `Elm::globalStackMap()`.
///
/// If the section is not found, prints a warning to `stderr` and leaves the map as it was. The collector then finds no
/// stack roots in that module's code, and the program runs all the same. If the map refuses the section, which it does
/// when the first header is not of version 3, nothing is reported and the map is left empty.
///
/// The map borrows the section and reads it when it first needs it, so the module must stay loaded for as long as the
/// map is used. For the module that contains `eco_main` that is no new demand on the host, because the eco thread runs
/// code of that module.
void initStackMapForModuleContaining(void* addr) {
    auto sec = eco::platform::findStackMapSection(addr);

    if (sec.data && sec.size > 0) {
        // The loader has relocated the section, so its addresses are already absolute.
        (void)Elm::globalStackMap().parseInPlace(sec.data, sec.size, /*loadBase=*/0);
    } else {
        std::fprintf(stderr,
                     "eco embed: warning: .llvm_stackmaps not found for the "
                     "module containing eco_main; GC stack roots will be "
                     "missing\n");
    }
}

/// The state of the one embedded program a process may run, shared by the host-thread functions and the eco thread.
///
/// `started` and `stopped` each change at most once, from false to true. `argc`, `argv` and `flags` are written by
/// `eco_app_start` before it creates the thread. The idle hook has no lock: it must be set before `eco_app_start` and
/// not changed after, because the eco thread reads it as it starts the program and, if it was set then, at every change
/// between busy and idle.
struct EmbedState {
    std::atomic<bool> started{false};  ///< Whether a start was made. A start refused for its flags does not count.
#if defined(_WIN32)
    HANDLE thread = nullptr;
    DWORD threadId = 0;
#else
    pthread_t thread{};
#endif
    /// Whether `thread` names a thread that has been created and not yet waited for. It is set after `thread`, and
    /// after `threadId` on Windows, which must not be read before.
    std::atomic<bool> threadValid{false};
    std::atomic<int> exitCode{0};  ///< The program's exit code once the eco thread has finished, and 0 before.
    /// Whether `eco_app_stop` was called with `started` set. The program may still run.
    std::atomic<bool> stopped{false};

    // The start handshake. `ready` is read and written under `readyMutex`. It is set by the program's ready hook or as
    // the eco thread finishes, whichever comes first, and never cleared.
    std::mutex readyMutex;
    std::condition_variable readyCV;
    bool ready = false;

    /// Held for the whole of `eco_app_join`, because waiting for one thread from two callers at once is undefined
    /// behaviour.
    std::mutex joinMutex;

    // The host's command line. It is recorded and not read. `argv` is the host's memory and may be null.
    int argc = 0;
    char** argv = nullptr;

    /// The flags the host gave, or null for none. It holds one reference, which is never dropped.
    Elm::snapshot::Snapshot* flags = nullptr;

    /// The hook set by `eco_set_idle_hook`, or null for none.
    void (*idleHook)(int busy, void* user) = nullptr;
    void* idleHookUser = nullptr;  ///< Passed to `idleHook`. It is the host's and may be null.
};

/// Returns the process's one `EmbedState`, constructed on first use. It is valid until the process's static objects are
/// destroyed. That is after `atexitStopEcoThread` has run, because it is constructed, by `eco_app_start` at the latest,
/// before the eco thread registers that handler.
EmbedState& state() {
    static EmbedState s;
    return s;
}

/// Passes the scheduler's report of whether the program is busy on to the host's idle hook, as 1 or 0.
///
/// This is the program's `Scheduler::ActivityHook`, installed only if the host set an idle hook before the start. It
/// runs on the eco thread, possibly with the scheduler's lock held.
void schedActivityTrampoline(bool busy, void* /*user*/) {
    auto& s = state();
    if (s.idleHook)
        s.idleHook(busy ? 1 : 0, s.idleHookUser);
}

/// Completes the start handshake, releasing an `eco_app_start` waiting for it. Later calls change nothing.
void postReady() {
    auto& s = state();
    {
        std::lock_guard<std::mutex> lk(s.readyMutex);
        s.ready = true;
    }
    s.readyCV.notify_all();
}

/// Completes the start handshake. This is the program's `PlatformRuntime::ReadyHook`.
void readyHookTrampoline(void* /*user*/) { postReady(); }

/// Stops the program and waits for the eco thread to finish, when the process exits while the program may still be
/// running, for example because the host called `exit` without calling `eco_app_stop`. Does not wait when called on the
/// eco thread itself. This is an `atexit` handler, so it does not run if the process ends without calling its exit
/// handlers.
///
/// The eco thread registers it before it starts the runtime. Exit handlers and static destructors run in the reverse
/// order of registration and construction, so this runs before the destructors of statics constructed earlier, and the
/// thread is not left running on memory they free. Statics constructed later are destroyed before it runs, while the
/// eco thread may still be using them. `Scheduler`, `PlatformRuntime` and `PortRuntime` are not among them: they are
/// allocated with `new` and never destroyed.
void atexitStopEcoThread() {
    eco_app_stop();
    // The program itself may have called `exit`, and a thread cannot wait for itself.
    auto& s = state();
    if (s.threadValid.load()) {
#if defined(_WIN32)
        if (GetCurrentThreadId() == s.threadId) return;
#else
        if (pthread_equal(pthread_self(), s.thread)) return;
#endif
    }
    eco_app_join();
}

/// Applies what the host recorded before the start, the flags and the idle hook, and sets the runtime up for an
/// embedded program: the ready hook, embed mode and the Host hold.
///
/// This is `runProgram`'s `beforeMain`, so it runs on the eco thread, last before `eco_main`.
void startEmbeddedPlatform() {
    auto& s = state();

    // If nothing has used `PlatformRuntime` and `Scheduler` yet, they are constructed here, on the eco thread.
    auto& platform = Elm::Platform::PlatformRuntime::instance();
    platform.setReadyHook(readyHookTrampoline, nullptr);
    platform.setPendingFlags(s.flags);

    // The hold is taken before `eco_main`, so that the event loop cannot find itself without work and return before the
    // host has had a chance to send anything.
    auto& sched = Elm::Platform::Scheduler::instance();
    sched.setEmbedMode(true);
    g_lifetime.store(sched.acquireHold(Elm::Platform::HoldKind::Host, "eco_embed"));
    if (s.idleHook)
        sched.setActivityHook(schedActivityTrampoline, nullptr);
}

/// Runs the program through `eco::runProgram`, records its exit code, and completes the start handshake in case the
/// ready hook never did. This is the entry function of the eco thread. It returns null.
void* ecoEmbedThread(void* /*arg*/) {
    auto& s = state();

    std::atexit(atexitStopEcoThread);

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
    hooks.installStackMap = [](void*) {
        initStackMapForModuleContaining(reinterpret_cast<void*>(&eco_main));
        return true;
    };
    hooks.initGlobals = __eco_init_globals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.beforeMain = [](void*) {
        startEmbeddedPlatform();
        return true;
    };
    // What `eco_main` returns is not an exit status. The exit code is the one the program recorded with
    // `eco_set_exit_code`.
    hooks.callMain = [](void*, int64_t* v) {
        *v = eco_main();
        return true;
    };
    hooks.newThread = false;          // This thread already has the large stack.
    hooks.honourExitMajorGc = false;  // It serves the exit statistics, which are not printed here.
    const eco::ProgramResult r = eco::runProgram(hooks);

    s.exitCode.store(r.exitCode);

    // This is what releases `eco_app_start` for a program that is not a worker, and for a worker that returned before
    // its ready hook.
    postReady();
    return nullptr;
}

}  // namespace

/// Returns why `given`, or no flags if it is null, cannot be the program's flags, or an empty string if it can.
///
/// Anything is accepted, and later ignored, if the program takes no host flags or its flags type is `()`. Otherwise
/// `given` must be of exactly the flags type, in the program's own type graph. No flags are accepted only where the
/// type is a Maybe or a `Json.Value`, for which the program then gets `Nothing` or JSON null. This needs no eco thread.
static std::string checkFlags(const Elm::snapshot::Snapshot* given) {
    const uint32_t t = programFlagsType();
    if (t == ECO_TYPE_NONE) return {};
    const int kind = Elm::embedapi::typeKind(t);
    if (kind == ECO_UNIT) return {};
    if (given == nullptr) {
        if (kind == ECO_MAYBE || kind == ECO_JSON) return {};
        return "Expecting " + Elm::embedapi::typePrint(t) + ", but no flags were given";
    }
    if (given->graph != programGraph() || given->root.type != t)
        return "Expecting " + Elm::embedapi::typePrint(t) + ", not " + Elm::embedapi::typePrint(given->root.type);
    return {};
}

// ---- C ABI ----
//
// `eco/eco_embed.h` holds the contracts of these functions.

extern "C" {

int eco_app_start(int argc, char** argv, const eco_owned_value* flags) {
    auto& s = state();

    if (s.started.load()) return ECO_APP_ERR_ALREADY_STARTED;
    // The flags are checked before `started` is set, so that after a refusal the host can call again with others.
    ensureGraph();
    auto* given = reinterpret_cast<Elm::snapshot::Snapshot*>(const_cast<eco_owned_value*>(flags));
    if (std::string why = checkFlags(given); !why.empty()) {
        Elm::Platform::PortRuntime::lastError() =
            "Problem with the flags given to your Elm program on initialization.\n\n" + why;
        return ECO_APP_ERR_BAD_FLAGS;
    }

    bool expected = false;
    if (!s.started.compare_exchange_strong(expected, true)) {
        return ECO_APP_ERR_ALREADY_STARTED;
    }

    s.argc = argc;
    s.argv = argv;

    // The flags are only recorded. Applying them here would construct `PlatformRuntime` on the host's thread.
    if (given) {
        Elm::snapshot::ref(given);
        s.flags = given;
    }

#if defined(_WIN32)
    struct WinAdapter {
        /// Runs `ecoEmbedThread` with the signature `_beginthreadex` expects.
        static unsigned __stdcall run(void* a) {
            ecoEmbedThread(a);
            return 0;
        }
    };
    // `_beginthreadex` writes the thread id as an `unsigned`, which is as wide as a DWORD on Windows.
    unsigned tmpId = 0;
    uintptr_t h = ::_beginthreadex(nullptr, static_cast<unsigned>(eco::kProgramStackSize),
                                   &WinAdapter::run, nullptr, 0, &tmpId);
    s.threadId = tmpId;
    if (h == 0) {
        return ECO_APP_ERR_THREAD;
    }
    s.thread = reinterpret_cast<HANDLE>(h);
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, eco::kProgramStackSize);
    int rc = pthread_create(&s.thread, &attr, ecoEmbedThread, nullptr);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        return ECO_APP_ERR_THREAD;
    }
#endif
    s.threadValid.store(true);

    {
        std::unique_lock<std::mutex> lk(s.readyMutex);
        s.readyCV.wait(lk, [&s] { return s.ready; });
    }
    return 0;
}

void eco_app_stop(void) {
    auto& s = state();
    if (!s.started.load()) {
        // Returning here also keeps `Scheduler` from being constructed on this thread.
        return;
    }
    bool expected = false;
    if (!s.stopped.compare_exchange_strong(expected, true)) {
        return;
    }
    auto& sched = Elm::Platform::Scheduler::instance();
    sched.requestStop();
    // Releasing the hold also wakes the event loop.
    if (Elm::Platform::HoldToken t = g_lifetime.exchange(Elm::Platform::kNoHold))
        sched.releaseHold(t);
}

int eco_app_is_busy(void) {
    // Returning here also keeps `Scheduler` from being constructed on this thread.
    if (!state().started.load()) return 0;
    return Elm::Platform::Scheduler::instance().hasBusyHolds() ? 1 : 0;
}

int eco_app_join(void) {
    auto& s = state();
    std::lock_guard<std::mutex> lk(s.joinMutex);
    if (!s.threadValid.load()) {
        return s.started.load() ? s.exitCode.load() : -1;
    }
#if defined(_WIN32)
    ::WaitForSingleObject(s.thread, INFINITE);
    ::CloseHandle(s.thread);
    s.thread = nullptr;
#else
    pthread_join(s.thread, nullptr);
#endif
    s.threadValid.store(false);
    return s.exitCode.load();
}

void eco_set_idle_hook(void (*cb)(int busy, void* user), void* user) {
    // The hook is only recorded. Applying it here would construct `Scheduler` on the host's thread.
    auto& s = state();
    s.idleHook = cb;
    s.idleHookUser = user;
}

// ---- Ports and values ----
//
// The port and value functions of `eco/eco_embed.h`, apart from `eco_flags_type`, are written once, in
// `eco_port_api.inc` and `eco_value_api.inc`, and compiled twice. The runtime library has weak copies, in
// `PortRuntime.cpp` and `EcoValue.cpp`, for programs linked without this file. The copies here are strong. They exist
// because the link of a shared library can hide the symbols of the runtime library and still export those of the
// library this file is in.
//
// They are left out on Windows, where the runtime library's copies are not weak and two definitions would clash.
#if !defined(_WIN32)

// The answer comes from `__eco_program_info`, so it is known before the start. The runtime library's copy knows it only
// once the program has registered the type.
uint32_t eco_flags_type(void) { return programFlagsType(); }

#endif  // !defined(_WIN32)

}  // extern "C"

#if !defined(_WIN32)
/// The specifier of the functions that `eco_port_api.inc` defines: none, which makes them strong.
#define ECO_API_LINKAGE
#include "../platform/eco_port_api.inc"
#undef ECO_API_LINKAGE
#endif

#if !defined(_WIN32)
/// The specifier of the functions that `eco_value_api.inc` defines: none, which makes them strong.
#define ECO_API_LINKAGE
#include "eco_value_api.inc"
#undef ECO_API_LINKAGE
#endif
