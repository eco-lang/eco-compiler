// Focused C ABI validation tests. Valid requests use a guaranteed-missing input,
// so this executable never lowers MLIR or invokes a linker.
#include "EcoNativeAPI.h"
#include "EcoSplit.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {

/** Captures one C ABI result together with its diagnostic. */
struct Result {
    int status; // The configured bridge result.
    std::string diagnostic; // The standard-error bytes emitted by the bridge.
};

int failures = 0;

void report(bool passed, const std::string &name, const std::string &detail = "") {
    std::printf("%s %s%s%s\n", passed ? "PASS" : "FAIL", name.c_str(),
                detail.empty() ? "" : ": ", detail.c_str());
    if (!passed)
        ++failures;
}

Result invoke(const char *json, const char *input, const char *output,
              const char *root = nullptr) {
    llvm::errs().flush();
    std::fflush(stderr);
    FILE *capture = std::tmpfile();
    int saved = dup(STDERR_FILENO);
    if (!capture || saved < 0 || dup2(fileno(capture), STDERR_FILENO) < 0) {
        if (capture)
            std::fclose(capture);
        if (saved >= 0)
            close(saved);
        report(false, "Capture native diagnostics");
        return {0, ""};
    }
    int status = eco_native_lower_and_link_configured(json, input, output, root);
    llvm::errs().flush();
    std::fflush(stderr);
    if (dup2(saved, STDERR_FILENO) < 0)
        report(false, "Restore standard error");
    close(saved);
    std::rewind(capture);
    std::string diagnostic;
    char buffer[1024];
    while (size_t count = std::fread(buffer, 1, sizeof(buffer), capture))
        diagnostic.append(buffer, count);
    std::fclose(capture);
    return {status, std::move(diagnostic)};
}

void expectRejected(const std::string &name, const std::string &json,
                    const std::string &input, const std::string &output) {
    Result result = invoke(json.c_str(), input.c_str(), output.c_str());
    bool rejected = result.diagnostic.find("native option") != std::string::npos;
    report(result.status < 0 && rejected, name, result.diagnostic);
}

} // namespace

