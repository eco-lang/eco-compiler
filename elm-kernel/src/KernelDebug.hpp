//===- KernelDebug.hpp - Kernel-side stderr tracing (Elm kernel) ----------===//
//
// Diagnosing a kernel function sometimes takes a trace of what it did, but a
// trace must not cost anything in a normal build or mix with a program's own
// output on stdout. The macro `ECO_KLOG`, all that this header provides, writes
// such a trace to stderr in code compiled with `ECO_KERNEL_DEBUG` defined, and
// expands to an expression that does nothing otherwise.
//
// The CMake option `ECO_KERNEL_DEBUG`, off by default and on in the `dev`
// preset, does not define the macro of that name for every target. Of the Elm
// kernel libraries only `ElmKernel_Http` gets it, so a trace in another one is
// compiled out even when the option is on.
//
// runtime/src/platform/HttpService.cpp has its own definitions of `ECO_KLOG`,
// which must stay identical to the ones here.
//
//===----------------------------------------------------------------------===//
#ifndef ELM_KERNEL_DEBUG_HPP
#define ELM_KERNEL_DEBUG_HPP

#include <cstdio>

/// Writes the trace `[eco-kernel:<tag>] <message>` and a newline to stderr,
/// where the message is `fmt` formatted with the remaining arguments as by
/// `printf`. Does so only where `ECO_KERNEL_DEBUG` is defined. Elsewhere it
/// expands to `((void)0)` and its arguments are not evaluated, so they must not
/// have side effects that the program needs. Both forms are expressions, whose
/// value must not be used.
///
/// `tag` and `fmt` must be string literals, because they are joined to the
/// prefix and the newline by literal concatenation. That joining is why this is
/// a macro and not a function. `tag` becomes part of the format too, so a `%`
/// in it must be written `%%`. The arguments after `fmt` may be omitted.
#ifdef ECO_KERNEL_DEBUG
#define ECO_KLOG(tag, fmt, ...) \
    std::fprintf(stderr, "[eco-kernel:" tag "] " fmt "\n", ##__VA_ARGS__)
#else
#define ECO_KLOG(tag, fmt, ...) ((void)0)
#endif

#endif // ELM_KERNEL_DEBUG_HPP
