//===- NativeDriver.cpp - Eco kernel module impl --------------------------===//
//
// The bodies run the whole lowering and link on the thread stepping the Task; nothing is handed to another thread.
//
//===----------------------------------------------------------------------===//

#include "NativeDriver.hpp"
#include "KernelHelpers.hpp"
#include "TaskBinding.hpp"

#include "../../../runtime/src/allocator/Allocator.hpp"
#include "../../../runtime/src/allocator/Heap.hpp"
#include "../../../runtime/src/allocator/HeapHelpers.hpp"

#include <string>

namespace Eco::Kernel::NativeDriver {

// The driver entry points, declared here rather than by including the runtime's `codegen/EcoNativeAPI.h`, which
// owns their contracts. A definition exists in any binary built on `EcoEntryStatic` or `EcoEmbedStatic`: the weak
// stand-ins returning -1 are compiled into those, and `EcoNativeDriverStatic`'s definitions replace them when linked.
extern "C" {
int eco_native_lower_and_link(const char *mlirPath, const char *outputPath,
                              const char *rootModule, int optLevel,
                              int splitCodegen, int parallelOpt);
int eco_native_lower_and_link_configured(const char *optionsJson, const char *mlirPath,
                                         const char *outputPath, const char *rootModule);
int eco_native_lower_and_link_bytes(const char *bytes, size_t len,
                                     const char *outputPath);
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

// The nested pairs keep all four strings rooted until the binding is stepped.
HPointer lowerAndLinkConfiguredBody(HPointer captured) {
    auto *pair = static_cast<Tuple2 *>(Elm::Allocator::resolveFast(captured));
    auto *inputs = static_cast<Tuple2 *>(Elm::Allocator::resolveFast(pair->a.p));
    auto *outputs = static_cast<Tuple2 *>(Elm::Allocator::resolveFast(pair->b.p));
    std::string options = toString(Export::encode(inputs->a.p));
    std::string mlir = toString(Export::encode(inputs->b.p));
    std::string output = toString(Export::encode(outputs->a.p));
    std::string root = toString(Export::encode(outputs->b.p));
    int status = eco_native_lower_and_link_configured(options.c_str(), mlir.c_str(),
                                                       output.c_str(), root.c_str());
    if (status < 0) {
        return failString("Eco.NativeDriver.lowerAndLinkConfigured: compiler or launch failure");
    }
    return succeedInt(status);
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

uint64_t lowerAndLinkConfigured(uint64_t optionsJson, uint64_t mlirPath,
                                uint64_t outputPath, uint64_t rootModule) {
    HPointer options = Export::decode(optionsJson);
    HPointer mlir = Export::decode(mlirPath);
    HPointer output = Export::decode(outputPath);
    HPointer root = Export::decode(rootModule);
    Elm::StackRootGuard guard(&options, &mlir, &output, &root);
    HPointer inputs = Elm::alloc::tuple2(Elm::alloc::boxed(options), Elm::alloc::boxed(mlir), 0);
    Elm::StackRootGuard inputGuard(&inputs);
    HPointer outputs = Elm::alloc::tuple2(Elm::alloc::boxed(output), Elm::alloc::boxed(root), 0);
    Elm::StackRootGuard outputGuard(&outputs);
    HPointer payload = Elm::alloc::tuple2(Elm::alloc::boxed(inputs), Elm::alloc::boxed(outputs), 0);
    return Export::encode(Eco::Kernel::makeBinding<lowerAndLinkConfiguredBody>(payload));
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

} // namespace Eco::Kernel::NativeDriver