int main() {
    const eco::EcoBackendOptions defaults;
    auto manifestHash = [](const eco::EcoBackendOptions &options) {
        return eco::computeBackendManifestHash("module {}", false, 0, 0, 1, true, options);
    };
    const std::string baseline = manifestHash(defaults);
    report(!baseline.empty(), "Backend manifest has a producer/content fingerprint");
    auto expectSemanticChange = [&](const char *name, const eco::EcoBackendOptions &options) {
        report(manifestHash(options) != baseline, std::string("Manifest stamps semantic option: ") + name);
    };
    auto changed = defaults;
    changed.splitMinFunctions += 1;
    expectSemanticChange("splitMinFunctions", changed);
    changed = defaults;
    changed.splitLpt = !changed.splitLpt;
    expectSemanticChange("splitLpt", changed);
    changed = defaults;
    changed.splitKeepLeafCapCopies = !changed.splitKeepLeafCapCopies;
    expectSemanticChange("splitKeepLeafCapCopies", changed);
    changed = defaults;
    changed.splitImportLeafMaxOps += 1;
    expectSemanticChange("splitImportLeafMaxOps", changed);
    changed = defaults;
    changed.splitSoloInlineThreshold += 1;
    expectSemanticChange("splitSoloInlineThreshold", changed);
    changed = defaults;
    changed.cache.enabled = !changed.cache.enabled;
    report(manifestHash(changed) == baseline, "Manifest excludes cache enabled storage policy");
    changed = defaults;
    changed.cache.directory = "unused-manifest-storage-location";
    report(manifestHash(changed) == baseline, "Manifest excludes cache directory storage policy");
    changed = defaults;
    changed.cache.maxBytes += 1;
    report(manifestHash(changed) == baseline, "Manifest excludes cache byte-budget storage policy");

    llvm::SmallString<256> directory;
    if (auto error = llvm::sys::fs::createUniqueDirectory("eco-native-options-test", directory)) {
        std::fprintf(stderr, "Cannot create test directory: %s\n", error.message().c_str());
        return 1;
    }
    llvm::SmallString<256> inputPath(directory);
    llvm::SmallString<256> outputPath(directory);
    llvm::sys::path::append(inputPath, "missing-input.mlir");
    llvm::sys::path::append(outputPath, "must-not-exist.o");
    const std::string input = std::string(inputPath);
    const std::string output = std::string(outputPath);

    for (const char *json : {"", "{", "{\"version\":1,}", "null", "[]", "true", "1"})
        expectRejected(std::string("Reject malformed or non-object JSON: ") + json,
                       json, input, output);
    for (const char *version : {"null", "false", "true", "\"1\"", "0", "2", "-1", "1.5"})
        expectRejected(std::string("Reject unsupported or wrong-type version: ") + version,
                       std::string("{\"version\":") + version + "}", input, output);
    expectRejected("Require schema version", "{}", input, output);

    for (const char *field : {"cacheEnabled", "splitLpt", "splitKeepLeafCapCopies", "darwinUseClang"}) {
        for (const char *value : {"null", "0", "1", "\"true\"", "[]", "{}"})
            expectRejected(std::string("Require boolean ") + field + " = " + value,
                           std::string("{\"version\":1,\"") + field + "\":" + value + "}",
                           input, output);
    }
    const std::vector<std::pair<std::string, std::string>> numbers = {
        {"optLevel", "4"}, {"parallelOpt", "3"}, {"splitCodegen", "4294967296"},
        {"cacheMaxBytes", "9223372036854775808"}, {"splitMinFunctions", "4294967296"},
        {"splitImportLeafMaxOps", "4294967296"}, {"splitSoloInlineThreshold", "4294967296"}
    };
    for (const auto &[field, aboveMaximum] : numbers) {
        for (const std::string &value : std::vector<std::string>{
                 "null", "true", "\"1\"", "1.5", "-1", "[]", "{}", aboveMaximum})
            expectRejected("Require bounded integer " + field + " = " + value,
                           "{\"version\":1,\"" + field + "\":" + value + "}", input, output);
    }
    for (const char *value : {"null", "false", "1", "[]", "{}"})
        expectRejected(std::string("Require string cacheDirectory = ") + value,
                       std::string("{\"version\":1,\"cacheDirectory\":") + value + "}", input, output);
    for (const char *value : {"null", "false", "1", "\"arg\"", "{}", "[1]", "[null]",
                             "[\"ok\",false]", "[\"embedded\\u0000nul\"]"})
        expectRejected(std::string("Require NUL-free string-array guestArgs = ") + value,
                       std::string("{\"version\":1,\"guestArgs\":") + value + "}", input, output);

    for (const char *json : {
             "{\"version\":1}",
             "{\"version\":1,\"optLevel\":0,\"parallelOpt\":0,\"splitCodegen\":0,"
             "\"cacheEnabled\":false,\"cacheDirectory\":\"\",\"cacheMaxBytes\":0,"
             "\"splitMinFunctions\":0,\"splitLpt\":false,\"splitKeepLeafCapCopies\":true,"
             "\"splitImportLeafMaxOps\":0,\"splitSoloInlineThreshold\":0,"
             "\"darwinUseClang\":false,\"guestArgs\":[]}",
             "{\"version\":1,\"optLevel\":3,\"parallelOpt\":2,\"splitCodegen\":4294967295,"
             "\"cacheEnabled\":true,\"cacheDirectory\":\"cache path\",\"cacheMaxBytes\":9223372036854775807,"
             "\"splitMinFunctions\":4294967295,\"splitLpt\":true,\"splitKeepLeafCapCopies\":false,"
             "\"splitImportLeafMaxOps\":4294967295,\"splitSoloInlineThreshold\":4294967295,"
             "\"darwinUseClang\":true,\"guestArgs\":[\"\",\"--flag\",\"two words\",\"λ\"]}"}) {
        for (const char *root : {static_cast<const char *>(nullptr), "", "Main"}) {
            Result result = invoke(json, input.c_str(), output.c_str(), root);
            report(result.status < 0 && result.diagnostic.find("missing-input.mlir") != std::string::npos &&
                       result.diagnostic.find("native option") == std::string::npos,
                   "Valid options reach input-open failure, never guest success", result.diagnostic);
        }
    }

    for (const auto &[name, result] : std::vector<std::pair<std::string, Result>>{
             {"Null options", invoke(nullptr, input.c_str(), output.c_str())},
             {"Null input", invoke("{\"version\":1}", nullptr, output.c_str())},
             {"Null output", invoke("{\"version\":1}", input.c_str(), nullptr)}})
        report(result.status < 0 && result.diagnostic.find("Missing native driver input") != std::string::npos,
               name, result.diagnostic);

    report(!llvm::sys::fs::exists(output), "Rejected requests create no output artifact");
    if (auto error = llvm::sys::fs::remove(directory))
        report(false, "Remove test directory", error.message());
    std::printf("Native options: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
