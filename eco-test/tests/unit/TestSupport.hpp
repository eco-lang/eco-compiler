//===- TestSupport.hpp - Helpers of the reporter and supervisor unit tests ----===//
//
// Temporary directories under /tmp, files written through a descriptor (the reporters write to descriptors), the
// golden directory, and the normalisations that make eco-test's output comparable with elm-test-rs's: durations
// masked, and eco-test's deliberate differences (the banner's tool name, JUnit's suite name) turned back.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_UNIT_TEST_SUPPORT_H
#define ECO_TEST_UNIT_TEST_SUPPORT_H

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <string>
#include <system_error>
#include <vector>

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

// The checked-in golden files (tests/unit/golden).
inline std::filesystem::path goldenDir() { return ECO_TEST_GOLDEN_DIR; }

// Replaces the run-dependent numbers of a report by placeholders: console and consoleDebug durations, JSON
// "duration" values, JUnit "time" attributes.
inline std::string maskDurations(const std::string& text) {
    std::string s = std::regex_replace(text, std::regex("(Duration: (\x1b\\[22m)?)[0-9]+ ms"), "$1<D> ms");
    s = std::regex_replace(s, std::regex("Running duration \\(workers\\): [0-9]+ ms"),
                           "Running duration (workers): <D> ms");
    s = std::regex_replace(s, std::regex("\"duration\":\"[^\"]*\""), "\"duration\":\"<D>\"");
    s = std::regex_replace(s, std::regex(" time=\"[^\"]*\""), " time=\"<D>\"");
    return s;
}

// Turns eco-test's deliberate differences back into elm-test-rs's text: the banner names elm-test-rs, and so does
// JUnit's suite.
inline std::string asElmTestRs(const std::string& text) {
    std::string s = std::regex_replace(text, std::regex("run eco test with"), "run elm-test-rs with");
    s = std::regex_replace(s, std::regex("name=\"eco-test\""), "name=\"elm-test-rs\"");
    return s;
}

// The lines of `text`, sorted (to compare listings whose order differs by design).
inline std::vector<std::string> sortedLines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t nl = text.find('\n', at);
        if (nl == std::string::npos) {
            nl = text.size();
        }
        lines.push_back(text.substr(at, nl - at));
        at = nl + 1;
    }
    std::sort(lines.begin(), lines.end());
    return lines;
}

} // namespace Elm::EcoTest::TestSupport

// Lets ECO_CHECK_EQ print a vector of lines.
inline std::ostream& operator<<(std::ostream& out, const std::vector<std::string>& lines) {
    for (const std::string& l : lines) {
        out << "\n        " << l;
    }
    return out;
}

#endif // ECO_TEST_UNIT_TEST_SUPPORT_H
