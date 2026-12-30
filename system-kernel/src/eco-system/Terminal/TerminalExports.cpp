//===- TerminalExports.cpp - C exports of Eco.Kernel.Terminal -------------===//
//
// eco/system's Elm module `Terminal` asks about the terminal a program runs in, switches it to raw mode, in which each
// byte typed arrives at once and is not echoed, and sets its title through the kernel module `Eco.Kernel.Terminal`.
// This file has the C functions that native code calls for that module. The JVM and JavaScript outputs have their own.
//
// Each function returns a Task and does no terminal IO itself. The IO is done each time the Task runs, by one of the
// functions in Terminal.hpp whose names end in `Body`. None of the Tasks can fail. On Windows, running any of them
// except that of `Eco_Kernel_Terminal_isTerminal` ends the process. Making the Task allocates, so every function here
// is a GC point, a call that may collect; the arguments need no rooting by the caller for the call itself.
//
// The JavaScript kernel also has `attachResizeListener`, for the module's effect manager. It has no counterpart here,
// because native code uses the C++ manager in TerminalManager.cpp instead.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Terminal/Terminal.hpp"

using namespace Eco::System;

extern "C" {

/// Returns a Task that gives a `Maybe ( Int, Int, Int )`: `Nothing` when standard output is not a terminal, and
/// otherwise `Just` a colour depth, columns and rows, chosen as `terminalGetConfigurationBody`, which runs it,
/// describes.
uint64_t Eco_Kernel_Terminal_getConfiguration() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<terminalGetConfigurationBody>(alloc::unit()));
    )
}

/// Returns a Task that gives a Bool, whether the file descriptor `fd` is a terminal: 0 is standard input, 1 standard
/// output and 2 standard error. `terminalIsTerminalBody` runs it, and is given `fd` as a raw Int, not a heap word.
uint64_t Eco_Kernel_Terminal_isTerminal(int64_t fd) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<terminalIsTerminalBody>(static_cast<uint64_t>(fd), Elm::PK_Int));
    )
}

/// Returns a Task that switches standard input to raw mode when `toggle`, the word of a Bool, is `True`, and undoes
/// that when it is `False`, and then gives `()`. It changes nothing when standard input is not a terminal, and a
/// failure is not reported. `terminalSetStdInRawModeBody` runs it.
uint64_t Eco_Kernel_Terminal_setStdInRawMode(uint64_t toggle) {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<terminalSetStdInRawModeBody>(dec(toggle)));
    )
}

/// Returns a Task that writes the escape sequence that sets the terminal's window title to `title`, the word of a
/// String, less its control characters, and then gives `()`. It writes nothing when standard output is not a terminal,
/// and a failed write is not reported. `terminalSetTitleBody` runs it.
uint64_t Eco_Kernel_Terminal_setTitle(uint64_t title) {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<terminalSetTitleBody>(dec(title)));
    )
}

} // extern "C"
