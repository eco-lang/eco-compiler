//===- NotSupportedNatively.hpp - Ending a program at a browser-only kernel -===//
//
// Packages such as elm/browser and elm/file have kernels that need a browser: the DOM, navigation, the
// debugger, file pickers. A native program that refers to one links only if it has a C++ definition, even where
// there is nothing for it to do. This header is for the kernels that end the program instead of doing anything.
//
// Of the kernels defined for elm/browser, elm/file and `WebGL.Texture`, one that returns a Task with an error the
// program can handle returns a Task that fails. Of the others, a few return their argument unchanged, as
// `Browser.element` does, and the rest call `unsupportedNatively`, which ends the program.
//
//===----------------------------------------------------------------------===//

#ifndef ELM_KERNEL_NOT_SUPPORTED_NATIVELY_HPP
#define ELM_KERNEL_NOT_SUPPORTED_NATIVELY_HPP

#include "allocator/RuntimeExports.h"

namespace Elm::Kernel {

/// Prints "<elmFunction> is not supported natively" and a newline, then ends the process with status 1 through
/// `eco_terminate_process`.
///
/// The process ends at this call. A kernel for a `Cmd` or a Task that calls this directly therefore ends the
/// program when the value is built, whether or not it would ever be run.
///
/// The message goes where `eco_output_text` writes: stderr, or the calling thread's capture stream if one is set.
/// `elmFunction` must not be null. It should name what the program used as an Elm programmer knows it, such
/// as `Browser.Navigation.load`.
[[noreturn]] inline void unsupportedNatively(const char* elmFunction) {
    eco_output_text(elmFunction);
    eco_output_text(" is not supported natively\n");
    eco_terminate_process(1);
}

} // namespace Elm::Kernel

#endif // ELM_KERNEL_NOT_SUPPORTED_NATIVELY_HPP
