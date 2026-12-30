// `kLibcSymbols`, declared in `JitSymbolTable.h`, lists the functions and variables of the platform's libraries that
// code compiled by the JIT may refer to. The list is written by hand. The build generates `kArchiveSymbols` from the
// runtime and kernel archives, but these names belong to other libraries. Each entry takes the address of a function
// or variable that a library header declares or, for two Windows names, that this file declares.
//
// LLVM decides which library functions it calls to carry out an intrinsic, an operation built into it such as
// `llvm.sin` or `llvm.memcpy`, or in place of code such as a copying loop. The choice can depend on the platform, the
// processor and the optimisation level. The build therefore runs `eco-jit-libcall-probe`, which compiles a sample
// that uses many, but not all, of the intrinsics Eco's lowering creates, in a range of configurations, and fails if
// the resulting code refers to a name that is not listed here. The remedy is to add the name. The sample leaves out
// the functions in this list that the lowering calls by name: `asin`, `acos`, `atan` and `atan2`.
#if !defined(_GNU_SOURCE) && !defined(_WIN32)
/// The request to the C library's headers for their extensions. Without it, glibc and musl need not declare `sincos`
/// and `exp10`. It must be defined before the first C library header is included.
#define _GNU_SOURCE 1
#endif
#include "JitSymbolTable.h"

#include <math.h>
#include <string.h>
#if !defined(_WIN32)
#include <strings.h>   // bcmp, bzero
#endif

#if defined(_WIN32)
/// Probes the stack for a function with a large frame. It is declared here only so that its address can be taken.
extern "C" void __chkstk();
/// The marker that an object file refers to when it uses floating point, under Microsoft's conventions. It is a
/// variable, not a function, and one of the libraries that the program is linked with must define it.
extern "C" int _fltused;
#endif

namespace {
/// A pointer to a function of one `double`, such as `sin`. A cast to this type picks the `double` version of a
/// function that C++ also overloads for `float` and `long double`.
using D1 = double (*)(double);
/// A pointer to a function of two `double`s, such as `pow`, used in casts as `D1` is.
using D2 = double (*)(double, double);
} // namespace

namespace eco::jit {

/// Expands to the initialiser of a `SymbolEntry` for `name`, whose address is `ptr`. It is a macro so that the name can
/// be turned into a string.
#define ECO_LIBCALL(name, ptr) {#name, reinterpret_cast<const void *>(ptr)}

const SymbolEntry kLibcSymbols[] = {
    ECO_LIBCALL(memcpy, &::memcpy),
    ECO_LIBCALL(memmove, &::memmove),
    ECO_LIBCALL(memset, &::memset),
    ECO_LIBCALL(memcmp, &::memcmp),
    ECO_LIBCALL(sin, static_cast<D1>(&::sin)),
    ECO_LIBCALL(cos, static_cast<D1>(&::cos)),
    ECO_LIBCALL(tan, static_cast<D1>(&::tan)),
    ECO_LIBCALL(acos, static_cast<D1>(&::acos)),
    ECO_LIBCALL(asin, static_cast<D1>(&::asin)),
    ECO_LIBCALL(atan, static_cast<D1>(&::atan)),
    ECO_LIBCALL(atan2, static_cast<D2>(&::atan2)),
    ECO_LIBCALL(pow, static_cast<D2>(&::pow)),
    ECO_LIBCALL(exp, static_cast<D1>(&::exp)),
    ECO_LIBCALL(exp2, static_cast<D1>(&::exp2)),
    ECO_LIBCALL(log, static_cast<D1>(&::log)),
    ECO_LIBCALL(log2, static_cast<D1>(&::log2)),
    ECO_LIBCALL(log10, static_cast<D1>(&::log10)),
    ECO_LIBCALL(floor, static_cast<D1>(&::floor)),
    ECO_LIBCALL(ceil, static_cast<D1>(&::ceil)),
    ECO_LIBCALL(trunc, static_cast<D1>(&::trunc)),
    ECO_LIBCALL(round, static_cast<D1>(&::round)),
    ECO_LIBCALL(rint, static_cast<D1>(&::rint)),
    ECO_LIBCALL(nearbyint, static_cast<D1>(&::nearbyint)),
    ECO_LIBCALL(fmod, static_cast<D2>(&::fmod)),
    ECO_LIBCALL(sqrt, static_cast<D1>(&::sqrt)),
    ECO_LIBCALL(fmin, static_cast<D2>(&::fmin)),
    ECO_LIBCALL(fmax, static_cast<D2>(&::fmax)),
    ECO_LIBCALL(ldexp, static_cast<double (*)(double, int)>(&::ldexp)),
#if defined(__linux__)
    ECO_LIBCALL(sincos, static_cast<void (*)(double, double *, double *)>(&::sincos)),
    ECO_LIBCALL(exp10, static_cast<D1>(&::exp10)),
    ECO_LIBCALL(bcmp, &::bcmp),
#elif defined(__APPLE__)
    ECO_LIBCALL(__sincos_stret, &::__sincos_stret),
    ECO_LIBCALL(__exp10, static_cast<D1>(&::__exp10)),
    ECO_LIBCALL(bzero, &::bzero),
    ECO_LIBCALL(memset_pattern16, &::memset_pattern16),
#elif defined(_WIN32)
    ECO_LIBCALL(__chkstk, &::__chkstk),
    ECO_LIBCALL(_fltused, &::_fltused),
#endif
};

#undef ECO_LIBCALL

const std::size_t kLibcSymbolCount = sizeof(kLibcSymbols) / sizeof(kLibcSymbols[0]);

} // namespace eco::jit
