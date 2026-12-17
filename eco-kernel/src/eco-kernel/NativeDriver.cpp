//===- NativeDriver.cpp - Eco kernel module impl --------------------------===//
//
// The bodies run the whole lowering (and link) on the thread stepping the Task; nothing is handed to another thread.
// `runJit`'s body replaces the process with eco-run on that thread (plans/eco-run-jit-09-cli.md); it copies every
// argument out of the heap first and holds no heap pointer across the call.
//
//===----------------------------------------------------------------------===//

#include "NativeDriver.hpp"
#include "KernelHelpers.hpp"
#include "TaskBinding.hpp"

#include "../../../runtime/src/allocator/Allocator.hpp"
#include "../../../runtime/src/allocator/Heap.hpp"
#include "../../../runtime/src/allocator/HeapHelpers.hpp"

#include "../../../runtime/src/platform/EcoRunLaunch.hpp"

#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace Eco::Kernel::NativeDriver {

// The driver entry points, declared here rather than by including the runtime's `codegen/EcoNativeAPI.h`, which
// owns their contracts. A definition exists in any binary built on `EcoEntryStatic` or `EcoEmbedStatic`: the weak
// stand-ins returning -1 are compiled into those, and `EcoNativeDriverStatic`'s definitions replace them when linked.
extern "C" {
int eco_native_lower_and_link(const char *mlirPath, const char *outputPath,
                              const char *rootModule, int optLevel,
                              int splitCodegen, int parallelOpt);
int eco_native_lower_and_link_bytes(const char *bytes, size_t len,
                                     const char *outputPath);
int eco_jvm_lower_to_jar(const char *mlirPath, const char *jarPath,
                         const char *runtimeJar, char *errBuf,
                         size_t errBufLen);
int eco_native_run_jit(const char *mlirPath, const char *programName,
                       const char *cacheDir, int optLevel,
                       const char *const *guestArgs, size_t guestArgCount,
                       char *errBuf, size_t errBufLen);
}

