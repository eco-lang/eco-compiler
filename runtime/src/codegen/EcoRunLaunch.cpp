//===- EcoRunLaunch.cpp - eco_native_run_jit, the hand-over of `eco run` ---===//
//
// The C ABI body behind the kernel `Eco.NativeDriver.runJit` (plans/eco-run-jit-09-cli.md,
// invariant ExecHandOver; contract in EcoNativeAPI.h). It finds eco-run, builds its command line,
// removes stale hand-off files of the same root and replaces this process with eco-run; every
// decision is a helper of platform/EcoRunLaunch.hpp, where the unit tests reach it.
//
// Why it is safe to replace the process here: `Terminal.Make.run` calls the kernel after every
// other step of `eco run` has finished, the background cache writes (BackgroundWriter.withScope
// waits for them) and the --stats report included, and every Elm write is on its descriptor when
// the write's task completes. Threads, the heap and every close-on-exec descriptor go with the
// exec; the environment, working directory, descriptors 0-2 and the pid carry over to eco-run,
// so signals, the terminal and the exit status are those of one process. The signal mask is
// emptied and SIGPIPE set to SIG_DFL because those are the pieces of signal state eco changed
// itself; eco-run's own start-up ignores SIGPIPE again, as a native executable does.
//
// The build-tree path is used only when this executable lies inside that build tree, so an
// installed eco never starts a path baked in on the build machine (index 3.4).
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

// Writes `msg` into `buf` (truncated to `len - 1` bytes, NUL-terminated) when there is one, and
// returns `rc`.
int fail(int rc, const std::string &msg, char *buf, size_t len) {
    if (buf && len) {
        size_t n = std::min(msg.size(), len - 1);
        std::memcpy(buf, msg.data(), n);
        buf[n] = '\0';
    }
    return rc;
}

// A regular file that this process may execute (Windows: any regular file).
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
