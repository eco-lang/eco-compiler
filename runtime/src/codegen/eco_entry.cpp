//===- eco_entry.cpp - Entry point wrapper for AOT-compiled binaries ------===//
//
// The C `main` of a native executable compiled from Elm.
//
// Compiled Elm code has no C `main` of its own. This file is linked with the program to supply it. In an executable the
// program's own function `main` is named `eco_main`, so that the two do not clash.
//
// The steps of a program's start, and their order, belong to `eco::runProgram`. This file prepares the process and
// then gives `runProgram` what is particular to an executable: its stack maps, which are in its own image, and
// functions that are linked into it. Those are the program's `__eco_init_globals` and `eco_main`, and the kernels'
// registration functions.
//
// The process ends with the code the program recorded with `eco_set_exit_code`, not with what `eco_main` returns.
//
// A program built as a library does not use this file. It is started through the API in `eco/eco_embed.h` instead.
//
//===----------------------------------------------------------------------===//

#include "../allocator/StackMap.hpp"
#include "../allocator/RuntimeExports.h"
#include "../platform/ProgramStart.hpp"
#include "../platform/StackMapSection.hpp"

#include <cstdint>
#include <cstdio>

/// Makes the stack map section of this executable the content of `Elm::globalStackMap()`, where the collector looks
/// up the heap pointers in the frames of compiled code.
///
/// The map borrows the section, which is part of the executable's loaded image and so lasts as long as the process.
/// The addresses in it are taken to be the ones the code runs at, hence the load base of 0. Only the section's size
/// and first byte are checked here. The rest is not read until something looks up a record, which in an
/// `ECO_GC_DEBUG` build happens at once.
///
/// Failure is reported on stderr in an `ECO_GC_DEBUG` build, and not at all in others. If there is no section the map
/// is left as it was, and if the section is refused the map is left empty. Neither failure stops the program from
/// starting, but a collection that finds the map empty scans no stack frames.
static void initStackMapFromSelf() {
    auto sec = eco::platform::findStackMapSection(/*addr=*/nullptr);

    if (sec.data && sec.size > 0) {
        bool ok = Elm::globalStackMap().parseInPlace(sec.data, sec.size, /*loadBase=*/0);
#if ECO_GC_DEBUG
        // `hasRecords()` indexes the whole section, which other builds put off until the first lookup.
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

/// Registers the program's module-level globals as GC roots, apart from the slots that cache top-level constants and
/// string literals, and registers its types with the runtime.
///
/// It is generated with the program, and a program that has nothing to register has none. The declaration is weak
/// except on Windows. Where the linker accepts a weak symbol that nothing defines, the address of a missing function is
/// null. On Windows the link needs a definition.
#if defined(_WIN32)
void __eco_init_globals();
#else
__attribute__((weak)) void __eco_init_globals();
#endif

/// Runs the compiled program's `main`, under the name it has in an executable.
///
/// Returns the value of the Elm `main` as a 64-bit word, which is not an exit status. It does not return if the
/// program ends the process itself.
int64_t eco_main();

// Defined by the Elm kernel, which holds the contract in `KernelExports.h`.
void eco_register_all_effect_managers();

// Defined by the Eco kernel, which holds the contract in its own `KernelExports.h`.
void Eco_Kernel_register_all_gc_roots();

} // extern "C"

/// Runs the Elm program and returns the exit code it recorded, or 0 if it recorded none. The command line is not used
/// here.
///
/// The process is set up first, on the calling thread, as `eco::initProgramProcess` and `eco::installExitStatistics`
/// describe. The program then runs on a new thread with a stack of `eco::kProgramStackSize` bytes while this one
/// waits, or on this thread if the new one cannot be created.
///
/// It returns only if the program does not end the process itself. On Windows it never returns: it ends the process
/// with `eco_terminate_process`.
int main(int, char **) {
    eco::initProgramProcess();
    eco::installExitStatistics();

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
    hooks.installStackMap = [](void *) {
        initStackMapFromSelf();
        return true;
    };
    hooks.initGlobals = __eco_init_globals;  // May be null, and is then skipped.
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.callMain = [](void *, int64_t *v) {
        *v = eco_main();
        return true;
    };
    // `newThread` and `honourExitMajorGc` keep their default, true.

    const eco::ProgramResult r = eco::runProgram(hooks);
#if defined(_WIN32)
    // Returning would call `exit`, which can hang on Windows while the scheduler's detached service threads still
    // run, as the declaration of `eco_terminate_process` explains. That function flushes the output streams, but it
    // skips the `atexit` handlers, so the statistics of `installExitStatistics` are not printed when a program ends
    // this way.
    eco_terminate_process(r.exitCode);
#endif
    return r.exitCode;
}
