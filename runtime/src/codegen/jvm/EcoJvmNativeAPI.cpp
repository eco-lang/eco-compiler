//===- EcoJvmNativeAPI.cpp - C entry of the in-process JVM lowering ---------===//
//
// The strong definition of `eco_jvm_lower_to_jar` (EcoNativeAPI.h), linked
// into the unified `eco` from EcoJvmDriverStatic, which replaces the weak
// stand-in of eco_native_stub.cpp (plans/jvm-phase2-08-driver.md item 3).
//
// It finds the runtime jar to bundle as every host does (docs/jvm-backend.md
// "eco make --output=x.jar"): the argument when non-empty, else the
// environment variable ECO_JVM_RUNTIME_JAR, else `eco::config::resolveFile`
// of `eco-runtime.jar` in subdirectory `jvm` (ECO_RUNTIME_DIR, then
// `<exe>/../lib/eco-runtime/jvm/eco-runtime.jar`, then the build tree's jar).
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
#define ECO_JVM_RUNTIME_JAR_BUILD_PATH ""
#endif

namespace {

// Copies `text` into `buf` (capacity `len`), truncated and always NUL-terminated when len > 0.
void copyOut(const std::string &text, char *buf, size_t len) {
    if (buf == nullptr || len == 0) {
        return;
    }
    size_t n = std::min(text.size(), len - 1);
    std::memcpy(buf, text.data(), n);
    buf[n] = '\0';
}

// The runtime jar to bundle, as the file comment says; empty when none is configured.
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
