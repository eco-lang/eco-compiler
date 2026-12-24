//===- MappedFile.hpp - A file mapped shared into memory ---------------------===//
//
// Some state is kept in a file, so that another process can see it, or so that it can be read after the process that
// wrote it has ended. This component lets a program use the bytes of such a file as memory.
//
// The file is mapped, so that its bytes appear in memory, and loads and stores take the place of reads and writes. The
// mapping is shared, which means that a store is seen by other processes that have the same file mapped as shared, and
// is carried through to the file. Nothing here makes a mapping agree with ordinary reads and writes of the file by
// other processes. That is left to the system.
//
// `create` makes a file, or empties one that is there, and maps it. `openExisting` maps a file with its contents, such
// as one that another process made. Two examples of files used this way, whose contents are described where they are
// used:
//   - a worker's slot (`Slot.hpp`). A worker is a process that runs tests. It notes the test in flight in its slot, so
//     that the process that started it can name that test if the worker dies;
//   - the run's bitmap (`ResultStore` in `Results.hpp`), which is one of the run's result files. It has one bit per
//     test id, and no worker uses it.
//
// Sharing gives no ordering. Nothing here locks the bytes or says when a group of stores is complete, so processes
// that use them at the same time need a protocol of their own, as the slot has.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_MAPPED_FILE_H
#define ECO_TEST_MAPPED_FILE_H

#include <cstddef>
#include <filesystem>
#include <string>

namespace Elm::EcoTest {

/// An owning handle on a mapping of a file's first bytes into memory. The bytes are readable, writable and shared with
/// other processes that map the same file as shared.
///
/// A `MappedFile` is either open, with one file mapped, or closed. `create` and `openExisting` make a mapping, whose
/// size is then fixed. The mapping is released by `close`, by the destructor, by a further call of `create` or
/// `openExisting`, or by move assignment to this object. Releasing it leaves the file on disk. An error while releasing
/// is ignored. Moving a `MappedFile` hands its mapping over and leaves it closed.
class MappedFile {
public:
    /// Creates a closed object.
    MappedFile() = default;
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    /// Takes over the mapping of `other`, if it has one, at the same address. `other` is left closed and can be opened
    /// again.
    MappedFile(MappedFile&& other) noexcept;
    /// Releases this object's own mapping, then does what the move constructor does. Assigning an object to itself does
    /// nothing.
    MappedFile& operator=(MappedFile&& other) noexcept;

    /// Makes `path` a file of `size` bytes and maps all of it. A file already there loses its contents.
    ///
    /// On POSIX systems the bytes start as zero. On Windows what they start as depends on the file system.
    ///
    /// `size` must be at least 1. Returns false, with the reason in `error`, if the file cannot be made or mapped. This
    /// object is then closed, even if it was open before, and a file may be left at `path`. On success `error` is not
    /// changed.
    ///
    /// On POSIX systems no disk space is reserved, so success does not mean that the disk has room for the bytes. If it
    /// has not, a later store into the mapping can end the process with a signal.
    bool create(const std::filesystem::path& path, std::size_t size, std::string& error);

    /// Maps the first `size` bytes of the existing file `path`, keeping its contents.
    ///
    /// `size` must be at least 1 and no more than the length of the file. The length is not checked here: with a file
    /// that is too short the call can succeed, and using the bytes past its end can then end the process with a signal.
    /// Returns false, with the reason in `error`, if the file cannot be opened for reading and writing or cannot be
    /// mapped. This object is then closed, even if it was open before. On success `error` is not changed.
    bool openExisting(const std::filesystem::path& path, std::size_t size, std::string& error);

    /// Unmaps the file, which stays on disk. Does nothing if this object is closed.
    ///
    /// Does not wait for the bytes to be written to the disk.
    void close();

    /// Returns a pointer to the first of the `size()` mapped bytes, or null when closed. The bytes may be written
    /// through it.
    ///
    /// The pointer is valid until the mapping is released, as the class comment describes. Moving this object does not
    /// invalidate it: it then lasts as long as the mapping in the object moved to.
    unsigned char* data() const { return data_; }

    /// Returns the number of bytes mapped, 0 when closed.
    std::size_t size() const { return size_; }

    /// Returns whether a file is mapped.
    bool isOpen() const { return data_ != nullptr; }

private:
    unsigned char* data_ = nullptr;  ///< The mapping, which this object owns. Null when closed.
    std::size_t size_ = 0;
#if defined(_WIN32)
    void* mapping_ = nullptr;        ///< The file-mapping handle, owned by this object. Null when closed.
#endif
};

} // namespace Elm::EcoTest

#endif // ECO_TEST_MAPPED_FILE_H
