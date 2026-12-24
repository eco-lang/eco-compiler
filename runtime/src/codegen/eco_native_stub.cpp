//===- eco_native_stub.cpp - Weak stubs for EcoNativeAPI ------------------===//
//
// The kernel functions behind the Elm module `Eco.NativeDriver` call the four
// functions that `EcoNativeAPI.h` declares, and the working definitions are in
// libraries built on MLIR and LLVM. This file lets a program that contains the
// kernel functions link without those libraries: it defines all four functions
// as stand-ins that do none of the work and return -1.
//
// The stand-ins are weak symbols, so the linker accepts a working definition of
// the same function beside them and uses that one. This happens only if the
// object file holding the working definition is part of the link. `EcoNativeAPI.h`
// says why naming its library is not always enough.
//
// This file does not include `EcoNativeAPI.h`. Its signatures are kept the same
// as the header's by hand, and with C linkage a mismatch still links.
//
//===----------------------------------------------------------------------===//

#include <stddef.h>
#include <string.h>

extern "C" {

__attribute__((weak)) int eco_native_lower_and_link(const char * /*mlirPath*/,
                                                     const char * /*outputPath*/,
                                                     const char * /*rootModule*/,
                                                     int /*optLevel*/,
                                                     int /*splitCodegen*/,
                                                     int /*parallelOpt*/) {
    return -1;
}

__attribute__((weak)) int eco_native_lower_and_link_bytes(
    const char * /*bytes*/, size_t /*len*/, const char * /*outputPath*/) {
    return -1;
}

__attribute__((weak)) int eco_native_run_jit(
    const char * /*mlirPath*/, const char * /*programName*/, const char * /*cacheDir*/,
    int /*optLevel*/, const char *const * /*guestArgs*/, size_t /*guestArgCount*/,
    char * /*errBuf*/, size_t /*errBufLen*/) {
    return -1;
}

// The only stand-in that explains itself in `errBuf`. The text names one cause, a build with the CMake option
// `ECO_JVM_BACKEND` off, but nothing here checks it: a program linked without the working definition for any other
// reason gives the same text.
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
