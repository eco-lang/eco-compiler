//===- FrontEnd.cpp - From a command line to a built runner -----------------===//

#include "FrontEnd.hpp"

#include "Generate.hpp"
#include "Project.hpp"

#include <iostream>
#include <system_error>

namespace Elm::EcoTest {

namespace fs = std::filesystem;

namespace {

/// Prints `message` to stderr as an error of eco-test.
void fail(const std::string& message) {
    std::cerr << "eco-test: " << message << "\n";
}

/// Returns `path`, taken from `cwd` if it is relative, with `.` and `..` resolved in its text. `cwd` should be
/// absolute.
fs::path absoluteFrom(const fs::path& path, const fs::path& cwd) {
    return (path.is_absolute() ? path : cwd / path).lexically_normal();
}

/// Prints to stderr that `program` is about to run with `args` in `cwd`, if `-v` was given. The arguments are joined by
/// spaces without quoting, so the line cannot always be pasted into a shell.
void showCommand(const CliOptions& options, const std::string& program, const std::vector<std::string>& args,
                 const fs::path& cwd) {
    if (options.verbosity == 0) {
        return;
    }
    std::cerr << "eco-test: in " << cwd.string() << ": " << program;
    for (const std::string& arg : args) {
        std::cerr << " " << arg;
    }
    std::cerr << "\n";
}

/// Writes the captured output of a child to stderr: all of its stdout, then all of its stderr.
void replay(const ProcessResult& result) {
    std::cerr << result.out << result.err;
    std::cerr.flush();
}

/// Runs `eco` with `args` in `cwd`, waits for it, and returns whether it succeeded.
///
/// If it failed, its output is printed, followed by an error that begins with `what`, a phrase such as
/// `cannot install elm/json`. If it succeeded, its output is printed only if `-v` was given. With `-v` the command line
/// is printed first in either case.
bool runEco(const CliOptions& options, const EcoTool& eco, const std::vector<std::string>& args, const fs::path& cwd,
            const std::string& what) {
    showCommand(options, eco.program, args, cwd);
    const ProcessResult result = runCaptured(eco.program, args, cwd, ecoEnvironment(eco));
    if (!result.succeeded()) {
        replay(result);
        fail(what + ": `" + eco.program + "` " + result.describe() + ".");
        return false;
    }
    if (options.verbosity > 0) {
        replay(result);
    }
    return true;
}

/// What the build needs from the `elm.json` of the eco/test package.
struct TestPackageInfo {
    std::string version;
    std::vector<std::string> dependencies;  ///< The names only. Test dependencies are not among them.
};

/// Reads the `elm.json` in `package`, the directory of the eco/test package, into `out`. Returns false, with a message
/// in `error` and `out` unchanged, if there is none that can be opened or it does not describe a package. `out` should
/// be newly made, since the dependencies are added to those it has, and `error` should be empty, since text already in
/// it can end up in the message.
bool readTestPackage(const fs::path& package, TestPackageInfo& out, std::string& error) {
    const std::optional<std::string> text = readTextFile(package / "elm.json");
    if (!text) {
        error = "the eco/test package has no elm.json at " + (package / "elm.json").string();
        return false;
    }
    ElmJson json;
    if (!parseElmJson(*text, json, error) || json.kind != ElmJson::Kind::Package) {
        error = "the eco/test package's elm.json (" + (package / "elm.json").string() +
                ") is not a package description" + (error.empty() ? "" : ": " + error);
        return false;
    }
    out.version = json.version;
    for (const auto& [name, range] : json.packageDependencies) {
        out.dependencies.push_back(name);
    }
    return true;
}

/// Chooses an exact version for each dependency and test dependency of the package `project`, and sets `solved` to the
/// application that pins them. Returns false after printing why it failed, and `solved` may then have changed. The
/// versions are not compared with the package's ranges here.
///
/// The application is made in the directory `solve` of the generated root `genRoot`. It starts with fixed versions of
/// elm/core and elm/json, and `eco install` is run for each other dependency in turn. Once all are installed,
/// `projectText`, the text of the package's `elm.json`, is saved beside it. If the next call has the same text, it
/// reads the application back, if it still can, and installs nothing. A call with another text discards the application
/// and starts again. Of the inputs, only that text is compared, so a change in another, such as the `eco` used, does
/// not lead to a new choice. This holds even for versions that the caller then rejects, because they are saved before
/// the caller checks them.
bool solvePackage(const CliOptions& options, const EcoTool& eco, const std::string& projectText,
                  const ElmJson& project, const fs::path& genRoot, ElmJson& solved) {
    const fs::path solveDir = genRoot / "solve";
    const fs::path stamp = solveDir / "package-elm.json";
    std::string error;
    if (const std::optional<std::string> previous = readTextFile(stamp); previous && *previous == projectText) {
        if (const std::optional<std::string> pins = readTextFile(solveDir / "elm.json");
            pins && parseElmJson(*pins, solved, error)) {
            return true;
        }
    }
    std::error_code ec;
    // Removed first, so that a run that fails halfway does not leave a stamp beside an incomplete application.
    fs::remove(stamp, ec);
    bool changed = false;
    // A fresh scratch application each time, so that pins of removed dependencies do not linger.
    fs::remove(solveDir / "elm.json", ec);
    if (!writeIfChanged(solveDir / "elm.json", scratchElmJson(), changed, error)) {
        fail(error);
        return false;
    }
    fs::create_directories(solveDir / "src", ec);
    std::vector<std::string> names;
    for (const auto* set : {&project.packageDependencies, &project.packageTestDependencies}) {
        for (const auto& [name, range] : *set) {
            // The scratch application starts with these two.
            if (name != "elm/core" && name != "elm/json") {
                names.push_back(name);
            }
        }
    }
    for (const std::string& name : names) {
        if (!runEco(options, eco, installArgs(name, false), solveDir, "cannot install " + name)) {
            return false;
        }
    }
    const std::optional<std::string> pins = readTextFile(solveDir / "elm.json");
    if (!pins || !parseElmJson(*pins, solved, error)) {
        fail("cannot read the pinned dependencies in " + (solveDir / "elm.json").string() + ": " + error);
        return false;
    }
    if (!writeIfChanged(stamp, projectText, changed, error)) {
        fail(error);
        return false;
    }
    return true;
}

} // namespace

// ========== Locating eco and eco/test ==========

std::string findEco(const CliOptions& options, const FrontEndContext& context) {
    std::error_code ec;
    if (options.compiler) {
        const fs::path given = *options.compiler;
        if (given.has_parent_path()) {
            return absoluteFrom(given, context.cwd).string();
        }
        return *options.compiler;
    }
    if (const std::optional<std::string> env = context.getenv("ECO"); env && !env->empty()) {
        const fs::path given = *env;
        return given.has_parent_path() ? absoluteFrom(given, context.cwd).string() : *env;
    }
#if defined(_WIN32)
    const char* const exeName = "eco.exe";
#else
    const char* const exeName = "eco";
#endif
    if (!context.exeDir.empty() && fs::is_regular_file(context.exeDir / exeName, ec)) {
        return (context.exeDir / exeName).string();
    }
#if defined(ECO_TEST_DEV_ECO)
    if (fs::is_regular_file(fs::path(ECO_TEST_DEV_ECO), ec)) {
        return ECO_TEST_DEV_ECO;
    }
#endif
    return "eco";
}

bool findTestPackage(const FrontEndContext& context, fs::path& out, std::string& error) {
    std::vector<fs::path> candidates;
    if (const std::optional<std::string> env = context.getenv("ECO_TEST_PACKAGE"); env && !env->empty()) {
        candidates.push_back(absoluteFrom(*env, context.cwd));
    } else {
        if (!context.exeDir.empty()) {
            candidates.push_back((context.exeDir / ".." / "share" / "eco" / "test" / "package").lexically_normal());
        }
#if defined(ECO_TEST_DEV_PACKAGE)
        candidates.push_back(fs::path(ECO_TEST_DEV_PACKAGE).lexically_normal());
#endif
    }
    std::error_code ec;
    for (const fs::path& candidate : candidates) {
        if (fs::is_regular_file(candidate / "elm.json", ec)) {
            out = candidate;
            return true;
        }
    }
    error = "the eco/test package was not found (looked for elm.json in";
    for (size_t i = 0; i < candidates.size(); ++i) {
        error += (i == 0 ? " " : ", ") + candidates[i].string();
    }
    error += "); set ECO_TEST_PACKAGE to its directory";
    return false;
}

EcoTool makeEcoTool(const CliOptions& options, const FrontEndContext& context, const fs::path& package) {
    EcoTool eco;
    eco.program = findEco(options, context);
    if (options.elmHome) {
        eco.ecoHome = absoluteFrom(*options.elmHome, context.cwd).string();
    }
    eco.testPackage = package;
    for (const std::string& value : options.localPackages) {
        eco.localPackages.push_back(absoluteLocalPackage(value, context.cwd));
    }
    return eco;
}

// ========== Building the tests ==========

int buildTests(const CliOptions& options, const EcoTool& eco, const FrontEndContext& context, BuiltTests& out) {
    std::error_code ec;
    std::string error;

    const std::optional<fs::path> root = findProjectRoot(absoluteFrom(options.project, context.cwd));
    if (!root) {
        fail("I didn't find any elm.json. Are you in an Elm project?");
        return 1;
    }
    const std::optional<std::string> projectText = readTextFile(*root / "elm.json");
    ElmJson project;
    if (!projectText || !parseElmJson(*projectText, project, error)) {
        fail((*root / "elm.json").string() + ": " + (projectText ? error : "cannot be read"));
        return 1;
    }
    const fs::path genRoot = generatedRootFor(*root);
    const bool hasTestsDir = fs::is_directory(*root / "tests", ec);

    TestPackageInfo testPackage;
    if (!readTestPackage(eco.testPackage, testPackage, error)) {
        fail(error);
        return 1;
    }

    const std::vector<std::string> sourceDirs = generatedSourceDirectories(project, *root, genRoot, hasTestsDir);
    std::string elmJson;
    if (project.kind == ElmJson::Kind::Application) {
        // An indirect dependency does not count, as the test modules could not import it.
        const bool listed = project.direct.count(kTestPackage) > 0 || project.testDirect.count(kTestPackage) > 0;
        if (!checkTestFramework(listed ? pinnedVersion(project, kTestPackage) : "", error) ||
            !checkRequired(project, testPackage.dependencies, error)) {
            fail(error);
            return 1;
        }
        elmJson = generatedAppElmJson(project, sourceDirs, testPackage.version);
    } else {
        const bool listed = project.packageDependencies.count(kTestPackage) > 0 ||
                            project.packageTestDependencies.count(kTestPackage) > 0;
        if (!listed) {
            // Called for its message: an empty version always fails.
            checkTestFramework("", error);
            fail(error);
            return 1;
        }
        ElmJson solved;
        if (!solvePackage(options, eco, *projectText, project, genRoot, solved)) {
            return 1;
        }
        if (!checkPins(project, solved, error) || !checkTestFramework(pinnedVersion(solved, kTestPackage), error) ||
            !checkRequired(solved, testPackage.dependencies, error)) {
            fail(error);
            return 1;
        }
        elmJson = generatedPackageElmJson(solved, sourceDirs, testPackage.version);
    }
    bool changed = false;
    if (!writeIfChanged(genRoot / "elm.json", elmJson, changed, error)) {
        fail(error);
        return 1;
    }
    // `eco` refuses an application with a source directory that does not exist, and the query below runs before
    // `Runner.elm` is written to this one.
    fs::create_directories(genRoot / "src", ec);

    std::vector<TestFile> files;
    if (!collectTestFiles(*root, context.cwd, testSourceDirectories(project, *root, hasTestsDir), options.testArgs,
                          files, error)) {
        std::cerr << error << "\n";
        return 1;
    }

    std::vector<fs::path> paths;
    for (const TestFile& file : files) {
        paths.push_back(file.path);
    }
    // Without this, a file left by an earlier build would hide that this `eco` did not write one.
    fs::remove(genRoot / kExposedTypesFile, ec);
    if (!runEco(options, eco, queryArgs(eco, paths, options.report), genRoot, "the tests do not compile")) {
        return 1;
    }
    const std::optional<std::string> exposed = readTextFile(genRoot / kExposedTypesFile);
    std::vector<ExposedTest> tests;
    if (!exposed) {
        fail("eco did not write " + (genRoot / kExposedTypesFile).string() +
             ": is it an eco without `make --exposed-types`?");
        return 1;
    }
    if (!classifyExposed(*exposed, tests, error)) {
        fail(error);
        return 1;
    }

    if (!writeIfChanged(genRoot / "src" / "Runner.elm", renderRunner(tests), changed, error)) {
        fail(error);
        return 1;
    }
    fs::create_directories(genRoot / "bin", ec);
    if (!runEco(options, eco, runnerBuildArgs(eco, options.target, options.report), genRoot,
                "the test runner does not compile")) {
        return 1;
    }

    out.projectRoot = *root;
    out.generatedRoot = genRoot;
    out.runner = (genRoot / runnerOutput(options.target)).lexically_normal();
    out.files = std::move(files);
    out.tests = std::move(tests);
    return 0;
}

RunConfig makeRunConfig(const CliOptions& options, const BuiltTests& built, const FrontEndContext& context,
                        const std::string& stamp) {
    RunConfig config;
    config.generatedRoot = built.generatedRoot;
    config.runner = built.runner;
    config.resultsDir = options.resultsDir ? absoluteFrom(*options.resultsDir, context.cwd)
                                           : built.generatedRoot / "results" / stamp;
    config.target = options.target;
    config.seed = options.seed;
    config.fuzz = options.fuzz;
    config.workers = options.workers;
    config.filter = options.filter;
    config.report = options.report;
    config.verbosity = options.verbosity;
    config.recordAll = options.recordAll;
    config.keepResults = options.keepResults;
    config.timeoutSeconds = options.timeoutSeconds;
    config.onlyIds = options.onlyIds;
    config.globs = options.testArgs;
    for (const TestFile& file : built.files) {
        config.paths.push_back(file.path.string());
    }
    return config;
}

// ========== init ==========

int runInit(const CliOptions& options, const EcoTool& eco, const FrontEndContext& context) {
    const std::optional<fs::path> root = findProjectRoot(absoluteFrom(options.project, context.cwd));
    if (!root) {
        fail("I didn't find any elm.json. Are you in an Elm project?");
        return 1;
    }
    const std::vector<std::string> args = installArgs(kTestPackage, true);
    showCommand(options, eco.program, args, *root);
    const ProcessResult result = runInherited(eco.program, args, *root, ecoEnvironment(eco));
    if (!result.succeeded()) {
        fail("`" + eco.program + " install --test --yes " + kTestPackage + "` " + result.describe() + ".");
        return 1;
    }
    const fs::path tests = *root / "tests" / "Tests.elm";
    std::error_code ec;
    if (fs::exists(tests, ec)) {
        std::cerr << "eco-test: " << tests.string() << " already exists; it is left as it is.\n";
        return 0;
    }
    bool changed = false;
    std::string error;
    if (!writeIfChanged(tests, initialTestsModule(), changed, error)) {
        fail(error);
        return 1;
    }
    std::cout << "Created " << tests.string() << ". Run the tests with `eco test`.\n";
    return 0;
}

// ========== --watch ==========

std::vector<fs::path> watchRoots(const CliOptions& options, const FrontEndContext& context) {
    const std::optional<fs::path> root = findProjectRoot(absoluteFrom(options.project, context.cwd));
    if (!root) {
        return {context.cwd};
    }
    std::vector<fs::path> roots = {*root / "elm.json"};
    ElmJson project;
    std::string error;
    if (const std::optional<std::string> text = readTextFile(*root / "elm.json");
        text && parseElmJson(*text, project, error)) {
        for (const std::string& dir : project.sourceDirectories) {
            roots.push_back((*root / dir).lexically_normal());
        }
    }
    roots.push_back(*root / "tests");
    return roots;
}

} // namespace Elm::EcoTest
