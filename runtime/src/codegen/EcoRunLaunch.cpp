//===- EcoRunLaunch.cpp - The working `eco_native_run_jit` ----------------===//
//
// `eco run` compiles a program and then gives its process over to `eco-run`, which runs it. This file is that
// hand-over. `EcoNativeAPI.h` has the contract of its one public function, `eco_native_run_jit`.
//
// Most of the steps, and the rules for where to look for `eco-run`, what to pass to it and which files count as
// stale, are in `platform/EcoRunLaunch.hpp`, where tests can call them without linking this file. A stale file is an
// MLIR file, in the same directory as the MLIR file of the program to run, that by its name and age seems to have
// been left behind by an earlier `eco run` of the same root module. The function here deletes the stale files.
// Besides the caller's arguments, what it gives to the steps includes the environment variable `ECO_RUN`, the path of
// this executable, the paths recorded by the build, a test for executable files, and the age limit for stale files.
//
// Nothing here waits for the other threads of this process.
//
//===----------------------------------------------------------------------===//

#include "EcoNativeAPI.h"
#include "eco/EcoBootConfig.h"
#include "../platform/EcoRunLaunch.hpp"
#include "../platform/PlatformPaths.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

/// Copies `msg` into the `len` bytes at `buf`, cut short to fit and NUL-terminated, and returns `rc`. Writes nothing
/// if `buf` is null or `len` is 0.
int fail(int rc, const std::string &msg, char *buf, size_t len) {
    if (buf && len) {
        size_t n = std::min(msg.size(), len - 1);
        std::memcpy(buf, msg.data(), n);
        buf[n] = '\0';
    }
    return rc;
}

/// Returns whether `p` is a regular file, or a symbolic link to one, that this process has permission to execute. On
/// Windows the permission is not checked. A file that cannot be examined gives false.
bool isExecutableFile(const std::string &p) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec) || ec)
        return false;
#if defined(_WIN32)
    return true;
#else
    return ::access(p.c_str(), X_OK) == 0;
#endif
}

} // namespace

// The stale files are deleted only once `eco-run` has been found, so a call that returns -2 deletes nothing. A stale
// file that cannot be deleted is skipped without a report, because it does not stop the program from running.
extern "C" int eco_native_run_jit(const char *mlirPath, const char *programName, const char *cacheDir,
                                  int optLevel, const char *const *guestArgs, size_t guestArgCount,
                                  char *errBuf, size_t errBufLen) {
    using namespace eco::platform;
    if (const char *why = runUnsupportedHere())
        return fail(-3, why, errBuf, errBufLen);
    EcoRunFound found = locateEcoRun({std::getenv("ECO_RUN"), currentExecutablePath(), eco::config::ecoRunBuildPath,
                                      eco::config::ecoBuildTreeRoot},
                                     isExecutableFile);
    if (found.path.empty())
        return fail(-2, found.error, errBuf, errBufLen);

    EcoRunRequest req;
    req.mlirPath = mlirPath ? mlirPath : "";
    req.programName = programName ? programName : "";
    req.cacheDir = cacheDir ? cacheDir : "";
    ecoRunRequestLevel(optLevel, req);
    for (size_t i = 0; i < guestArgCount; ++i)
        req.guestArgs.emplace_back(guestArgs[i] ? guestArgs[i] : "");

    std::error_code ec;
    for (const auto &stale :
         staleHandOffFiles(req.mlirPath, std::filesystem::file_time_type::clock::now(), std::chrono::hours(24)))
        std::filesystem::remove(stale, ec);

    std::string err;
    const int rc = replaceProcess(ecoRunArgv(found.path, req), err);
    return fail(rc, err, errBuf, errBufLen);
}
