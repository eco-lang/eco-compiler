//===- FileSystemOps.cpp - POSIX worker operations of Eco.Kernel.FileSystem ===//
//
// The POSIX definitions of the FileSystem worker operations, whose contracts are in FileSystem.hpp. The comments on
// the operations here give only what is particular to these definitions, such as the call name and the path a failure
// is reported with. FileSystemOpsWin32.cpp replaces this file on Windows.
//
// Failures are shaped after those of node's `fs` module: each carries an errno, a call name and a path. The one
// exception is `opRemove` when `i0` is 0 and lstat reports a directory, which fails with a code of node's instead of
// an errno. The call name is meant to be the one node reports, which is not always the call made here: for example,
// `stat` for statx, `scandir` for opendir and readdir, `rm` for the unlink and remove_all of `opRemove`, and
// `copyfile` for each call that `opCopyFile` makes. The path is the destination for operations on two paths, and is
// empty for operations on an fd.
//
// Every open(2) call made here passes O_CLOEXEC, and is retried on EINTR. An fd opened here is closed before the
// operation returns, except the one that a successful `opOpen`, `opReadFileStream` or `opWriteFileStream` hands over
// in `FsRes::n`. A C++ exception that leaves an operation, such as `std::bad_alloc` while a file is read, can skip
// the close.
//
//===----------------------------------------------------------------------===//

#include "eco-system/FileSystem/FileSystem.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/sysmacros.h>
#endif