namespace {

// Runs the file form of the driver on `captured`, a pair of the `( mlirPath, outputPath, rootModule )` tuple of
// Strings and the `( optLevel, splitCodegen, parallelOpt )` tuple of unboxed Ints, and returns the Task described on
// `lowerAndLink`.
HPointer lowerAndLinkBody(HPointer captured) {
    HPointer mlirPathHP;
    HPointer outputPathHP;
    HPointer rootModuleHP;
    int64_t optLevel;
    int64_t splitCodegen;
    int64_t parallelOpt;
    {
        Tuple2* pair = static_cast<Tuple2*>(
            Elm::Allocator::resolveFast(captured));
        Tuple3* paths = static_cast<Tuple3*>(
            Elm::Allocator::resolveFast(pair->a.p));
        Tuple3* settings = static_cast<Tuple3*>(
            Elm::Allocator::resolveFast(pair->b.p));
        mlirPathHP = paths->a.p;
        outputPathHP = paths->b.p;
        rootModuleHP = paths->c.p;
        optLevel = settings->a.i;
        splitCodegen = settings->b.i;
        parallelOpt = settings->c.i;
    }
    std::string mp = toString(Export::encode(mlirPathHP));
    std::string op = toString(Export::encode(outputPathHP));
    std::string rm = toString(Export::encode(rootModuleHP));
    int rc = eco_native_lower_and_link(mp.c_str(), op.c_str(), rm.c_str(),
                                       static_cast<int>(optLevel),
                                       static_cast<int>(splitCodegen),
                                       static_cast<int>(parallelOpt));
    if (rc != 0) {
        return failString(
            "Eco.NativeDriver.lowerAndLink: lowering/linking failed "
            "(rc=" + std::to_string(rc) + ")");
    }
    return succeedUnit();
}

// Runs the in-memory form of the driver on the `( bytes, outputPath )` tuple `captured` and returns the Task
// described on `lowerAndLinkBytes`. The driver reads the bytes in place in the heap through `data`; nothing
// allocates on the Elm heap between taking that pointer and the driver's return.
HPointer lowerAndLinkBytesBody(HPointer captured) {
    HPointer bytesHP;
    HPointer outputPathHP;
    {
        Tuple2* tup = static_cast<Tuple2*>(
            Elm::Allocator::resolveFast(captured));
        bytesHP = tup->a.p;
        outputPathHP = tup->b.p;
    }
    // The empty Bytes is an embedded constant (HEAP_014), which resolve must not see; it reads as null, length 0.
    void* ptr = Elm::alloc::resolveBytesOrNull(bytesHP);
    size_t len = Elm::alloc::byteBufferLength(ptr);
    const uint8_t* data = Elm::alloc::byteBufferData(ptr);
    std::string op = toString(Export::encode(outputPathHP));
    if (len == 0) {
        // Empty MLIR holds no program; it is rejected here rather than handed to the driver.
        return failString("Eco.NativeDriver.lowerAndLinkBytes: the MLIR is empty");
    }

    int rc = eco_native_lower_and_link_bytes(
        reinterpret_cast<const char *>(data), len, op.c_str());
    if (rc != 0) {
        return failString(
            "Eco.NativeDriver.lowerAndLinkBytes: lowering/linking failed "
            "(rc=" + std::to_string(rc) + ")");
    }
    return succeedUnit();
}

// Runs the JVM driver on the `( mlirPath, jarPath, rootModule )` tuple of Strings `captured` and returns the Task
// described on `lowerToJar`. The root module is not passed: the jar's main class is always eco.program.Main.
HPointer lowerToJarBody(HPointer captured) {
    HPointer mlirPathHP;
    HPointer jarPathHP;
    {
        Tuple3* paths = static_cast<Tuple3*>(
            Elm::Allocator::resolveFast(captured));
        mlirPathHP = paths->a.p;
        jarPathHP = paths->b.p;
    }
    std::string mp = toString(Export::encode(mlirPathHP));
    std::string jp = toString(Export::encode(jarPathHP));
    std::string err(64 * 1024, '\0');
    int rc = eco_jvm_lower_to_jar(mp.c_str(), jp.c_str(), nullptr, err.data(), err.size());
    if (rc != 0) {
        err.resize(std::strlen(err.c_str()));
        if (err.empty()) {
            err = rc == -1 ? "JVM output is not available in this eco (rc=-1)"
                           : "eco-jvmc failed (rc=" + std::to_string(rc) + ")";
        }
        return failString("Eco.NativeDriver.lowerToJar: " + err);
    }
    return succeedUnit();
}

// Runs eco_native_run_jit on `captured`, a tuple of the `( mlirPath, programName, cacheDir )` tuple of Strings, the
// guest arguments (List String) and the optimisation level (an unboxed Int), and returns the Task described on
// `runJit`. On success the process is replaced and this never returns; it returns only to fail the Task.
HPointer runJitBody(HPointer captured) {
    HPointer stringsHP;
    HPointer guestHP;
    int64_t optLevel;
    {
        Tuple3* t = static_cast<Tuple3*>(Elm::Allocator::resolveFast(captured));
        stringsHP = t->a.p;
        guestHP = t->b.p;
        optLevel = t->c.i;
    }
    std::string mp;
    std::string pn;
    std::string cd;
    {
        Tuple3* strs = static_cast<Tuple3*>(Elm::Allocator::resolveFast(stringsHP));
        HPointer a = strs->a.p;
        HPointer b = strs->b.p;
        HPointer c = strs->c.p;
        // toString and listToStringVector do not allocate on the Elm heap (KernelHelpers.hpp).
        mp = toString(Export::encode(a));
        pn = toString(Export::encode(b));
        cd = toString(Export::encode(c));
    }
    std::vector<std::string> guest = listToStringVector(Export::encode(guestHP));
    std::vector<const char*> guestC;
    guestC.reserve(guest.size());
    for (const auto& g : guest) guestC.push_back(g.c_str());
    char err[4096] = {0};
    const int rc = eco_native_run_jit(mp.c_str(), pn.c_str(), cd.c_str(), static_cast<int>(optLevel),
                                      guestC.data(), guestC.size(), err, sizeof err);
    if (err[0] != '\0') return failString(err);
    if (rc == -1) {
        return failString("this program does not link the native driver (EcoNativeDriverStatic), "
                          "so it cannot start eco-run");
    }
    return failString("eco-run could not be started (rc=" + std::to_string(rc) + ")");
}

// Returns a Task that succeeds with this process's id. Binding body; `captured` is Unit.
HPointer processIdBody(HPointer /*captured*/) {
#if defined(_WIN32)
    return succeedInt(static_cast<int64_t>(::_getpid()));
#else
    return succeedInt(static_cast<int64_t>(::getpid()));
#endif
}

// Returns a Task that fails with the reason `eco run` is refused in this build (Windows built with
// ECO_RUN_WINDOWS=OFF), or succeeds with Unit. Binding body; `captured` is Unit.
HPointer runSupportedBody(HPointer /*captured*/) {
    if (const char* why = eco::platform::runUnsupportedHere()) return failString(why);
    return succeedUnit();
}

} // anonymous namespace

