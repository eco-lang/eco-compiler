//===- MappedFile.hpp - A file mapped shared into memory ---------------------===//
//
// The supervisor shares two kinds of file with its workers and with itself
// (plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md, steps 1 and 3):
//   - each worker's slot (`slot-<w>`, Slot.hpp), which the worker writes while the supervisor reads;
//   - the run's bitmap (`bitmap.bin`), one bit per test id.
// Both are created at a fixed size, zeroed, and mapped `MAP_SHARED` (POSIX) or through `CreateFileMappingW`
// (Windows), so the page cache keeps every process's view coherent. The code is that of
// `test/SpawnedChildren.hpp` `mapResultFile`, made into a class that also creates the file and unmaps it.
//
// The Windows branch is written but not compiled in this tree (Windows is low priority).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_MAPPED_FILE_H
#define ECO_TEST_MAPPED_FILE_H

#include <cstddef>
#include <filesystem>
#include <string>

namespace Elm::EcoTest {

/**
 * A file of a fixed size, mapped readable and writable and shared with every other process that maps it.
 *
 * Move-only; the mapping is released by `close` or the destructor. A failed `create` leaves the object closed
 * and says why.
 */
class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;

    // Creates (or truncates) `path` as `size` zero bytes and maps it. `size` must be at least 1. Returns false
    // with `error` set when the file cannot be made or mapped.
    bool create(const std::filesystem::path& path, std::size_t size, std::string& error);

    // Maps the first `size` bytes of the existing file `path` (a worker's view of its slot). Returns false with
    // `error` set when it cannot be opened or mapped.
    bool openExisting(const std::filesystem::path& path, std::size_t size, std::string& error);

    // Unmaps the file; the file itself stays on disk.
    void close();

    // The mapped bytes, or null when closed.
    unsigned char* data() const { return data_; }

    // The mapped size in bytes, 0 when closed.
    std::size_t size() const { return size_; }

    // Tells whether a file is mapped.
    bool isOpen() const { return data_ != nullptr; }

private:
    unsigned char* data_ = nullptr;  // The mapping.
    std::size_t size_ = 0;           // Its length.
#if defined(_WIN32)
    void* mapping_ = nullptr;        // The file-mapping handle, closed with the view.
#endif
};

} // namespace Elm::EcoTest

#endif // ECO_TEST_MAPPED_FILE_H