namespace Eco::System::Fs {

namespace {

/// The size in bytes of the buffer that file contents are read through, and so the most one read(2) or pread(2)
/// call here asks for.
constexpr size_t kChunk = 64 * 1024;

/// Returns the entity code, as `opStat` in FileSystem.hpp lists them, of the file type in mode `m`. Any type not
/// listed there counts as a device.
int64_t entityFromMode(mode_t m) {
    if (S_ISREG(m)) return 0;
    if (S_ISDIR(m)) return 1;
    if (S_ISFIFO(m)) return 5;
    if (S_ISSOCK(m)) return 2;
    if (S_ISLNK(m)) return 3;
    return 4;
}

/// Returns a time of `sec` seconds and `nsec` nanoseconds as whole milliseconds, rounded down.
/// `nsec` must be from 0 to 999999999, as in a `timespec`, also when `sec` is negative.
int64_t toMillis(int64_t sec, int64_t nsec) {
    return sec * 1000 + nsec / 1000000;
}

/// Returns the stat list, as `opStat` in FileSystem.hpp lays it out, for `sb`. `birthMs` is the birth time in
/// milliseconds, or -1 when unknown. For any negative `birthMs`, a birth time before 1970 included, the list gives
/// ctime as the birth time.
std::vector<int64_t> statInts(const struct stat& sb, int64_t birthMs) {
    std::vector<int64_t> v;
    v.reserve(11);
    v.push_back(entityFromMode(sb.st_mode));
    v.push_back(static_cast<int64_t>(sb.st_dev));
    v.push_back(static_cast<int64_t>(sb.st_uid));
    v.push_back(static_cast<int64_t>(sb.st_gid));
    v.push_back(static_cast<int64_t>(sb.st_size));
    v.push_back(static_cast<int64_t>(sb.st_blksize));
    v.push_back(static_cast<int64_t>(sb.st_blocks));
#if defined(__APPLE__)
    v.push_back(toMillis(sb.st_atimespec.tv_sec, sb.st_atimespec.tv_nsec));
    v.push_back(toMillis(sb.st_mtimespec.tv_sec, sb.st_mtimespec.tv_nsec));
    v.push_back(toMillis(sb.st_ctimespec.tv_sec, sb.st_ctimespec.tv_nsec));
#else
    v.push_back(toMillis(sb.st_atim.tv_sec, sb.st_atim.tv_nsec));
    v.push_back(toMillis(sb.st_mtim.tv_sec, sb.st_mtim.tv_nsec));
    v.push_back(toMillis(sb.st_ctim.tv_sec, sb.st_ctim.tv_nsec));
#endif
    v.push_back(birthMs >= 0 ? birthMs : v[9]);
    return v;
}

/// Returns the birth time in `sb` in milliseconds on macOS, and -1 (unknown) elsewhere.
int64_t birthMillis(const struct stat& sb) {
#if defined(__APPLE__)
    return toMillis(sb.st_birthtimespec.tv_sec, sb.st_birthtimespec.tv_nsec);
#else
    (void)sb;
    return -1;
#endif
}

/// Sets `out` to the stat list of fd `fd` when `fd >= 0`, and otherwise of `path`, following a final
/// symlink only when `follow` is true. Returns 0, or the errno of the failing call, leaving `out` unchanged.
/// On Linux, when STATX_BTIME is defined, it uses statx, for the birth time, and falls back to
/// fstat/stat/lstat when statx fails with ENOSYS or EPERM.
int statList(int fd, const std::string& path, bool follow, std::vector<int64_t>& out) {
#if defined(__linux__) && defined(STATX_BTIME)
    {
        struct statx sx;
        int flags = fd >= 0 ? AT_EMPTY_PATH : (follow ? 0 : AT_SYMLINK_NOFOLLOW);
        int rc = ::statx(fd >= 0 ? fd : AT_FDCWD, fd >= 0 ? "" : path.c_str(), flags,
                         STATX_BASIC_STATS | STATX_BTIME, &sx);
        if (rc == 0) {
            struct stat sb;
            std::memset(&sb, 0, sizeof sb);
            sb.st_mode = sx.stx_mode;
            sb.st_dev = makedev(sx.stx_dev_major, sx.stx_dev_minor);
            sb.st_uid = sx.stx_uid;
            sb.st_gid = sx.stx_gid;
            sb.st_size = static_cast<off_t>(sx.stx_size);
            sb.st_blksize = static_cast<blksize_t>(sx.stx_blksize);
            sb.st_blocks = static_cast<blkcnt_t>(sx.stx_blocks);
            sb.st_atim.tv_sec = sx.stx_atime.tv_sec;
            sb.st_atim.tv_nsec = sx.stx_atime.tv_nsec;
            sb.st_mtim.tv_sec = sx.stx_mtime.tv_sec;
            sb.st_mtim.tv_nsec = sx.stx_mtime.tv_nsec;
            sb.st_ctim.tv_sec = sx.stx_ctime.tv_sec;
            sb.st_ctim.tv_nsec = sx.stx_ctime.tv_nsec;
            int64_t birth = (sx.stx_mask & STATX_BTIME)
                                ? toMillis(sx.stx_btime.tv_sec, sx.stx_btime.tv_nsec)
                                : -1;
            out = statInts(sb, birth);
            return 0;
        }
        int e = errno;
        if (e != ENOSYS && e != EPERM) return e;   // EPERM: a seccomp sandbox may block statx
    }
#endif
    struct stat sb;
    int rc = fd >= 0 ? ::fstat(fd, &sb)
                     : (follow ? ::stat(path.c_str(), &sb) : ::lstat(path.c_str(), &sb));
    if (rc != 0) return errno;
    out = statInts(sb, birthMillis(sb));
    return 0;
}

/// Writes all `len` bytes at `data` to `fd`, retrying short writes and EINTR. With `offset >= 0` it writes
/// at that file offset with pwrite and leaves the file position alone; otherwise it writes at the file
/// position. Returns 0, or the errno of the failing write, after which some bytes may have been written.
int writeAll(int fd, const char* data, size_t len, int64_t offset) {
    size_t done = 0;
    while (done < len) {
        ssize_t w;
        if (offset >= 0) {
            w = ::pwrite(fd, data + done, len - done, static_cast<off_t>(offset + done));
        } else {
            w = ::write(fd, data + done, len - done);
        }
        if (w < 0) {
            if (errno == EINTR) continue;
            return errno;
        }
        done += static_cast<size_t>(w);
    }
    return 0;
}

/// Closes `fd` and returns `err` if it is not 0, otherwise the errno of a failing close. A close failing
/// with EINTR counts as success, and is not retried: the fd is taken to be released already, and a second close
/// could hit a reused number.
int closeKeep(int fd, int err) {
    if (::close(fd) != 0 && err == 0 && errno != EINTR) return errno;
    return err;
}

/// Opens `a.s1` with `flags`, writes all of `a.s2`, and closes it. A file it creates gets mode 0666 before the
/// umask. A failing open is reported as `open`, and a failing write or close as `sc`, both quoting `a.s1`. After a
/// failing write the file may hold part of the bytes. The result keeps the pointer `sc`, as `FsRes::fail` does.
FsRes writeWhole(const FsArgs& a, int flags, const char* sc) {
    int fd;
    do { fd = ::open(a.s1.c_str(), flags | O_CLOEXEC, 0666); } while (fd < 0 && errno == EINTR);
    if (fd < 0) return FsRes::fail(errno, "open", a.s1);
    int e = writeAll(fd, a.s2.data(), a.s2.size(), -1);
    e = closeKeep(fd, e);
    if (e) return FsRes::fail(e, sc, a.s1);
    return FsRes{};
}

/// Creates directory `p` and any missing ancestors, as `mkdir -p` does, with mode 0777 before the umask. Returns 0
/// when it creates `p`, or when mkdir reports that `p` exists and stat finds a directory there, and ENOENT when `p`
/// is empty. Returns EEXIST when mkdir reports that `p`, or an ancestor it tries to create, exists but stat finds no
/// directory there, as for a symlink to nothing, and otherwise the errno of the failing mkdir. Ancestors created
/// before a failure remain.
int mkdirRecursive(const std::string& p) {
    if (p.empty()) return ENOENT;
    if (::mkdir(p.c_str(), 0777) == 0) return 0;
    int e = errno;
    if (e == EEXIST) {
        struct stat sb;
        if (::stat(p.c_str(), &sb) == 0 && S_ISDIR(sb.st_mode)) return 0;
        return EEXIST;
    }
    if (e != ENOENT) return e;
    // ENOENT: create the parent, then retry.
    std::string parent = p;
    while (parent.size() > 1 && parent.back() == '/') parent.pop_back();
    size_t slash = parent.rfind('/');
    if (slash == std::string::npos) return ENOENT;
    parent.resize(slash == 0 ? 1 : slash);
    if (parent == p) return ENOENT;
    int pe = mkdirRecursive(parent);
    if (pe) return pe;
    if (::mkdir(p.c_str(), 0777) == 0) return 0;
    e = errno;
    if (e == EEXIST) {
        struct stat sb;
        if (::stat(p.c_str(), &sb) == 0 && S_ISDIR(sb.st_mode)) return 0;
    }
    return e;
}

/// Sets `flags` to the open(2) flags of node flag string `f` and returns true, for the strings r, r+, w, wx,
/// w+ and wx+ only. Returns false, leaving `flags` alone, for any other string, including a and a+.
bool parseOpenFlags(const std::string& f, int& flags) {
    if (f == "r") flags = O_RDONLY;
    else if (f == "r+") flags = O_RDWR;
    else if (f == "w") flags = O_WRONLY | O_CREAT | O_TRUNC;
    else if (f == "wx") flags = O_WRONLY | O_CREAT | O_TRUNC | O_EXCL;
    else if (f == "w+") flags = O_RDWR | O_CREAT | O_TRUNC;
    else if (f == "wx+") flags = O_RDWR | O_CREAT | O_TRUNC | O_EXCL;
    else return false;
    return true;
}

/// Returns a Unit success when `rc` is 0, and otherwise a failure from the current errno, reported as call
/// `sc` quoting `path`. Must be called right after the call that returned `rc`, before errno can change. The
/// result keeps the pointer `sc`, as `FsRes::fail` does.
FsRes unitOr(int rc, const char* sc, const std::string& path) {
    if (rc != 0) return FsRes::fail(errno, sc, path);
    return FsRes{};
}

/// Returns a `Str` success holding `s`.
FsRes stringRes(std::string s) {
    FsRes r;
    r.kind = FsRes::Kind::Str;
    r.data = std::move(s);
    return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Path operations
// ---------------------------------------------------------------------------

// A failure is reported as `stat` when `i0` is not 0, and otherwise as `lstat`.
FsRes opStat(const FsArgs& a) {
    FsRes r;
    int e = statList(-1, a.s1, a.i0 != 0, r.ints);
    if (e) return FsRes::fail(e, a.i0 ? "stat" : "lstat", a.s1);
    r.kind = FsRes::Kind::Ints;
    return r;
}

FsRes opAccess(const FsArgs& a) {
    int mode = F_OK;
    if (a.i0 & 4) mode |= R_OK;
    if (a.i0 & 2) mode |= W_OK;
    if (a.i0 & 1) mode |= X_OK;
    return unitOr(::access(a.s1.c_str(), mode), "access", a.s1);
}

// Follows a final symlink.
FsRes opChmod(const FsArgs& a) {
    return unitOr(::chmod(a.s1.c_str(), static_cast<mode_t>(a.i0)), "chmod", a.s1);
}

// A failure is reported as `chown` when `i0` is not 0, and otherwise as `lchown`.
FsRes opChown(const FsArgs& a) {
    uid_t uid = static_cast<uid_t>(a.i1);
    gid_t gid = static_cast<gid_t>(a.i2);
    if (a.i0) return unitOr(::chown(a.s1.c_str(), uid, gid), "chown", a.s1);
    return unitOr(::lchown(a.s1.c_str(), uid, gid), "lchown", a.s1);
}

// Sets the nanoseconds to 0. A failure is reported as `utime` when `i0` is not 0, and otherwise as `lutime`.
FsRes opUtimes(const FsArgs& a) {
    struct timespec ts[2];
    ts[0].tv_sec = static_cast<time_t>(a.i1);
    ts[0].tv_nsec = 0;
    ts[1].tv_sec = static_cast<time_t>(a.i2);
    ts[1].tv_nsec = 0;
    int flags = a.i0 ? 0 : AT_SYMLINK_NOFOLLOW;
    return unitOr(::utimensat(AT_FDCWD, a.s1.c_str(), ts, flags), a.i0 ? "utime" : "lutime", a.s1);
}

// A failure quotes the destination, `s2`.
FsRes opRename(const FsArgs& a) {
    return unitOr(::rename(a.s1.c_str(), a.s2.c_str()), "rename", a.s2);
}

FsRes opRealpath(const FsArgs& a) {
    char* p = ::realpath(a.s1.c_str(), nullptr);
    if (!p) return FsRes::fail(errno, "realpath", a.s1);
    std::string s(p);
    std::free(p);
    return stringRes(std::move(s));
}

// Fails with EISDIR, before `s2` is opened, when `s1` is a directory that can be opened. Every failure it returns,
// including one on `s1`, is reported as `copyfile` quoting `s2`. There is no check for `s1` and `s2` naming the same
// regular file, which a successful copy leaves empty, since opening `s2` truncates it before `s1` is read.
FsRes opCopyFile(const FsArgs& a) {
    int in;
    do { in = ::open(a.s1.c_str(), O_RDONLY | O_CLOEXEC); } while (in < 0 && errno == EINTR);
    if (in < 0) return FsRes::fail(errno, "copyfile", a.s2);
    struct stat sb;
    if (::fstat(in, &sb) != 0) {
        int e = errno;
        ::close(in);
        return FsRes::fail(e, "copyfile", a.s2);
    }
    if (S_ISDIR(sb.st_mode)) {
        ::close(in);
        return FsRes::fail(EISDIR, "copyfile", a.s2);
    }
    int out;
    do {
        out = ::open(a.s2.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, sb.st_mode & 07777);
    } while (out < 0 && errno == EINTR);
    if (out < 0) {
        int e = errno;
        ::close(in);
        return FsRes::fail(e, "copyfile", a.s2);
    }
    std::vector<char> buf(kChunk);
    int e = 0;
    for (;;) {
        ssize_t n = ::read(in, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            e = errno;
            break;
        }
        if (n == 0) break;
        e = writeAll(out, buf.data(), static_cast<size_t>(n), -1);
        if (e) break;
    }
    if (e == 0 && ::fchmod(out, sb.st_mode & 07777) != 0) e = errno;
    ::close(in);
    e = closeKeep(out, e);
    if (e) return FsRes::fail(e, "copyfile", a.s2);
    return FsRes{};
}

// A failing write or close is reported as `write`.
FsRes opAppendFile(const FsArgs& a) {
    return writeWhole(a, O_WRONLY | O_CREAT | O_APPEND, "write");
}

// A failing read or close is reported as `read`.
FsRes opReadFile(const FsArgs& a) {
    int fd;
    do { fd = ::open(a.s1.c_str(), O_RDONLY | O_CLOEXEC); } while (fd < 0 && errno == EINTR);
    if (fd < 0) return FsRes::fail(errno, "open", a.s1);
    FsRes r;
    r.kind = FsRes::Kind::Bytes;
    struct stat sb;
    if (::fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_size > 0)
        r.data.reserve(static_cast<size_t>(sb.st_size));
    std::vector<char> buf(kChunk);
    int e = 0;
    for (;;) {
        ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            e = errno;
            break;
        }
        if (n == 0) break;
        r.data.append(buf.data(), static_cast<size_t>(n));
    }
    e = closeKeep(fd, e);
    if (e) return FsRes::fail(e, "read", a.s1);
    return r;
}

// A failing write or close is reported as `write`.
FsRes opWriteFile(const FsArgs& a) {
    return writeWhole(a, O_WRONLY | O_CREAT | O_TRUNC, "write");
}

FsRes opTruncate(const FsArgs& a) {
    int rc;
    do { rc = ::truncate(a.s1.c_str(), static_cast<off_t>(a.i0)); } while (rc != 0 && errno == EINTR);
    return unitOr(rc, "truncate", a.s1);
}

// A failure with an errno is reported as `rm`.
FsRes opRemove(const FsArgs& a) {
    struct stat sb;
    if (::lstat(a.s1.c_str(), &sb) != 0) return FsRes::fail(errno, "rm", a.s1);
    if (S_ISDIR(sb.st_mode)) {
        if (!a.i0) {
            FsRes r;
            r.code = "ERR_FS_EISDIR";
            r.message = "Path is a directory: rm returned EISDIR (is a directory) " + a.s1;
            return r;
        }
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::path(a.s1), ec);
        if (ec) return FsRes::fail(ec.value() ? ec.value() : EIO, "rm", a.s1);
        return FsRes{};
    }
    return unitOr(::unlink(a.s1.c_str()), "rm", a.s1);
}

// Where readdir does not give the type, it comes from fstatat; if that fails too, the entry is reported as a File.
FsRes opListDirectory(const FsArgs& a) {
    DIR* d = ::opendir(a.s1.c_str());
    if (!d) return FsRes::fail(errno, "scandir", a.s1);
    FsRes r;
    r.kind = FsRes::Kind::Dir;
    int e = 0;
    for (;;) {
        errno = 0;
        struct dirent* ent = ::readdir(d);
        if (!ent) {
            e = errno;
            break;
        }
        const char* name = ent->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) continue;
        int64_t kind = -1;
#if defined(DT_UNKNOWN)
        switch (ent->d_type) {
        case DT_REG: kind = 0; break;
        case DT_DIR: kind = 1; break;
        case DT_SOCK: kind = 2; break;
        case DT_LNK: kind = 3; break;
        case DT_CHR:
        case DT_BLK: kind = 4; break;
        case DT_FIFO: kind = 5; break;
        default: break;
        }
#endif
        if (kind < 0) {   // DT_UNKNOWN, or no d_type on this platform
            struct stat sb;
            if (::fstatat(dirfd(d), name, &sb, AT_SYMLINK_NOFOLLOW) == 0) kind = entityFromMode(sb.st_mode);
            else kind = 0;
        }
        r.entries.emplace_back(std::string(name), kind);
    }
    ::closedir(d);
    if (e) return FsRes::fail(e, "scandir", a.s1);
    std::sort(r.entries.begin(), r.entries.end(),
              [](const auto& x, const auto& y) { return std::strcmp(x.first.c_str(), y.first.c_str()) < 0; });
    return r;
}

