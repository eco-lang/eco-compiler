//===- Compile.cpp - Running eco ----------------------------------------------===//

#include "Compile.hpp"

#include "Project.hpp"
#include "platform/Spawn.hpp"

#include <cerrno>
#include <cstring>
#include <thread>

// `ECO_TEST_READ` and `ECO_TEST_CLOSE` name the platform's functions that read from and close a file descriptor.
#if defined(_WIN32)
#include <io.h>
#define ECO_TEST_READ _read
#define ECO_TEST_CLOSE _close
#else
#include <unistd.h>
#define ECO_TEST_READ ::read
#define ECO_TEST_CLOSE ::close
#endif

namespace Elm::EcoTest {

namespace fs = std::filesystem;
using platform::ChildExit;
using platform::SpawnedChild;
using platform::SpawnSpec;
using platform::StdioMode;

namespace {

/// Appends what can be read from `fd` to `out`, until its end or a read error, and closes it. Does nothing if `fd` is
/// negative, which stands for a stream that is not there.
void drain(int fd, std::string& out) {
    if (fd < 0) {
        return;
    }
    char buffer[16384];
    for (;;) {
        const auto n = ECO_TEST_READ(fd, buffer, sizeof buffer);
        if (n > 0) {
            out.append(buffer, static_cast<size_t>(n));
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    ECO_TEST_CLOSE(fd);
}

/// Returns the description of a child that runs `program` with `args` in `cwd`, without a shell, in this process's
/// environment with `env` merged into it. `cwd` must not be empty.
SpawnSpec makeSpec(const std::string& program, const std::vector<std::string>& args, const fs::path& cwd,
                   const std::vector<std::pair<std::string, std::string>>& env) {
    SpawnSpec spec;
    spec.program = program;
    spec.args = args;
    spec.shellKind = platform::kShellNone;
    spec.inheritCwd = false;
    spec.cwd = cwd.string();
    spec.envMode = env.empty() ? platform::kEnvInherit : platform::kEnvMerge;
    spec.env = env;
    return spec;
}

/// Copies how the child ended from `exit` into `result`.
void recordExit(const ChildExit& exit, ProcessResult& result) {
    result.exited = exit.exited;
    result.exitCode = exit.code;
    result.signaled = exit.signaled;
    result.signal = exit.signal;
}

} // namespace

std::string ProcessResult::describe() const {
    if (!started) {
        return "could not be started (" + startError + ")";
    }
    if (exited) {
        return "exited with code " + std::to_string(exitCode);
    }
    if (signaled) {
        return "was killed by signal " + std::to_string(signal);
    }
    return "ended in an unknown way";
}

ProcessResult runCaptured(const std::string& program, const std::vector<std::string>& args, const fs::path& cwd,
                          const std::vector<std::pair<std::string, std::string>>& env) {
    ProcessResult result;
    SpawnedChild child = platform::spawnChild(makeSpec(program, args, cwd, env), StdioMode::RunPipes, false);
    if (child.err != 0) {
        result.startError = std::strerror(child.err);
        return result;
    }
    result.started = true;
    // The two pipes are read at the same time. If they were read one after the other, a child that filled the second
    // pipe would block, and never close the first.
    std::thread errReader([&] { drain(child.stderrFd, result.err); });
    drain(child.stdoutFd, result.out);
    errReader.join();
    recordExit(platform::waitChild(child), result);
    platform::releaseChild(child);
    return result;
}

ProcessResult runInherited(const std::string& program, const std::vector<std::string>& args, const fs::path& cwd,
                           const std::vector<std::pair<std::string, std::string>>& env) {
    ProcessResult result;
    SpawnedChild child = platform::spawnChild(makeSpec(program, args, cwd, env), StdioMode::Inherit, false);
    if (child.err != 0) {
        result.startError = std::strerror(child.err);
        return result;
    }
    result.started = true;
    recordExit(platform::waitChild(child), result);
    platform::releaseChild(child);
    return result;
}

std::vector<std::pair<std::string, std::string>> ecoEnvironment(const EcoTool& eco) {
    std::vector<std::pair<std::string, std::string>> env;
    if (eco.ecoHome) {
        env.emplace_back("ECO_HOME", *eco.ecoHome);
    }
    return env;
}

std::vector<std::string> localPackageArgs(const EcoTool& eco) {
    std::vector<std::string> args;
    args.push_back("--local-package=" + std::string(kEcoTestPackage) + "=" + eco.testPackage.string());
    for (const std::string& value : eco.localPackages) {
        args.push_back("--local-package=" + value);
    }
    return args;
}

std::vector<std::string> queryArgs(const EcoTool& eco, const std::vector<fs::path>& testFiles,
                                   RunConfig::Report report) {
    // `eco` itself recognises the name `/dev/null` and writes no output, so this works on Windows too.
    std::vector<std::string> args = {"make", "--output=/dev/null", std::string("--builddir=") + kQueryBuildDir,
                                     std::string("--exposed-types=") + kExposedTypesFile};
    if (report == RunConfig::Report::Json) {
        args.push_back("--report=json");
    }
    for (const std::string& arg : localPackageArgs(eco)) {
        args.push_back(arg);
    }
    for (const fs::path& file : testFiles) {
        args.push_back(file.string());
    }
    return args;
}

std::string runnerOutput(RunConfig::Target target) {
    switch (target) {
        case RunConfig::Target::Native:
            return "bin/runner";
        case RunConfig::Target::Jvm:
            return "bin/runner.jar";
        case RunConfig::Target::Js:
            return "bin/runner.js";
    }
    return "bin/runner";
}

std::vector<std::string> runnerBuildArgs(const EcoTool& eco, RunConfig::Target target, RunConfig::Report report) {
    std::vector<std::string> args = {"make"};
    if (target != RunConfig::Target::Js) {
        // `eco` refuses this pair for JavaScript output. `--optimize` alone would refuse uses of `Debug`, and with
        // neither flag a native build would get `eco`'s dev settings instead of the optimized ones.
        args.push_back("--optimize");
        args.push_back("--debug");
    }
    args.push_back("--output=" + runnerOutput(target));
    if (report == RunConfig::Report::Json) {
        args.push_back("--report=json");
    }
    for (const std::string& arg : localPackageArgs(eco)) {
        args.push_back(arg);
    }
    args.push_back("src/Runner.elm");
    return args;
}

std::vector<std::string> installArgs(const std::string& package, bool asTest) {
    std::vector<std::string> args = {"install"};
    if (asTest) {
        args.push_back("--test");
    }
    args.push_back("--yes");
    args.push_back(package);
    return args;
}

std::string absoluteLocalPackage(const std::string& value, const fs::path& cwd) {
    const size_t eq = value.find('=');
    if (eq == std::string::npos) {
        return value;
    }
    const fs::path path = value.substr(eq + 1);
    const fs::path absolute = path.is_absolute() ? path : (cwd / path);
    return value.substr(0, eq + 1) + absolute.lexically_normal().string();
}

} // namespace Elm::EcoTest
