// How the embedding API starts a program on its own thread and stops it again.
//
// The eco thread runs the program through the runtime's one start sequence, `eco::runProgram`
// (platform/ProgramStart.hpp), as `main()` in `codegen/eco_entry.cpp` does for a standalone program, without
// the parts that belong to a process rather than a program: no process setup, no signal handlers and no
// statistics printed at exit, since those are the host's. The eco thread is the program's 64 MiB thread
// (`eco::kProgramStackSize`), made here because the host joins it later; deeply recursive Elm code, such as a
// JSON decoder, overflows a typical default thread stack. Three things differ because the program is a guest in someone else's
// process.
//
// First, the collector finds stack roots through the stack map section of the compiled code, and that code
// may be in a shared object rather than the executable. So the section is looked up in whichever loaded
// module contains `eco_main`.
//
// Second, the runtime's singletons must be constructed on the eco thread. `PlatformRuntime` and `Scheduler`
// register their GC roots, from their constructors, with the root set of the thread that constructs them,
// and only the eco thread's root set is scanned when it collects. So the host-thread functions here record
// the flags and the idle hook in `EmbedState` for the eco thread to apply, and `eco_app_stop`, the one that
// uses `Scheduler`, returns before start and relies on the header's rule that it is not called while
// `eco_app_start` is in progress.
//
// Third, an embedded program must not finish just because it has nothing to do while it waits for the host.
// The eco thread takes a Host hold on the scheduler before it runs the program, and `eco_app_stop` releases
// it. `eco_app_start` waits on a handshake that the program's ready hook posts, or the thread posts as it
// finishes, whichever comes first.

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

// The Host hold that keeps the event loop from returning while the program waits for the host, or
// `kNoHold` when none is held. The eco thread stores it before running the program; `eco_app_stop` takes it,
// on whatever thread calls it, and releases it.
static std::atomic<Elm::Platform::HoldToken> g_lifetime{Elm::Platform::kNoHold};

// What lowering bakes into every program (EcoToLLVM createProgramInfo, plans/native-port-values.md "Flags",
// CGEN_101): its type information and its host flags type, known before the eco thread exists, so that a host
// can build and check flags before it starts the program. This file is linked only with AOT programs, as its
// reference to `eco_main` shows. Two layouts:
//
//   version 1 (a program lowered from an `eco.type_table`): { &__eco_type_graph or null, flags type id, 0 }
//   version 2 (a program lowered from `eco.type_desc` ops, CGEN_110):
//             { u32 2, u32 root count, &__eco_type_roots, flags descriptor or null }
//
// Version 1 begins with a pointer that is null or 8-aligned, so its first 32-bit word (little-endian, the only
// byte order eco targets) is never 2: that word tells the two apart.
struct EcoProgramInfoV1 {
    const Elm::EcoTypeGraph* graph;
    uint32_t flags_type;
    uint32_t reserved;
};
struct EcoProgramInfoV2 {
    uint32_t version;  // 2
    uint32_t root_count;
    const void* const* roots;
    const Elm::EcoTypeDesc* flags_desc;
};
extern "C" const EcoProgramInfoV1 __eco_program_info;

static bool programInfoIsV2() {
    uint32_t first;
    std::memcpy(&first, &__eco_program_info, sizeof first);
    return first == 2;
}
static const EcoProgramInfoV2& programInfoV2() {
    return *reinterpret_cast<const EcoProgramInfoV2*>(&__eco_program_info);
}

// Makes the program's type graph the registered one, so the type and builder functions work before start. Run at
// load time; `__eco_init_globals` registers the same graph again later, which changes nothing (version 2:
// `eco_register_type_descs` is idempotent per roots array, HEAP_107).
static bool ensureGraph() {
    if (programInfoIsV2()) {
        const EcoProgramInfoV2& info = programInfoV2();
        if (info.roots && info.root_count > 0) eco_register_type_descs(info.roots, info.root_count);
    } else if (__eco_program_info.graph && Elm::tg::graph() == nullptr) {
        Elm::tg::setGraph(__eco_program_info.graph);
    }
    return true;
}

// The program's type graph: version 1's static one, or the one registered from version 2's descriptors.
static const Elm::EcoTypeGraph* programGraph() {
    if (!programInfoIsV2()) return __eco_program_info.graph;
    ensureGraph();
    return Elm::tg::graph();
}

