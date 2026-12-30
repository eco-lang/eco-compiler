// Lets eco use Modular MAX, an engine that compiles and runs tensor graphs, without linking its library.
//
// The engine library, libmax, is large and comes separately, inside an installed `max` Python wheel. So it is an
// optional part, found at run time: `load` opens it when it is first asked to, and a program that never calls `load`
// neither needs the library nor opens it. MAX's C headers are still needed to compile this file.
//
// Without a linker to match names, eco keeps its own list of MAX functions, `ECO_MAX_FUNCTIONS`. `load` looks up the
// whole list at once and refuses a library that lacks any of them. A MAX release that renamed or dropped one is
// therefore reported when it is loaded, with the function's name, and not at the first call. `Api` is the table of the
// functions found.
//
// A module should be checked with `eco::max::verifyModule` (MaxVerify.hpp) before it is given to `M_compileModelSync`,
// which may crash the process on input that it cannot read.
#pragma once

#include "max/c/common.h"
#include "max/c/context.h"
#include "max/c/device.h"
#include "max/c/model.h"
#include "max/c/tensor.h"
#include "max/c/types.h"

#include <filesystem>
#include <string>

namespace eco::max {

/// Expands to `X(name)` for each function of MAX's C API that `Api` offers.
///
/// `X` must be a macro that takes the function's name. To offer another function, add it to this list: the members of
/// `Api` and the lookup in `load` are both generated from it. A MAX header included above must declare the function.
#define ECO_MAX_FUNCTIONS(X)                                                                      \
    X(M_version)                                                                                  \
    X(M_newStatus)                                                                                \
    X(M_freeStatus)                                                                               \
    X(M_isError)                                                                                  \
    X(M_getError)                                                                                 \
    X(M_newRuntimeConfig)                                                                         \
    X(M_freeRuntimeConfig)                                                                        \
    X(M_newDevice)                                                                                \
    X(M_freeDevice)                                                                               \
    X(M_runtimeConfigAddDevice)                                                                   \
    X(M_newRuntimeContext)                                                                        \
    X(M_freeRuntimeContext)                                                                       \
    X(M_newCompileConfig)                                                                         \
    X(M_freeCompileConfig)                                                                        \
    X(M_setModelPath)                                                                             \
    X(M_compileModelSync)                                                                         \
    X(M_freeCompiledModel)                                                                        \
    X(M_initModel)                                                                                \
    X(M_waitForModel)                                                                             \
    X(M_freeModel)                                                                                \
    X(M_newTensorSpec)                                                                            \
    X(M_freeTensorSpec)                                                                           \
    X(M_newAsyncTensorMap)                                                                        \
    X(M_freeAsyncTensorMap)                                                                       \
    X(M_borrowTensorInto)                                                                         \
    X(M_executeModelSync)                                                                         \
    X(M_getTensorByNameFrom)                                                                      \
    X(M_getTensorData)                                                                            \
    X(M_freeTensor)

/// The functions of a loaded MAX library, one pointer for each entry of `ECO_MAX_FUNCTIONS`.
///
/// Each member has the name and the type of the function in MAX's headers. The members of a newly made `Api` are null;
/// in the one that `load` returns, none is.
struct Api {
/// Declares the member of `Api` for the function `name`.
#define ECO_MAX_API_MEMBER(name) decltype(&::name) name = nullptr;
    ECO_MAX_FUNCTIONS(ECO_MAX_API_MEMBER)
#undef ECO_MAX_API_MEMBER
};

/// Which MAX library to load: where it is installed, and the version it must have.
struct LoadOptions {
    /// The `modular` directory of the installed wheel (site-packages/modular). It must hold the library, as
    /// lib/libmax.dylib on macOS and lib/libmax.so elsewhere. `load` fails if this is empty.
    std::filesystem::path packageRoot;
    /// The version the library must report, normally the one eco was built against. The text must match exactly. Empty
    /// accepts any version.
    std::string expectedVersion;
};

/// Loads the MAX library that `options` describes and returns its functions, or returns null and sets `error` to the
/// reason.
///
/// Loading is attempted once per process. Later calls give the first call's result, or its error, and ignore their own
/// `options`. The exception is an attempt that ended in a C++ exception, such as `std::bad_alloc`: the next call tries
/// again. On success `error` is left as it was. The library is never unloaded, so the returned table and the functions
/// in it can be used until the process exits.
///
/// Several threads may call this at once; the others wait while one loads. The call that loads also writes environment
/// variables, so no other thread may be reading or changing the environment by other means at that time.
///
/// If the library file exists, these variables are dealt with before it is opened, for MAX to read. Any that are set
/// stay set even if loading then fails. A variable that already has a value, even an empty one, keeps it. A failure to
/// set one is not reported.
///   - `MODULAR_MAX_PACKAGE_ROOT` and `MODULAR_MOJO_MAX_PACKAGE_ROOT` are set to `packageRoot`.
///   - `MODULAR_MOJO_MAX_IMPORT_PATH` is set to lib/mojo in `packageRoot`, where MAX's kernel packages are.
///   - `MODULAR_TELEMETRY_ENABLED` is set to 0, to turn off telemetry, which MAX is assumed to send by default.
///   - `MODULAR_THREAD_BUSY_WAIT_US` and `MODULAR_RUNTIME_THREAD_BUSY_WAIT_TIME_US` are assumed to make MAX abort when
///     they differ. If just one is set, the other is given its value. Otherwise both are left alone.
const Api *load(const LoadOptions &options, std::string &error);

} // namespace eco::max
