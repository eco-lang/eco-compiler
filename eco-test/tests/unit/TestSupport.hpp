//===- TestSupport.hpp - Helpers of the reporter and supervisor unit tests ----===//
//
// Temporary directories under /tmp, files written through a descriptor (the reporters write to descriptors) and the
// report fixture's directory. ReportCheck.hpp reads the reports back.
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

/**
 * A fresh directory under /tmp, removed when the test ends.
 */
class TempDir {
public:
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

    const std::filesystem::path& path() const { return path_; }

private:
    static int& counter() {
        static int n = 0;
        return n;
    }
    std::filesystem::path path_;
};

/**
 * A file opened for writing (created, truncated) as a descriptor.
 */
class FdFile {
public:
    explicit FdFile(const std::filesystem::path& path)
        : fd_(::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) {}
    ~FdFile() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    FdFile(const FdFile&) = delete;
    FdFile& operator=(const FdFile&) = delete;

    int fd() const { return fd_; }

private:
    int fd_;
};

// Returns the contents of `path`, or "" when it cannot be read.
inline std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The report fixture (tests/unit/fixture), whose results eco-test-fake-worker --fixture plays.
inline std::filesystem::path fixtureDir() { return ECO_TEST_FIXTURE_DIR; }

} // namespace Elm::EcoTest::TestSupport

#endif // ECO_TEST_UNIT_TEST_SUPPORT_H