// The mode is 0777 before the umask.
FsRes opMakeDirectory(const FsArgs& a) {
    if (a.i0) {
        int e = mkdirRecursive(a.s1);
        if (e) return FsRes::fail(e, "mkdir", a.s1);
        return FsRes{};
    }
    return unitOr(::mkdir(a.s1.c_str(), 0777), "mkdir", a.s1);
}

// A failure quotes `s1` without the six characters.
FsRes opMakeTempDirectory(const FsArgs& a) {
    std::string t = a.s1 + "XXXXXX";
    std::vector<char> buf(t.begin(), t.end());
    buf.push_back('\0');
    if (!::mkdtemp(buf.data())) return FsRes::fail(errno, "mkdtemp", a.s1);
    return stringRes(std::string(buf.data()));
}

// A failure quotes the destination, `s2`.
FsRes opLink(const FsArgs& a) {
    return unitOr(::link(a.s1.c_str(), a.s2.c_str()), "link", a.s2);
}

// A failure quotes the destination, `s2`.
FsRes opSymlink(const FsArgs& a) {
    return unitOr(::symlink(a.s1.c_str(), a.s2.c_str()), "symlink", a.s2);
}

// Grows the buffer until the whole target fits.
FsRes opReadLink(const FsArgs& a) {
    std::vector<char> buf(256);
    for (;;) {
        ssize_t n = ::readlink(a.s1.c_str(), buf.data(), buf.size());
        if (n < 0) return FsRes::fail(errno, "readlink", a.s1);
        if (static_cast<size_t>(n) < buf.size()) return stringRes(std::string(buf.data(), static_cast<size_t>(n)));
        buf.resize(buf.size() * 2);
    }
}

