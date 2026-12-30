// The compiler stamps its caches with `executableHashHex` (`Hash.hpp`), a string that names the build of the running
// executable. It is the build ID that the linker stored, or the hash of the executable's file if there is none. The
// fallback gives a right answer too, only slowly, so a build ID that is never read would not show in any result. These
// tests look at which of the two was used.
//
// What each test checks, by the label its name starts with:
//
// - EH1: `fileHashHex` of a file is `bytes128Hex` of its bytes, for an empty file, for sizes around a block of the hash
//   and around a page, and for one of a megabyte.
// - EH2: `fileHashHex` of a file that does not exist is the empty string.
// - EH3 (Linux only): `executableHashHex` is the 40-digit build ID that `eco::run::buildId` gives, and not the hash of
//   the file. `test/CMakeLists.txt` links this program with `--build-id=sha1`.
//
// Not tested here: an executable without a build ID, and platforms other than Linux.

#include "ExecutableHashTest.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../eco-kernel/src/eco-kernel/Hash.hpp"
#include "../../runtime/src/jit/EcoRunBuildId.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

/// Returns a path in the temporary directory that no file has, as far as the clock can tell.
std::filesystem::path freshPath() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() / ("eco-file-hash-" + std::to_string(now));
}

void test_file_hash_is_hash_of_bytes() {
    const std::filesystem::path path = freshPath();
    for (size_t size : {0, 1, 15, 16, 17, 4095, 4096, 4097, 1 << 20}) {
        std::vector<uint8_t> bytes(size);
        for (size_t i = 0; i < size; ++i) {
            bytes[i] = static_cast<uint8_t>(i * 31 + i / 251);
        }
        {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(size));
        }
        char expected[32];
        Eco::Kernel::Hash::bytes128Hex(bytes.data(), bytes.size(), expected);
        const std::string actual = Eco::Kernel::Hash::fileHashHex(path.string());
        std::filesystem::remove(path);
        TEST_ASSERT(actual == std::string(expected, 32));
    }
}

void test_file_hash_of_missing_file() {
    TEST_ASSERT(Eco::Kernel::Hash::fileHashHex(freshPath().string()).empty());
}

#if defined(__linux__)
void test_executable_hash_is_build_id() {
    const std::string& id = Eco::Kernel::Hash::executableHashHex();
    TEST_ASSERT(id.size() == 40);
    TEST_ASSERT(id == eco::run::buildId());
    const std::string of_file = Eco::Kernel::Hash::fileHashHex("/proc/self/exe");
    TEST_ASSERT(of_file.size() == 32);
    TEST_ASSERT(id != of_file);
}
#endif

}  // namespace

void registerExecutableHashTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("EH1 the hash of a file is the hash of its bytes", test_file_hash_is_hash_of_bytes));
    suite.add(Testing::UnitTest("EH2 the hash of a missing file is empty", test_file_hash_of_missing_file));
#if defined(__linux__)
    suite.add(Testing::UnitTest("EH3 the executable is named by its build id", test_executable_hash_is_build_id));
#endif
}
