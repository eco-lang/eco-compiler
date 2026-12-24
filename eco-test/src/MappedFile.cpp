//===- MappedFile.cpp - A file mapped shared into memory ---------------------===//

#include "MappedFile.hpp"

#include <cerrno>
#include <cstring>
#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace Elm::EcoTest {

MappedFile::~MappedFile() { close(); }

MappedFile::MappedFile(MappedFile&& other) noexcept { *this = std::move(other); }

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    if (this != &other) {
        close();
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
#if defined(_WIN32)
        mapping_ = std::exchange(other.mapping_, nullptr);
#endif
    }
    return *this;
}

#if defined(_WIN32)

bool MappedFile::create(const std::filesystem::path& path, std::size_t size, std::string& error) {
    close();
    HANDLE f = CreateFileW(path.wstring().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = "cannot create " + path.string() + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    // The file is empty here. Creating a mapping of `size` bytes extends it to that length.
    const unsigned long long n = size;
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, static_cast<DWORD>(n >> 32),
                                  static_cast<DWORD>(n & 0xFFFFFFFFull), nullptr);
    CloseHandle(f);
    if (!m) {
        error = "cannot map " + path.string() + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    void* view = MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, size);
    if (!view) {
        error = "cannot map " + path.string() + " (error " + std::to_string(GetLastError()) + ")";
        CloseHandle(m);
        return false;
    }
    data_ = static_cast<unsigned char*>(view);
    size_ = size;
    mapping_ = m;
    return true;
}

bool MappedFile::openExisting(const std::filesystem::path& path, std::size_t size, std::string& error) {
    close();
    HANDLE f = CreateFileW(path.wstring().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = "cannot open " + path.string() + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    CloseHandle(f);
    void* view = m ? MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, size) : nullptr;
    if (!view) {
        error = "cannot map " + path.string() + " (error " + std::to_string(GetLastError()) + ")";
        if (m) {
            CloseHandle(m);
        }
        return false;
    }
    data_ = static_cast<unsigned char*>(view);
    size_ = size;
    mapping_ = m;
    return true;
}

void MappedFile::close() {
    if (data_) {
        UnmapViewOfFile(data_);
        CloseHandle(static_cast<HANDLE>(mapping_));
    }
    data_ = nullptr;
    size_ = 0;
    mapping_ = nullptr;
}

#else // POSIX

bool MappedFile::create(const std::filesystem::path& path, std::size_t size, std::string& error) {
    close();
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        error = "cannot create " + path.string() + ": " + std::strerror(errno);
        return false;
    }
    // ftruncate extends the file with zeros without writing them, so a large file can stay sparse on disk until its
    // bytes are set.
    if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
        error = "cannot size " + path.string() + ": " + std::strerror(errno);
        ::close(fd);
        return false;
    }
    void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    const int mapErrno = errno;
    ::close(fd);
    if (p == MAP_FAILED) {
        error = "cannot map " + path.string() + ": " + std::strerror(mapErrno);
        return false;
    }
    data_ = static_cast<unsigned char*>(p);
    size_ = size;
    return true;
}

bool MappedFile::openExisting(const std::filesystem::path& path, std::size_t size, std::string& error) {
    close();
    const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        error = "cannot open " + path.string() + ": " + std::strerror(errno);
        return false;
    }
    void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    const int mapErrno = errno;
    ::close(fd);
    if (p == MAP_FAILED) {
        error = "cannot map " + path.string() + ": " + std::strerror(mapErrno);
        return false;
    }
    data_ = static_cast<unsigned char*>(p);
    size_ = size;
    return true;
}

void MappedFile::close() {
    if (data_) {
        ::munmap(data_, size_);
    }
    data_ = nullptr;
    size_ = 0;
}

#endif

} // namespace Elm::EcoTest