uint64_t lowerAndLink(int64_t optLevel, int64_t splitCodegen,
                      int64_t parallelOpt, uint64_t mlirPath,
                      uint64_t outputPath, uint64_t rootModule) {
    HPointer mlirPathHP = Export::decode(mlirPath);
    HPointer outputPathHP = Export::decode(outputPath);
    HPointer rootModuleHP = Export::decode(rootModule);
    Elm::StackRootGuard g(&mlirPathHP, &outputPathHP, &rootModuleHP);
    HPointer settings = Elm::alloc::tuple3(
        Elm::alloc::unboxedInt(optLevel), Elm::alloc::unboxedInt(splitCodegen),
        Elm::alloc::unboxedInt(parallelOpt), 0x7);
    Elm::StackRootGuard gs(&settings);
    HPointer paths = Elm::alloc::tuple3(
        Elm::alloc::boxed(mlirPathHP), Elm::alloc::boxed(outputPathHP),
        Elm::alloc::boxed(rootModuleHP), 0);
    HPointer payload = Elm::alloc::tuple2(
        Elm::alloc::boxed(paths), Elm::alloc::boxed(settings), 0);
    return Export::encode(Eco::Kernel::makeBinding<lowerAndLinkBody>(payload));
}

uint64_t lowerAndLinkBytes(uint64_t bytes, uint64_t outputPath) {
    HPointer bytesHP = Export::decode(bytes);
    HPointer outputPathHP = Export::decode(outputPath);
    Elm::StackRootGuard g(&bytesHP, &outputPathHP);
    HPointer payload = Elm::alloc::tuple2(
        Elm::alloc::boxed(bytesHP), Elm::alloc::boxed(outputPathHP), 0);
    return Export::encode(
        Eco::Kernel::makeBinding<lowerAndLinkBytesBody>(payload));
}

uint64_t lowerToJar(uint64_t mlirPath, uint64_t jarPath, uint64_t rootModule) {
    HPointer mlirPathHP = Export::decode(mlirPath);
    HPointer jarPathHP = Export::decode(jarPath);
    HPointer rootModuleHP = Export::decode(rootModule);
    Elm::StackRootGuard g(&mlirPathHP, &jarPathHP, &rootModuleHP);
    HPointer paths = Elm::alloc::tuple3(
        Elm::alloc::boxed(mlirPathHP), Elm::alloc::boxed(jarPathHP),
        Elm::alloc::boxed(rootModuleHP), 0);
    return Export::encode(Eco::Kernel::makeBinding<lowerToJarBody>(paths));
}

uint64_t runJit(int64_t optLevel, uint64_t mlirPath, uint64_t programName,
                uint64_t cacheDir, uint64_t guestArgs) {
    HPointer mlirPathHP = Export::decode(mlirPath);
    HPointer programNameHP = Export::decode(programName);
    HPointer cacheDirHP = Export::decode(cacheDir);
    HPointer guestArgsHP = Export::decode(guestArgs);
    Elm::StackRootGuard g(&mlirPathHP, &programNameHP, &cacheDirHP, &guestArgsHP);
    HPointer strings = Elm::alloc::tuple3(
        Elm::alloc::boxed(mlirPathHP), Elm::alloc::boxed(programNameHP),
        Elm::alloc::boxed(cacheDirHP), 0);
    Elm::StackRootGuard gt(&strings);
    // Slot kinds, 2 bits per field from bit 0 (Heap.hpp tupleFieldKind): fields a and b boxed (0), field c an
    // unboxed Int (kind 1), so the mask is 1 << 4.
    HPointer payload = Elm::alloc::tuple3(
        Elm::alloc::boxed(strings), Elm::alloc::boxed(guestArgsHP),
        Elm::alloc::unboxedInt(optLevel), 0x10);
    return Export::encode(Eco::Kernel::makeBinding<runJitBody>(payload));
}

uint64_t processId() {
    return Export::encode(Eco::Kernel::makeBinding<processIdBody>(Elm::alloc::unit()));
}

uint64_t runSupported() {
    return Export::encode(Eco::Kernel::makeBinding<runSupportedBody>(Elm::alloc::unit()));
}

} // namespace Eco::Kernel::NativeDriver
