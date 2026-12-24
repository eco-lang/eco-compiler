//===- EcoJvmNativeAPI.cpp - C entry of the in-process JVM lowering ---------===//
//
// A program that contains this file can compile MLIR to a JVM jar in its own
// process, without starting the command-line tool `eco-jvmc`. The file holds the
// working definition of `eco_jvm_lower_to_jar`, whose contract is in
// `EcoNativeAPI.h`. The compiling is done by `eco::jvm::lowerFileToJar`
// (EcoJvmDriver.h), which `eco-jvmc` calls too.
//
// What is left to do here is to turn a call with C strings into a `JarJob`, and
// the `JarJobReport` back into a result code and text. Two choices are made on
// the way. MLIR's diagnostics are collected instead of printed, so that those the
// driver adds to its errors reach the caller's buffer. The other choice is which
// runtime jar to use. That jar holds the Java runtime and the kernels, which are
// the Java methods that implement Elm's kernel functions. The compiled Elm
// program needs both in order to run. `JarJob` lets a caller name no runtime jar,
// but this function always needs one: if there is no regular file at the path
// chosen, it fails before it reads the MLIR.
//
// Errors and warnings start with `eco-jvmc: ` although that tool is not running.
//
// `eco_native_stub.cpp` holds a weak definition of the same function, which only
// reports that jars cannot be written. The one here replaces it in a program
// whose link takes in this object file. Naming its library, `EcoJvmDriverStatic`,
// in the link is not always enough, as `EcoNativeAPI.h` explains, so the `eco`
// binary links the whole library. This file is left out of the library if the
// native backend is not built, because `eco/EcoBootConfig.h` is generated with
// that backend.
//
//===----------------------------------------------------------------------===//

#include "EcoJvmDriver.h"

#include "EcoNativeAPI.h"
#include "eco/EcoBootConfig.h"

#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#ifndef ECO_JVM_RUNTIME_JAR_BUILD_PATH
/// The path of the runtime jar in the build tree. The build defines this macro on the compiler's command line. The
/// empty string here stands for no such path.
#define ECO_JVM_RUNTIME_JAR_BUILD_PATH ""
#endif

namespace {

/// Copies `text` into `buf`, which has room for `len` bytes, cutting it short to fit and ending it with a NUL. Does
/// nothing if `buf` is null or `len` is 0.
void copyOut(const std::string &text, char *buf, size_t len) {
    if (buf == nullptr || len == 0) {
        return;
    }
    size_t n = std::min(text.size(), len - 1);
    std::memcpy(buf, text.data(), n);
    buf[n] = '\0';
}

/// Returns the path of the runtime jar to use, or an empty string if no place for it is known. The file may not exist.
///
/// The path is `given` unless that is null or empty, then the value of the environment variable `ECO_JVM_RUNTIME_JAR`
/// unless that is unset or empty, and then what `eco::config::resolveFile` returns for `jvm/eco-runtime.jar`: a path
/// under `ECO_RUNTIME_DIR` or in the installation, or the one in the build tree.
std::string findRuntimeJar(const char *given) {
    if (given != nullptr && *given != '\0') {
        return given;
    }
    if (const char *env = std::getenv("ECO_JVM_RUNTIME_JAR"); env != nullptr && *env != '\0') {
        return env;
    }
    static const eco::config::RuntimeFile jar{"eco-runtime.jar", "jvm", ECO_JVM_RUNTIME_JAR_BUILD_PATH};
    return eco::config::resolveFile(jar);
}

} // namespace

extern "C" int eco_jvm_lower_to_jar(const char *mlirPath, const char *jarPath, const char *runtimeJar, char *errBuf,
                                    size_t errBufLen) {
    copyOut("", errBuf, errBufLen);
    std::string runtime = findRuntimeJar(runtimeJar);
    std::error_code ec;
    if (runtime.empty() || !std::filesystem::is_regular_file(runtime, ec)) {
        copyOut("eco-jvmc: eco-runtime.jar not found" + (runtime.empty() ? std::string() : " at " + runtime) +
                    " (set ECO_JVM_RUNTIME_JAR)",
                errBuf, errBufLen);
        return 1;
    }
    eco::jvm::JarJob job;
    job.input = mlirPath != nullptr ? mlirPath : "";
    job.output = jarPath != nullptr ? jarPath : "";
    job.bundle_runtime = runtime;
    job.capture_diagnostics = true;
    eco::jvm::JarJobReport report;
    bool ok = eco::jvm::lowerFileToJar(job, report);
    for (const std::string &w : report.warnings) {
        llvm::errs() << "eco-jvmc: warning: " << w << "\n";
    }
    if (ok) {
        return 0;
    }
    std::string text;
    for (const std::string &e : report.errors) {
        if (!text.empty()) {
            text += '\n';
        }
        text += "eco-jvmc: " + e;
    }
    copyOut(text, errBuf, errBufLen);
    return 1;
}