// The program's host flags type id, or ECO_TYPE_NONE: version 1's constant, or the runtime id of version 2's flags
// descriptor, written when the descriptors were registered.
static uint32_t programFlagsType() {
    if (!programInfoIsV2()) return __eco_program_info.flags_type;
    ensureGraph();
    const Elm::EcoTypeDesc* d = programInfoV2().flags_desc;
    return d ? d->runtime_id : ECO_TYPE_NONE;
}
[[maybe_unused]] static const bool g_graphAtLoad = ensureGraph();

extern "C" {
// Initializes the program's global values. Generated with the program only when it needs it, so it is
// declared weak and is null when absent.
__attribute__((weak)) void __eco_init_globals();
// Runs the compiled program's `main` and returns the Elm value it produces, not an exit status.
int64_t eco_main();
// Registers every effect manager linked into the program with `PlatformRuntime`.
void eco_register_all_effect_managers();
// Registers the GC roots kept by the Eco kernel libraries.
void Eco_Kernel_register_all_gc_roots();
}  // extern "C"

namespace {

// Hands the global stack map the stack map section of the loaded module, executable or shared object, whose
// image contains `addr`. If that section is not found, prints a warning to `stderr` and parses nothing, and the
// collector will then find no stack roots in that code.
//
// The section is borrowed in place (`parseInPlace`) and indexed on the first stack walk, so the module must stay
// loaded while the program runs. It does: `eco_main` is in that module, so a host that unloaded it under the eco
// thread would fail anyway, and Node never unloads an addon.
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

/**
 * The state of the one embedded program a process may run, shared by the host-thread functions and the eco
 * thread.
 *
 * `started` and `stopped` each change once, from false to true, and are never reset. `exitCode` is meaningful
 * once the eco thread has finished. `argc`, `argv` and the flags are written by `eco_app_start` before it
 * creates the thread. The idle hook must be set before `eco_app_start` and not changed after, since the eco
 * thread reads it on every activity change.
 */
struct EmbedState {
    std::atomic<bool> started{false};
#if defined(_WIN32)
    HANDLE thread = nullptr;
    DWORD threadId = 0;
#else
    pthread_t thread{};
#endif
    // Whether `thread` names a thread that has been created and not yet waited for.
    std::atomic<bool> threadValid{false};
    std::atomic<int> exitCode{0};
    std::atomic<bool> stopped{false};

    // The start handshake. `ready` is set, under `readyMutex`, by the program's ready hook or as the eco
    // thread finishes, whichever comes first.
    std::mutex readyMutex;
    std::condition_variable readyCV;
    bool ready = false;

    // Serializes `eco_app_join`: waiting for the same thread from two callers at once is undefined behaviour.
    std::mutex joinMutex;

    int argc = 0;
    char** argv = nullptr;

    // The flags the host gave, one reference, or null for none.
    Elm::snapshot::Snapshot* flags = nullptr;

