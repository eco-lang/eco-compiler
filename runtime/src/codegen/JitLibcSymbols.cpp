// The libc and libm functions LLVM's code generator may call on its own from JIT code, for an
// intrinsic such as llvm.sin or llvm.memcpy (plans/eco-run-jit-03-symbol-table.md, "Libcalls").
// Not generated: they are LLVM's choice, not eco's, and taking their addresses needs the real
// prototypes. eco-jit-libcall-probe checks at build time that this list covers what LLVM emits.
#if !defined(_GNU_SOURCE) && !defined(_WIN32)
#define _GNU_SOURCE 1   // sincos, exp10 (glibc and musl declare them only with it)
#endif
#include "JitSymbolTable.h"

#include <math.h>
#include <string.h>
#if !defined(_WIN32)
#include <strings.h>   // bcmp, bzero
#endif

#if defined(_WIN32)
extern "C" void __chkstk();   // the stack probe of frames over 4 KiB
extern "C" int _fltused;      // data, not a function: MSVC's "uses floating point" marker (CRT-defined)
#endif

namespace {
using D1 = double (*)(double);
using D2 = double (*)(double, double);
} // namespace

namespace eco::jit {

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