FsRes opUnlink(const FsArgs& a) {
    return unitOr(::unlink(a.s1.c_str()), "unlink", a.s1);
}

// ---------------------------------------------------------------------------
// File handles
// ---------------------------------------------------------------------------

// A created file gets mode 0666 before the umask.
FsRes opOpen(const FsArgs& a) {
    int flags;
    if (!parseOpenFlags(a.s2, flags)) return FsRes::fail(EINVAL, "open", a.s1);
    int fd;
    do { fd = ::open(a.s1.c_str(), flags | O_CLOEXEC, 0666); } while (fd < 0 && errno == EINTR);
    if (fd < 0) return FsRes::fail(errno, "open", a.s1);
    FsRes r;
    r.kind = FsRes::Kind::Int;
    r.n = fd;
    return r;
}

// A close failing with EINTR counts as success, for the reason `closeKeep` gives.
FsRes opClose(const FsArgs& a) {
    if (::close(static_cast<int>(a.i0)) != 0 && errno != EINTR) return FsRes::fail(errno, "close");
    return FsRes{};
}

FsRes opFstat(const FsArgs& a) {
    FsRes r;
    int e = statList(static_cast<int>(a.i0), std::string(), true, r.ints);
    if (e) return FsRes::fail(e, "fstat");
    r.kind = FsRes::Kind::Ints;
    return r;
}

