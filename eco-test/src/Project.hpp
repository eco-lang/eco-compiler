//===- Project.hpp - The user's elm.json and the generated tests project ----===//
//
// eco cannot in general build a user's tests in the user's own project. The project's test dependencies are not
// importable in an ordinary build, and `tests` need not be one of the project's source directories. eco-test therefore
// builds them in a second Elm application that it generates. This component reads the user's `elm.json` and works out
// the `elm.json` of that application.
//
// The *project* is the user's application or package, and its *root* is the directory that holds its `elm.json`. The
// *generated root* is `elm-stuff/eco-test` below that, and holds the generated application. The test modules are not
// copied there: the generated `elm.json` names the project's source directories and `tests`, if it exists, by relative
// path, followed by a `src` of its own for the generated runner.
//
// To *pin* a package is to give its exact version, as an application's `elm.json` must for each package it uses. The
// generated application's pins come from one of two places:
//   - An application has pins already. Its ordinary and test dependencies are merged, and those that were direct in
//     either set become ordinary direct dependencies, so that test modules can import them.
//   - A package has only version ranges. Its pins are those of a *scratch application*, which starts with elm/core and
//     elm/json, and to which the package's other dependencies are added with `eco install`. The installs do not look at
//     the package's ranges, so the resulting pins, the *solved* ones, are checked against the ranges afterwards.
// In both cases `eco/test`, the package the generated runner is written against, is added.
//
// Running eco and laying out the generated root are the front end's work, not this component's. Most functions here
// compute a result from their arguments. Only `findProjectRoot`, `readTextFile` and `writeIfChanged` touch the file
// system.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_PROJECT_H
#define ECO_TEST_PROJECT_H

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Elm::EcoTest {

/// A package version, `major.minor.patch`.
struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;

    /// Reads a version such as `1.2.3`. Returns nothing unless `text` is exactly three decimal numbers joined by dots,
    /// each at most 1,000,000.
    static std::optional<Version> parse(const std::string& text);

    /// Returns the text `major.minor.patch`.
    std::string toString() const;

    /// Compares by `major`, then `minor`, then `patch`.
    auto operator<=>(const Version&) const = default;
};

/// A range of package versions, as a package's `elm.json` gives for each dependency: `1.0.0 <= v < 2.0.0`.
///
/// Nothing requires `lower` to be below `upper`. If it is not, the range may contain no version.
struct Range {
    Version lower;
    bool lowerInclusive = true;
    Version upper;
    bool upperInclusive = false;

    /// Reads a range of the form `1.0.0 <= v < 2.0.0`, where each operator may be `<=` or `<`. The five parts must be
    /// separated by whitespace. Returns nothing for any other text.
    static std::optional<Range> parse(const std::string& text);

    /// Returns whether `version` lies between the bounds, counting a bound itself only if it is inclusive.
    bool contains(const Version& version) const;
};

/// The parts of an `elm.json` that eco-test reads.
///
/// `kind` says which other members have a meaning. The dependency maps go from a package's name to text, which is an
/// exact version for an application and a range for a package. The text is as the file has it, and `parseElmJson` does
/// not check that it is a version or a range.
struct ElmJson {
    /// Whether the file describes an application or a package.
    enum class Kind { Application, Package } kind = Kind::Application;
    std::string name;                                         ///< Packages only. Empty if the file has none.
    std::string version;                                      ///< Packages only. Empty if the file has none.
    std::vector<std::string> sourceDirectories;               ///< As written, or just `src` for a package.
    std::string elmVersion;                                   ///< As written: a range for a package. May be empty.

    // An application's dependencies. Of these, only `direct` can be imported from in an ordinary build.
    std::map<std::string, std::string> direct;
    std::map<std::string, std::string> indirect;
    std::map<std::string, std::string> testDirect;
    std::map<std::string, std::string> testIndirect;

    // A package's dependencies.
    std::map<std::string, std::string> packageDependencies;
    std::map<std::string, std::string> packageTestDependencies;
};

/// The name of the package that the generated runner is written against.
inline constexpr const char* kEcoTestPackage = "eco/test";
/// The name of the test framework, which the project itself must depend on.
inline constexpr const char* kTestPackage = "elm-explorations/test";

/// Reads the text of an `elm.json` into `out`. Returns false, with a message in `error`, if `text` is not a JSON
/// object, if its `type` is neither `application` nor `package`, or if another field that is needed is missing or of
/// the wrong type.
///
/// Those other fields are the dependencies and, for an application, `source-directories`. An `elm-version`, `name` or
/// `version` that is missing or not a string is left empty. On failure `out` may be unchanged, reset or partly filled.
/// On success `error` is unchanged.
bool parseElmJson(const std::string& text, ElmJson& out, std::string& error);