    // The hook set by `eco_set_idle_hook`, or null for none.
    void (*idleHook)(int busy, void* user) = nullptr;
    void* idleHookUser = nullptr;
};

// Returns the process's one `EmbedState`, constructed on first use.
EmbedState& state() {
    static EmbedState s;
    return s;
}

// Passes the scheduler's report of whether the program is busy on to the host's idle hook, as 1 or 0. It is
// installed as the `Scheduler::ActivityHook` only when the host set an idle hook before start.
void schedActivityTrampoline(bool busy, void* /*user*/) {
    auto& s = state();
    if (s.idleHook)
        s.idleHook(busy ? 1 : 0, s.idleHookUser);
}

// Completes the start handshake, releasing an `eco_app_start` waiting for it. Later calls change nothing.
void postReady() {
    auto& s = state();
    {
        std::lock_guard<std::mutex> lk(s.readyMutex);
        s.ready = true;
    }
    s.readyCV.notify_all();
}

// Completes the start handshake; the program's `PlatformRuntime::ReadyHook`.
void readyHookTrampoline(void* /*user*/) { postReady(); }

// Stops the program and waits for the eco thread to finish, when the process exits while it may still be
// running, for example because the host called `exit` without calling `eco_app_stop`. Does not wait when
// called on the eco thread itself.
//
// The eco thread registers it with `atexit` before it first uses the runtime's lazily constructed statics.
// Exit handlers and static destructors run in the reverse order of registration and construction, so this
// runs before the destructors of statics constructed earlier, and the thread is not left running on memory
// they free. Statics constructed later are destroyed before it runs; `Scheduler`, `PlatformRuntime` and
// `PortRuntime` are allocated with `new` and never destroyed, so they are never torn down under it.
void atexitStopEcoThread() {
    eco_app_stop();
    // `exit` may have been called from the eco thread, by the program itself, and a thread cannot wait for
    // itself.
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

// Applies, on the eco thread, what the host recorded before start: the program's ready hook and pending flags,
// embed mode, the Host hold and the activity hook. Runs as `runProgram`'s `beforeMain`, last before `eco_main`.
void startEmbeddedPlatform() {
    auto& s = state();

    // The first uses of PlatformRuntime and Scheduler, so they are constructed on this thread.
    auto& platform = Elm::Platform::PlatformRuntime::instance();
    platform.setReadyHook(readyHookTrampoline, nullptr);
    platform.setPendingFlags(s.flags);

    // Taken before eco_main, so the event loop cannot find itself without work and return before the host
    // has had a chance to send anything.
    auto& sched = Elm::Platform::Scheduler::instance();
    sched.setEmbedMode(true);
    g_lifetime.store(sched.acquireHold(Elm::Platform::HoldKind::Host, "eco_embed"));
    if (s.idleHook)
        sched.setActivityHook(schedActivityTrampoline, nullptr);
}

// Runs the program on the eco thread through `eco::runProgram`: the runtime is started for this thread, what the
// host recorded before start is applied just before `main` (`startEmbeddedPlatform`), `eco_main` runs, and the exit
// code is recorded. Completes the start handshake as it finishes, in case the ready hook never did.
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
    // The value eco_main returns is the program's `main`, not an exit status. The exit code is whatever the
    // program recorded with eco_set_exit_code, as in eco_entry.cpp.
    hooks.callMain = [](void*, int64_t* v) {
        *v = eco_main();
        return true;
    };
    hooks.newThread = false;          // this is already the program's 64 MiB thread
    hooks.honourExitMajorGc = false;  // as before
    const eco::ProgramResult r = eco::runProgram(hooks);

    s.exitCode.store(r.exitCode);

    // For a program that is not a worker, or a worker that returned before its ready hook, this is what
    // releases eco_app_start.
    postReady();
    return nullptr;
}

}  // namespace

// Returns why `given` (null for none) cannot be the program's flags, or an empty string if it can: the table of
// plans/native-port-values.md, "Flags".
static std::string checkFlags(const Elm::snapshot::Snapshot* given) {
    const uint32_t t = programFlagsType();
    if (t == ECO_TYPE_NONE) return {};   // no host flags: anything is ignored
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

extern "C" {

int eco_app_start(int argc, char** argv, const eco_owned_value* flags) {
    auto& s = state();

    if (s.started.load()) return ECO_APP_ERR_ALREADY_STARTED;
    // Checked before anything starts, so that a host can call again with other flags (PORT_007).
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

    // Recorded, not applied: applying them here would construct PlatformRuntime on the host thread.
    if (given) {
        Elm::snapshot::ref(given);
        s.flags = given;
    }

#if defined(_WIN32)
    struct WinAdapter {
        // Runs `ecoEmbedThread` with the signature `_beginthreadex` expects.
        static unsigned __stdcall run(void* a) {
            ecoEmbedThread(a);
            return 0;
        }
    };
    // _beginthreadex writes the thread id as an `unsigned`, which is the same width as DWORD on Windows.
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
        // Returning here also keeps the Scheduler from being constructed on this thread.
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
    // Returning before the start also keeps the Scheduler from being constructed on this thread.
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
    // Recorded, not applied: applying it here would construct the Scheduler on the host thread.
    auto& s = state();
    s.idleHook = cb;
    s.idleHookUser = user;
}

// ---- Ports -----------------------------------------------------------------
//
// The port functions' strong copies (PortRuntime.cpp defines the weak ones; eco_port_api.inc says why both exist).
// Left out on Windows, where the PortRuntime.cpp copies are not weak and two definitions would clash.
#if !defined(_WIN32)

uint32_t eco_flags_type(void) { return programFlagsType(); }

#endif  // !defined(_WIN32)

}  // extern "C"

#if !defined(_WIN32)
#define ECO_API_LINKAGE
#include "../platform/eco_port_api.inc"
#undef ECO_API_LINKAGE
#endif

// The value API's strong copies (EcoValue.cpp defines the weak ones; eco_value_api.inc says why both exist).
#if !defined(_WIN32)
#define ECO_API_LINKAGE
#include "eco_value_api.inc"
#undef ECO_API_LINKAGE
#endif