FsRes opFchmod(const FsArgs& a) {
    return unitOr(::fchmod(static_cast<int>(a.i0), static_cast<mode_t>(a.i1)), "fchmod", std::string());
}

FsRes opFchown(const FsArgs& a) {
    return unitOr(::fchown(static_cast<int>(a.i0), static_cast<uid_t>(a.i1), static_cast<gid_t>(a.i2)),
                  "fchown", std::string());
}

// Sets the nanoseconds to 0.
FsRes opFutimes(const FsArgs& a) {
    struct timespec ts[2];
    ts[0].tv_sec = static_cast<time_t>(a.i1);
    ts[0].tv_nsec = 0;
    ts[1].tv_sec = static_cast<time_t>(a.i2);
    ts[1].tv_nsec = 0;
    return unitOr(::futimens(static_cast<int>(a.i0), ts), "futime", std::string());
}

// The result is shorter than a non-negative `i2` only at the end of the file.
FsRes opReadFromOffset(const FsArgs& a) {
    int fd = static_cast<int>(a.i0);
    int64_t off = a.i1 < 0 ? 0 : a.i1;
    bool toEof = a.i2 < 0;
    uint64_t want = toEof ? UINT64_MAX : static_cast<uint64_t>(a.i2);
    FsRes r;
    r.kind = FsRes::Kind::Bytes;
    std::vector<char> buf(kChunk);
    while (r.data.size() < want) {
        size_t n = static_cast<size_t>(std::min<uint64_t>(buf.size(), want - r.data.size()));
        ssize_t got = ::pread(fd, buf.data(), n, static_cast<off_t>(off + static_cast<int64_t>(r.data.size())));
        if (got < 0) {
            if (errno == EINTR) continue;
            return FsRes::fail(errno, "read");
        }
        if (got == 0) break;
        r.data.append(buf.data(), static_cast<size_t>(got));
    }
    return r;
}