/// Returns the nearest directory that holds an `elm.json`, looking at `start` and then at each directory above it.
/// Returns nothing if none is found, or if `start` cannot be made absolute. The result is absolute. A relative `start`
/// is taken from the working directory, and `..` is resolved in the text of the path, without regard to symbolic links.
std::optional<std::filesystem::path> findProjectRoot(const std::filesystem::path& start);

/// Returns the generated root for the project at `root`. The directory need not exist.
std::filesystem::path generatedRootFor(const std::filesystem::path& root);

/// Returns the source directories to write in the generated `elm.json`: those that `testSourceDirectories` gives,
/// relative to the generated root `genRoot`, and then the generated application's own `src`.
///
/// `root` and `genRoot` should both be absolute. A directory with no relative path from `genRoot`, such as one on
/// another Windows drive, gives an empty string.
std::vector<std::string> generatedSourceDirectories(const ElmJson& project, const std::filesystem::path& root,
                                                    const std::filesystem::path& genRoot, bool hasTestsDir);

/// Returns the directories a test module may be in: the project's source directories, each taken from `root`, and then
/// `tests` if `hasTestsDir` is true and the project does not list it already.
///
/// `hasTestsDir` says whether `root` has a `tests` directory, which is not looked up here. The paths are absolute if
/// `root` is. They are compared as text once `.` and `..` are resolved, and `tests/`, with a slash at the end, does not
/// count as `tests`. If `hasTestsDir` is true, a project that lists it so gets the directory twice, and eco refuses an
/// application's `elm.json` that names one source directory twice.
std::vector<std::filesystem::path> testSourceDirectories(const ElmJson& project, const std::filesystem::path& root,
                                                         bool hasTestsDir);

/// Returns whether eco-test supports `version` of elm-explorations/test, which means 2.0.0 <= v < 3.0.0. An empty
/// `version` stands for a project that does not depend on the package. If the result is false, `error` says what is
/// wrong, and for an empty `version` suggests `eco-test init`.
bool checkTestFramework(const std::string& version, std::string& error);

/// Returns the version that the application `app` gives for the package `name`, or an empty string if it does not list
/// it. If several of the four dependency sets do, the first of `direct`, `indirect`, `testDirect` and `testIndirect`
/// counts.
std::string pinnedVersion(const ElmJson& app, const std::string& name);

/// Returns whether the application `app` lists every package in `required`, the packages that eco/test depends on. If
/// not, `error` names the missing ones. Versions are not compared, and eco/test itself is never reported as missing.
bool checkRequired(const ElmJson& app, const std::vector<std::string>& required, std::string& error);

/// Returns the text of the generated `elm.json` for the application `project`, with the given source directories.
///
/// The direct dependencies are `direct` and `testDirect` together, and `eco/test` at `ecoTestVersion`, which replaces
/// any version the project gives for it. The indirect ones are the rest of `indirect` and `testIndirect`. If several
/// sets list a package, its version comes from the first of `direct`, `testDirect`, `indirect` and `testIndirect`. The
/// test dependencies are empty. The Elm version is the project's, or 0.19.1 if it has none.
std::string generatedAppElmJson(const ElmJson& project, const std::vector<std::string>& sourceDirectories,
                                const std::string& ecoTestVersion);

/// Returns the text of the scratch application's `elm.json` as it is before any package is installed.
///
/// It pins only elm/core and elm/json, because eco refuses an application that lacks either. The versions are fixed,
/// and a package's ranges may exclude them, which `checkPins` finds.
std::string scratchElmJson();

/// Returns whether the scratch application `solved` pins each dependency and test dependency of `package` at a version
/// inside the package's range. If not, `error` lists each dependency for which that is not so, including one whose
/// range or pinned version cannot be read.
bool checkPins(const ElmJson& package, const ElmJson& solved, std::string& error);

/// Returns the text of the generated `elm.json` for a package, given its solved scratch application `solved`. It is
/// what `generatedAppElmJson` returns for `solved`, except that the Elm version is always 0.19.1.
std::string generatedPackageElmJson(const ElmJson& solved, const std::vector<std::string>& sourceDirectories,
                                    const std::string& ecoTestVersion);

/// Returns the contents of the file at `path`, byte for byte, or nothing if it cannot be opened.
///
/// An error while reading is not reported: the result is then the text read before it. A directory, which some systems
/// let a program open as a file, can give an empty text for that reason.
std::optional<std::string> readTextFile(const std::filesystem::path& path);

/// Makes the file at `path` hold exactly `text`, creating the directories above it if needed. `path` must have a parent
/// part. A file that already holds `text` is not touched, so its modification time stays as it was, and a tool that
/// goes by that time does not see a change.
///
/// Returns false on failure, with a message in `error`. `changed` is set to whether the file was written successfully.
/// The file is overwritten in place, so a failed write can leave it empty or cut short although `changed` is false.
bool writeIfChanged(const std::filesystem::path& path, const std::string& text, bool& changed, std::string& error);

} // namespace Elm::EcoTest

#endif // ECO_TEST_PROJECT_H
