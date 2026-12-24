//===- NativeDriver.cpp - Eco kernel module impl --------------------------===//
//
// Each function that `NativeDriver.hpp` declares makes a binding, a Task that calls a C++ function, its body, each time
// it runs. A binding carries one Elm value, so several arguments are packed into tuples. The slot kinds given to a
// tuple have 2 bits for each field, from bit 0: 0 for a heap word and 1 for an Int.
//
// A body is given its value unrooted. It needs no root, because it allocates nothing on the Elm heap until it makes the
// Task it returns, and by then it has finished with its arguments. The bodies that call a driver copy Strings, Ints and
// Lists out of the heap before the call. Only the contents of a Bytes value are read where they are.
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

// The drivers. `codegen/EcoNativeAPI.h` in the runtime has their contracts. It is not included here, so these
// declarations must be kept the same as its own by hand: with C linkage, a mismatch still links.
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

/// Calls `eco_native_lower_and_link` and returns the finished Task that gives the outcome `lowerAndLink` describes.
///
/// `captured` is the pair `( ( mlirPath, outputPath, rootModule ), ( optLevel, splitCodegen, parallelOpt ) )`. The
/// first three are Strings, and the last three are read as raw Ints.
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

/// Calls `eco_native_lower_and_link_bytes`, unless the Bytes are empty, and returns the finished Task that gives the
/// outcome `lowerAndLinkBytes` describes. `captured` is the pair `( bytes, outputPath )`.
///
/// The driver reads the bytes in place, in memory that a collection could move or free. So nothing may allocate on the
/// Elm heap from the point where their address is taken until the driver returns.
HPointer lowerAndLinkBytesBody(HPointer captured) {
    HPointer bytesHP;
    HPointer outputPathHP;
    {
        Tuple2* tup = static_cast<Tuple2*>(
            Elm::Allocator::resolveFast(captured));
        bytesHP = tup->a.p;
        outputPathHP = tup->b.p;
    }
    // The empty Bytes is an embedded constant with no object. It gives a null `ptr`, which has length 0.
    void* ptr = Elm::alloc::resolveBytesOrNull(bytesHP);
    size_t len = Elm::alloc::byteBufferLength(ptr);
    const uint8_t* data = Elm::alloc::byteBufferData(ptr);
    std::string op = toString(Export::encode(outputPathHP));
    if (len == 0) {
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

/// Calls `eco_jvm_lower_to_jar` and returns the finished Task that gives the outcome `lowerToJar` describes. `captured`
/// is the triple `( mlirPath, jarPath, rootModule )` of Strings, of which the last is not read.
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

/// Calls `eco_native_run_jit` and, if that returns, returns a failed Task with the reason, as `runJit` describes.
///
/// `captured` is the triple `( ( mlirPath, programName, cacheDir ), guestArgs, optLevel )`: a triple of Strings, a List
/// of Strings, and a raw Int.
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

/// Returns a finished Task that succeeds with this process's id. The captured value, Unit, is not used.
HPointer processIdBody(HPointer /*captured*/) {
#if defined(_WIN32)
    return succeedInt(static_cast<int64_t>(::_getpid()));
#else
    return succeedInt(static_cast<int64_t>(::getpid()));
#endif
}

/// Returns a finished Task that fails with the reason `runUnsupportedHere` gives, or succeeds with Unit if it gives
/// none. The captured value, Unit, is not used.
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
    // 0x7 gives the fields the kinds 3 (Char), 1 (Int) and 0 (a heap word), although all three are Ints.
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
    // 0x10 gives the first two fields kind 0, a heap word, and the third kind 1, an Int.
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