FsRes opWriteFromOffset(const FsArgs& a) {
    int e = writeAll(static_cast<int>(a.i0), a.s2.data(), a.s2.size(), a.i1 < 0 ? -1 : a.i1);
    if (e) return FsRes::fail(e, "write");
    return FsRes{};
}

FsRes opFtruncate(const FsArgs& a) {
    int rc;
    do { rc = ::ftruncate(static_cast<int>(a.i0), static_cast<off_t>(a.i1)); } while (rc != 0 && errno == EINTR);
    return unitOr(rc, "ftruncate", std::string());
}

FsRes opFsync(const FsArgs& a) {
    return unitOr(::fsync(static_cast<int>(a.i0)), "fsync", std::string());
}

// On macOS, which has no fdatasync, asks the drive to flush with F_FULLFSYNC, and falls back to fsync if that fails,
// reporting its failure as `fdatasync`.
FsRes opFdatasync(const FsArgs& a) {
    int fd = static_cast<int>(a.i0);
#if defined(__APPLE__)
    if (::fcntl(fd, F_FULLFSYNC) == 0) return FsRes{};
    return unitOr(::fsync(fd), "fdatasync", std::string());
#else
    return unitOr(::fdatasync(fd), "fdatasync", std::string());
#endif
}

// ---------------------------------------------------------------------------
// File streams: each opens an fd that the completion, on the eco thread, hands to an FdChannel
// ---------------------------------------------------------------------------

