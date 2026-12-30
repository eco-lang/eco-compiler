//===- Discover.hpp - Test files, module names and the exposed tests -------===//
//
// An Elm project has no list of its tests, so eco-test has to find them. This component decides which files are test
// modules, and which of the values those modules expose are tests.
//
// The two questions are answered from different sources. The files come from the command line and the file system:
// they are the files the arguments name, or those under the project's `tests` directory when there are no arguments. A
// file's module name comes from its path alone, relative to the source directory that holds it. The file is not opened,
// so its `module` line is not compared with that name.
//
// Whether a value is a test depends on its type, which only the compiler knows. `eco make --exposed-types` writes it to
// a file, called `exposed.json` here. For each value, that file has a list named `head`, which can name the value's
// type. If the type is an alias, the type it stands for may follow: for `suite : Test` the list is `Test.Test`, then
// `Test.Internal.Test`. Each is given with the package and module that define it, so a type of the project's own that
// is called `Test` is not mistaken for a test. There are two sorts of test:
//
//   - a *plain* test has `Test.Test` or `Test.Internal.Test` of `elm-explorations/test` in its `head`. The first is an
//     alias of the second, and a value without an annotation may have only the second;
//   - an *indexed* suite has `Test.Indexed.IndexedSuite` of `eco/test`. It makes its tests from their numbers.
//
// Of the functions here, only `collectTestFiles` reads the file system.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_DISCOVER_H
#define ECO_TEST_DISCOVER_H

#include <filesystem>
#include <string>
#include <vector>

namespace Elm::EcoTest {

/// A test module: the file it is in and the name it must have.
struct TestFile {
    std::filesystem::path path;  ///< Absolute and lexically normal. Links are not resolved.
    std::string moduleName;      ///< With dots, as in `Foo.BarTest`.
};

/// An exposed value that is a test.
struct ExposedTest {
    /// The two sorts of test, which the file comment describes. `Plain` is a `Test` and `Indexed` an `IndexedSuite`.
    enum class Kind { Plain, Indexed } kind = Kind::Plain;
    std::string moduleName;
    std::string name;  ///< The value's name in its module, not the text that describes the test.
};

/// The version of the `exposed.json` format that `classifyExposed` reads. It refuses any other.
inline constexpr int kExposedTypesVersion = 1;

/// Sets `out` to the test files, sorted by path and with each path once, and returns whether that succeeded.
///
/// With no `args`, the files are the `.elm` files at any depth under `<root>/tests`. Otherwise each argument, which is
/// relative to `cwd` unless it is absolute, is one of these:
///
///   - a file, which must be an `.elm` file;
///   - a directory, which stands for the `.elm` files at any depth under it;
///   - a glob, if it contains `*`, `?` or `[`. It is matched one path component at a time, as `globComponentMatches`
///     describes, except that a component `**` stands for any number of directories, none included. A glob selects only
///     `.elm` files: a directory that matches is not searched, so `tests/**` finds nothing and `tests/**/*.elm` is
///     needed. The components of `cwd` are matched as part of a relative glob, so a `[` in one is not taken literally.
///
/// Links to directories are followed. The search of a directory skips the directories named `elm-stuff` below it; `**`
/// does not. What cannot be listed is left out without an error. If the cause is not a refused permission, other files
/// that the same search would have found may be left out too.
///
/// `root` and `cwd` must be absolute, and `sourceDirs` must be as `moduleNameFor` requires.
///
/// It fails if no file is found, if an argument names an existing file that is not an `.elm` file, if a file has no
/// module name, or if two files have the same one. `error` then says why. An argument that finds nothing is not an
/// error if another finds a file. After a failure the contents of `out` are unspecified.
bool collectTestFiles(const std::filesystem::path& root, const std::filesystem::path& cwd,
                      const std::vector<std::filesystem::path>& sourceDirs, const std::vector<std::string>& args,
                      std::vector<TestFile>& out, std::string& error);

/// Sets `out` to the module name that `file`'s path gives it, and returns whether it has one.
///
/// The name is the path relative to the directory in `sourceDirs` that holds the file, without the extension and with
/// dots between the parts. If several directories hold it, the deepest is used. Only the paths are compared, so
/// `file` must be absolute and lexically normal, and `sourceDirs` must be absolute. Except for the file system's own
/// root, no source directory may have a lexically normal form that ends in a separator, as those of `/p/src/`,
/// `/p/src/.` and `/p/src/lib/..` do. With such a directory, a file may be refused or the deepest directory may not
/// be the one used.
///
/// It fails if no source directory holds the file, or if a part of the name is not an ASCII capital letter followed by
/// ASCII letters, digits and `_`. `error` then says why, and `out` is unchanged.
bool moduleNameFor(const std::filesystem::path& file, const std::vector<std::filesystem::path>& sourceDirs,
                   std::string& out, std::string& error);

/// Returns whether all the module names in `files` differ. If two are the same, `error` gives the module and both
/// paths.
bool checkDistinctModules(const std::vector<TestFile>& files, std::string& error);

/// Returns whether the whole of `name`, one component of a path, matches the glob `pattern`.
///
/// `*` matches any text, even none, and `?` any one byte. `[abc]` and `[a-z]` match one byte that is listed or in the
/// range, and `[!a]` or `[^a]` one that is not. A `]` that comes first in the set, after any `!` or `^`, does not close
/// it, and a `[` that is never closed matches nothing. Other characters match themselves, and there is no escape
/// character: `[*]` matches a star. `**` has no special meaning here.
///
/// Case matters, and a leading dot in `name` is matched like any other byte. A character outside ASCII is several bytes
/// in UTF-8, so one `?` does not match it.
bool globComponentMatches(const std::string& pattern, const std::string& name);

/// Sets `out` to the values that are tests according to `json`, the text of an `exposed.json`, sorted by module and
/// then by name. Returns whether the text could be read.
///
/// Values of other types are left out, so `out` may be empty after a success. A value whose `head` has both sorts of
/// type is `Indexed`.
///
/// It fails if the text is not JSON, if its version is not `kExposedTypesVersion`, or if a part that is needed is
/// missing or has the wrong type. `error` then says why, and the contents of `out` are unspecified. An entry of a
/// `head` that is not understood is not an error; it only does not count as a test type.
bool classifyExposed(const std::string& json, std::vector<ExposedTest>& out, std::string& error);

} // namespace Elm::EcoTest

#endif // ECO_TEST_DISCOVER_H
