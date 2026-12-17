//===- eco_native_stub.cpp - Weak stubs for EcoNativeAPI ------------------===//
//
// A program built on `EcoEntryStatic` or `EcoEmbedStatic` may call the four
// functions `EcoNativeAPI.h` declares without linking the MLIR/LLVM driver
// that implements them, and this file is what makes such a program link. It
// is compiled into both of those libraries, and into the JIT hosts (`ecoc`,
// `test`, `stress-test`, `eco-run`), whose symbol table pulls in the kernel
// that calls them.
//
// It defines all four as weak symbols that do nothing and return -1,
// meaning that no lowering is available. When `EcoNativeDriverStatic` (the
// two native functions and `eco_native_run_jit`) or `EcoJvmDriverStatic`
// (`eco_jvm_lower_to_jar`) is also linked, the linker takes its strong
// definitions instead and these are unused. The contracts are on the declarations in `EcoNativeAPI.h`.
//
//===----------------------------------------------------------------------===//

#include <stddef.h>
#include <string.h>

extern "C" {

// Returns -1 without reading its arguments.
__attribute__((weak)) int eco_native_lower_and_link(const char * /*mlirPath*/,
                                                     const char * /*outputPath*/,
                                                     const char * /*rootModule*/,
                                                     int /*optLevel*/,
                                                     int /*splitCodegen*/,
                                                     int /*parallelOpt*/) {
    return -1;
}

// Returns -1 without reading its arguments.
__attribute__((weak)) int eco_native_lower_and_link_bytes(
    const char * /*bytes*/, size_t /*len*/, const char * /*outputPath*/) {
    return -1;
}

// Returns -1 without reading its arguments; writes nothing to `errBuf`, so the
// caller gives its own message.
__attribute__((weak)) int eco_native_run_jit(
    const char * /*mlirPath*/, const char * /*programName*/, const char * /*cacheDir*/,
    int /*optLevel*/, const char *const * /*guestArgs*/, size_t /*guestArgCount*/,
    char * /*errBuf*/, size_t /*errBufLen*/) {
    return -1;
}

// Returns -1, writing into `errBuf` (truncated to fit, when it has room) that this binary was built
// without the JVM backend: the strong definition (EcoJvmNativeAPI.cpp) is linked only when
// ECO_JVM_BACKEND is on (the `native` and `release` presets turn it off).
__attribute__((weak)) int eco_jvm_lower_to_jar(const char * /*mlirPath*/,
                                               const char * /*jarPath*/,
                                               const char * /*runtimeJar*/,
                                               char *errBuf, size_t errBufLen) {
    static const char kMsg[] =
        "this eco was built without the JVM backend (ECO_JVM_BACKEND=OFF), so it cannot write .jar output";
    if (errBuf != NULL && errBufLen > 0) {
        size_t n = sizeof(kMsg) - 1;
        if (n >= errBufLen) {
            n = errBufLen - 1;
        }
        memcpy(errBuf, kMsg, n);
        errBuf[n] = '\0';
    }
    return -1;
}

} // extern "C"