// A directory that can be opened fails here with EISDIR, and a file that cannot seek, such as a pipe, fails when `i0`
// is above 0. Both are reported as `read`.
FsRes opReadFileStream(const FsArgs& a) {
    int fd;
    do { fd = ::open(a.s1.c_str(), O_RDONLY | O_CLOEXEC); } while (fd < 0 && errno == EINTR);
    if (fd < 0) return FsRes::fail(errno, "open", a.s1);
    struct stat sb;
    if (::fstat(fd, &sb) != 0) {
        int e = errno;
        ::close(fd);
        return FsRes::fail(e, "fstat", a.s1);
    }
    if (S_ISDIR(sb.st_mode)) {
        ::close(fd);
        return FsRes::fail(EISDIR, "read", a.s1);
    }
    int64_t start = a.i0 < 0 ? 0 : a.i0;
    if (start > 0 && ::lseek(fd, static_cast<off_t>(start), SEEK_SET) < 0) {
        int e = errno;
        ::close(fd);
        return FsRes::fail(e, "read", a.s1);
    }
    FsRes r;
    r.kind = FsRes::Kind::ReadStream;
    r.n = fd;
    if (a.i1 >= 0) r.readLimit = a.i1 >= start ? a.i1 - start + 1 : 0;   // inclusive end
    return r;
}

// Mode 3 is treated as 0, and mode 1 writes from the start of the file when `i1` is not above 0. A created file gets
// mode 0666 before the umask. FileSystem.elm packs `i0` the same way, in `writeFileStreamWith`.
FsRes opWriteFileStream(const FsArgs& a) {
    int flags;
    bool truncateOnClose = false;
    const int64_t mode = a.i0 & 0x3;
    const bool createNew = (a.i0 & 0x4) != 0;
    const bool syncOnClose = (a.i0 & 0x8) != 0;
    switch (mode) {
    case 1: flags = O_RDWR; truncateOnClose = true; break;          // ReplaceFrom: r+
    case 2: flags = O_WRONLY | O_CREAT | O_APPEND; break;            // Append: a
    default: flags = O_WRONLY | O_CREAT | O_TRUNC; break;            // Replace: w
    }
    if (createNew) flags |= O_CREAT | O_EXCL;
    int fd;
    do { fd = ::open(a.s1.c_str(), flags | O_CLOEXEC, 0666); } while (fd < 0 && errno == EINTR);
    if (fd < 0) return FsRes::fail(errno, "open", a.s1);
    if (mode == 1 && a.i1 > 0 && ::lseek(fd, static_cast<off_t>(a.i1), SEEK_SET) < 0) {
        int e = errno;
        ::close(fd);
        return FsRes::fail(e, "write", a.s1);
    }
    FsRes r;
    r.kind = FsRes::Kind::WriteStream;
    r.n = fd;
    r.truncateOnClose = truncateOnClose;
    r.syncOnClose = syncOnClose;
    return r;
}

} // namespace Eco::System::Fs
