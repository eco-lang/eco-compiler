//===- eco_entry.cpp - Entry point wrapper for AOT-compiled binaries ------===//
//
// A compiled Elm program is a library of functions with no C `main` of its own,
// so an executable needs this file: it supplies C `main`, the lookup of the
// executable's own stack map section, and the declarations of the program's
// symbols.
//
// The code generators rename the Elm module's `main` function to `eco_main`, so
// that the C `main` defined here can exist beside it. The start sequence itself
// is `eco::runProgram`'s (runtime/src/platform/ProgramStart.hpp): this `main`
// sets up the process, then has `runProgram` run the program on a new thread of
// `eco::kProgramStackSize` bytes, which becomes the process's one mutator. The
// process exits with the code the program recorded through `eco_set_exit_code`,
// not with what `eco_main` returns.
//
// Executables only: a shared-library build is started by its host through the
// embedding API in `eco/eco_embed.h` (runtime/include) instead, and does not link this file.
//
//===----------------------------------------------------------------------===//

#include "../allocator/StackMap.hpp"
#include "../allocator/RuntimeExports.h"
#include "../platform/ProgramStart.hpp"
#include "../platform/StackMapSection.hpp"

#include <cstdint>
#include <cstdio>

// Hands `Elm::globalStackMap()` the stack map section of this executable,
// which the collector needs to find roots in Elm frames.
//
// The section is found by `eco::platform::findStackMapSection`. It is borrowed
// in place (`parseInPlace`): it lies in the executable's image, which lives as
// long as the process, and nothing reads it until the first stack walk indexes
// it, so a program that never collects never reads it. Its addresses are
// already the ones the code runs at, so the load base is 0. A missing section,
// or one that fails to parse, is not reported except in `ECO_GC_DEBUG` builds;
// the map is then left as it was or emptied.
static void initStackMapFromSelf() {
    auto sec = eco::platform::findStackMapSection(/*addr=*/nullptr);

    if (sec.data && sec.size > 0) {
        bool ok = Elm::globalStackMap().parseInPlace(sec.data, sec.size, /*loadBase=*/0);
#if ECO_GC_DEBUG
        // `hasRecords()` indexes the section, so debug builds index it at startup.
        fprintf(stderr, "[init] stackmap: data=%p size=%zu parsed=%d hasRecords=%d\n",
                (void*)sec.data, sec.size, (int)ok,
                (int)Elm::globalStackMap().hasRecords());
#endif
        (void)ok;
    } else {
#if ECO_GC_DEBUG
        fprintf(stderr, "[init] stackmap: NOT FOUND (data=%p size=%zu)\n",
                (void*)sec.data, sec.size);
#endif
    }
}

extern "C" {

// Registers the program's module-level globals as GC roots. It is generated
// code, and a program with no globals and no type graph has none.
//
// Outside Windows the declaration is weak, so the address is null when no
// definition is linked. On Windows it is an ordinary declaration, which the
// link must resolve.
#if defined(_WIN32)
void __eco_init_globals();
#else
__attribute__((weak)) void __eco_init_globals();
#endif

// Runs the Elm program: the generated module's `main` function, renamed
// `eco_main` by the code generator.
//
// It returns the Elm `main` value as an `!eco.value` word, not an exit
// status. A program that exits through the kernel's process exit calls
// `exit` and never returns.
int64_t eco_main();

// Registers the program's effect managers with the scheduler.
void eco_register_all_effect_managers();

// Registers the Eco kernel's own GC roots.
void Eco_Kernel_register_all_gc_roots();

} // extern "C"

// Runs the Elm program through `eco::runProgram` and returns its exit code.
//
// Process setup comes first, before the program's thread starts: unbuffered
// stdio, SIGPIPE ignored, this thread recorded as the main thread, and the GC
// statistics handlers. The program then runs on a new thread with a stack of
// `eco::kProgramStackSize`, or on this thread if that thread cannot be
// created. On Windows the process is ended with `TerminateProcess` instead of
// by returning.
int main(int, char **) {
    eco::initProgramProcess();
    eco::installExitStatistics();

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
    hooks.installStackMap = [](void *) {
        initStackMapFromSelf();
        return true;
    };
    hooks.initGlobals = __eco_init_globals;  // null when no definition is linked (weak, POSIX)
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.callMain = [](void *, int64_t *v) {
        *v = eco_main();
        return true;
    };
    // newThread and honourExitMajorGc keep their defaults (true).

    const eco::ProgramResult r = eco::runProgram(hooks);
#if defined(_WIN32)
    // Windows ends the process here rather than by returning. The scheduler's
    // service threads are detached and never told to stop. Returning would run
    // `exit`, whose `ExitProcess` kills those threads, possibly while one holds
    // a lock, and then runs DLL detach and static destructors that may need the
    // same lock, so the process can hang. `TerminateProcess` runs neither. It
    // also skips the `atexit` handlers, so no statistics are printed here.
    // `eco_terminate_process` flushes the streams first and never returns.
    eco_terminate_process(r.exitCode);
#endif
    return r.exitCode;
}
