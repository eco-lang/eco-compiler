//===- TestSupport.hpp - Helpers of the reporter and supervisor unit tests ----===//
//
// eco-test's reporters write to a file descriptor, and its supervisor writes its results to files in a directory. A
// test of either needs somewhere for that output to go, and a way to look at it afterwards. This header has the pieces:
//
//   - `TempDir` is a scratch directory under /tmp that is deleted with the object.
//   - `FdFile` is a file opened for writing, whose descriptor a test hands to the code under test.
//   - `readFile` returns what was written.
//   - `fixtureDir` is the path of the report fixture, a small Elm project with one test module.
//
// A directory that cannot be created, or a file that cannot be opened, gives no error message: `TempDir` ignores the
// error, `FdFile::fd` returns -1, and `readFile` returns an empty string. ReportCheck.hpp has the functions that parse
// a report's text.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_UNIT_TEST_SUPPORT_H
#define ECO_TEST_UNIT_TEST_SUPPORT_H

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include <fcntl.h>
#include <unistd.h>

namespace Elm::EcoTest::TestSupport {

/// A scratch directory under /tmp, created by the constructor and deleted with everything in it by the destructor.
///
/// It cannot be copied or moved. An error while deleting it is ignored, and a process that ends without running the
/// destructor leaves the directory behind.
class TempDir {
public:
    /// Creates an empty directory whose name contains the process id, `name` and a number that differs for each
    /// `TempDir` of the process. `name` should not contain a slash.
    ///
    /// Anything already at that path is deleted first. Errors are ignored, so afterwards the directory may be missing,
    /// or may still hold old files. The number comes from a counter with no lock, so two threads must not create a
    /// `TempDir` at the same time.
    explicit TempDir(const std::string& name) {
        path_ = std::filesystem::path("/tmp") /
                ("eco-test-unit-" + std::to_string(::getpid()) + "-" + name + "-" + std::to_string(counter()++));
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    /// Returns the directory's absolute path. The reference is valid as long as this object.
    const std::filesystem::path& path() const { return path_; }

private:
    /// Returns the process-wide count of the directories named so far, for the constructor to use and increment. The
    /// reference is valid until the process ends.
    static int& counter() {
        static int n = 0;
        return n;
    }
    std::filesystem::path path_;
};

/// A file open for writing through a descriptor, from construction until destruction.
///
/// It cannot be copied or moved. The destructor closes the descriptor and leaves the file in place. If the file could
/// not be opened, the object holds no descriptor.
class FdFile {
public:
    /// Opens `path` for writing, creating the file if there is none and emptying it if there is. The descriptor is
    /// close-on-exec, so a program started while it is open does not inherit it under the same number.
    explicit FdFile(const std::filesystem::path& path)
        : fd_(::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) {}
    ~FdFile() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    FdFile(const FdFile&) = delete;
    FdFile& operator=(const FdFile&) = delete;

    /// Returns the descriptor, or -1 if the file could not be opened. It is closed when this object is destroyed, and
    /// the caller must not close it.
    int fd() const { return fd_; }

private:
    int fd_;
};

/// Returns the bytes of the file at `path`, or an empty string if it cannot be opened. The result does not tell a
/// missing file from an empty one.
inline std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// Returns the path of the report fixture, `eco-test/tests/unit/fixture` in the source tree the tests were built from.
///
/// It is an Elm project whose test module is `tests/FixtureTests.elm`. `eco-test-fake-worker --fixture` does not run
/// that module: it plays the results listed for it in FixtureResults.hpp.
inline std::filesystem::path fixtureDir() { return ECO_TEST_FIXTURE_DIR; }

} // namespace Elm::EcoTest::TestSupport

#endif // ECO_TEST_UNIT_TEST_SUPPORT_H
