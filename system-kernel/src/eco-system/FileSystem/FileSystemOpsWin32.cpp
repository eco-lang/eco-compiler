//===- FileSystemOpsWin32.cpp - Windows worker operations of Eco.Kernel.FileSystem ===//
//
// The Windows definitions of the FileSystem worker operations declared in FileSystem.hpp, compiled in place of
// FileSystemOps.cpp, and of the two UTF-8 helpers that FileSystem.cpp's directory getters use on Windows.
//
// Only a subset does its work: stat (following links or not), readFile, writeFile, appendFile, open,
// writeFromOffset, fsync, close, rename, realpath, utimes, remove, listDirectory and makeDirectory. Every other
// operation is defined, because FileSystem.hpp declares it, but fails with errno ENOTSUP. It gives "eco/system" as
// the failing call's name and the `s1` slot as the path, so the message ends ", eco/system '<s1>'", or
// ", eco/system" when `s1` is empty.
//
// The subset follows FileSystemOps.cpp: the slots, the kinds of result and the names of failing calls are the same.
// `opStat` in FileSystem.hpp lists the entity codes and the order of a stat list. The main differences are:
// - Paths arrive as UTF-8 with '/' or '\' separators. They are converted to UTF-16 with '\' separators and
//   passed to the W calls. A path of 240 or more UTF-16 units is made absolute and given the "\\?\" prefix, which
//   lifts the MAX_PATH limit, unless it begins with "\\?\" or "\\.\" or cannot be made absolute. Paths returned
//   (realpath, the current directory, entry names) are UTF-8, with Windows' own '\' separators.
// - A Win32 error is reported as the errno `errnoFromWin32Error` (FdChannel.hpp) names, unless the operation gives
//   it a meaning of its own. One it does not name becomes the code EIO with the system's text for it, as
//   "EIO: <text> (Windows error <n>), <call> '<path>'", without the path for an operation on an fd.
// - Files are opened sharing read, write and delete, so the share mode used here does not stop others from opening
//   an open file for any of these. An opener that does not itself share the read or write access held here is still
//   refused.
// - The fd `opOpen` gives is a C runtime (CRT) fd made with `_open_osfhandle`. It owns the OS handle, so it must be
//   closed with `_close`, which closes both.
// - A stat gives the volume serial number as dev and the creation time as birthtime, both 0 for a character device or
//   a pipe, uid and gid 0, blksize 4096, and blocks in 512-byte units. A symbolic link or a junction is a Symlink
//   when links are not followed and its reparse tag can be read.
//
//===----------------------------------------------------------------------===//

#include "eco-system/FileSystem/FileSystem.hpp"
#include "eco-system/Core/FdChannel.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>

namespace Eco::System::Fs {

namespace {

/// The size in bytes of the buffer `opReadFile` passes to each ReadFile call.
constexpr DWORD kChunk = 64 * 1024;
/// The share mode of every file opened here. It does not stop others from opening the file for reading, writing or
/// deletion meanwhile, but an opener that does not itself share the read or write access held here is still refused.
constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
/// The difference between the FILETIME epoch (1601) and the Unix epoch (1970), in 100 ns units.
constexpr int64_t kEpochDiff100ns = 116444736000000000LL;

/// Returns the ENOTSUP failure that every operation not implemented here gives, quoting `a.s1`.
FsRes unsupported(const FsArgs& a) {
    return FsRes::fail(ENOTSUP, "eco/system", a.s1);
}

// --- Strings and paths ---------------------------------------------------------

/// Returns the `n` UTF-16 units at `w` as UTF-8, with U+FFFD for an unpaired surrogate, or "" if the conversion
/// fails. `w` need not end in a NUL.
std::string toUtf8(const wchar_t* w, size_t n) {
    if (n == 0) return std::string();
    int len = ::WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<size_t>(len), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(n), &out[0], len, nullptr, nullptr);
    return out;
}

/// Returns UTF-8 `s` as UTF-16 with every '/' turned into '\' and U+FFFD for invalid UTF-8, or "" if the
/// conversion fails.
std::wstring toWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int len = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(len), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], len);
    for (wchar_t& c : w)
        if (c == L'/') c = L'\\';
    return w;
}

/// Returns whether `c` is a path separator.
bool isSep(wchar_t c) { return c == L'\\' || c == L'/'; }

/// Returns `p` ready for a W call: unchanged when shorter than 240 units or already a "\\?\" or "\\.\" path,
/// and otherwise made absolute and given the "\\?\" (or "\\?\UNC\") prefix, which lifts the MAX_PATH limit.
/// Returns `p` unchanged if it cannot be made absolute.
std::wstring longPath(const std::wstring& p) {
    if (p.size() < 240) return p;
    if (p.compare(0, 4, L"\\\\?\\") == 0 || p.compare(0, 4, L"\\\\.\\") == 0) return p;
    DWORD n = ::GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (n == 0) return p;
    std::wstring full(n, L'\0');
    DWORD got = ::GetFullPathNameW(p.c_str(), n, &full[0], nullptr);
    if (got == 0 || got >= n) return p;
    full.resize(got);
    if (full.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + full.substr(2);
    return L"\\\\?\\" + full;
}

/// Returns UTF-8 path `s` in the form a W call takes: UTF-16 with '\' separators, prefixed if long.
std::wstring widePath(const std::string& s) { return longPath(toWide(s)); }

/// Returns `dir` followed by one '\', unless it already ends in a separator.
std::wstring withSep(const std::wstring& dir) {
    if (!dir.empty() && isSep(dir.back())) return dir;
    return dir + L'\\';
}

// --- Failures --------------------------------------------------------------------

/// Returns the system's text for Win32 error `code` in node's style (first letter lower-cased, no final
/// period), or "i/o error" when it has none, followed by " (Windows error <code>)".
std::string systemMessage(DWORD code) {
    wchar_t* buf = nullptr;
    DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                   FORMAT_MESSAGE_IGNORE_INSERTS,
                               nullptr, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::string s;
    if (n != 0 && buf) s = toUtf8(buf, n);
    if (buf) ::LocalFree(buf);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '.')) s.pop_back();
    if (s.empty()) s = "i/o error";
    if (s[0] >= 'A' && s[0] <= 'Z') s[0] = static_cast<char>(s[0] - 'A' + 'a');
    return s + " (Windows error " + std::to_string(code) + ")";
}

/// Returns the failure for Win32 error `code` from the call named `sc`, quoting `path` unless it is empty: the
/// errno `errnoFromWin32Error` gives, or else the code EIO with the system's text for `code`. The result may keep
/// the pointer `sc`, which must live as long as it, as a string literal does.
FsRes winFail(DWORD code, const char* sc, const std::string& path = std::string()) {
    int e = errnoFromWin32Error(code);
    if (e) return FsRes::fail(e, sc, path);
    FsRes r;
    r.code = "EIO";
    r.message = "EIO: " + systemMessage(code);
    if (sc && *sc) {
        r.message += ", ";
        r.message += sc;
        if (!path.empty()) r.message += " '" + path + "'";
    }
    return r;
}

/// Returns the failure for a CreateFileW of `p` (from UTF-8 `path`) that failed with `code`. Windows refuses
/// to open a directory as a file with ERROR_ACCESS_DENIED; when the attributes of `p` can be read and show a
/// directory, that becomes EISDIR, reported as `dirSc`. Anything else is reported as `sc`. The result may keep
/// either name's pointer, as for `winFail`.
FsRes openFail(DWORD code, const std::wstring& p, const char* sc, const char* dirSc, const std::string& path) {
    if (code == ERROR_ACCESS_DENIED) {
        DWORD attrs = ::GetFileAttributesW(p.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
            return FsRes::fail(EISDIR, dirSc, path);
    }
    return winFail(code, sc, path);
}

/// Returns a `Str` success holding `s`.
FsRes stringRes(std::string s) {
    FsRes r;
    r.kind = FsRes::Kind::Str;
    r.data = std::move(s);
    return r;
}

// --- Files -----------------------------------------------------------------------

/// Returns `t`, a time in 100 ns units since the FILETIME epoch, as whole milliseconds since the Unix epoch,
/// rounded down.
int64_t fileTimeMs(int64_t t) {
    int64_t d = t - kEpochDiff100ns;
    return d >= 0 ? d / 10000 : -((-d + 9999) / 10000);
}

/// Returns `ft` as a count of 100 ns units since the FILETIME epoch.
int64_t fileTimeUnits(const FILETIME& ft) {
    return static_cast<int64_t>((static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
}

/// Returns `sec` seconds since the Unix epoch as a FILETIME. A time before the FILETIME epoch gives
/// that epoch. `sec` must be at most 910692730085, or the arithmetic overflows.
FILETIME secondsToFileTime(int64_t sec) {
    int64_t t = sec < -kEpochDiff100ns / 10000000 ? 0 : sec * 10000000 + kEpochDiff100ns;
    FILETIME ft;
    ft.dwLowDateTime = static_cast<DWORD>(static_cast<uint64_t>(t) & 0xFFFFFFFFu);
    ft.dwHighDateTime = static_cast<DWORD>(static_cast<uint64_t>(t) >> 32);
    return ft;
}

/// Returns whether reparse tag `tag` is a link: a symbolic link or a junction (mount point).
bool isLinkTag(DWORD tag) { return tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT; }

/// Returns whether the entry at `p` (not ending in a separator) is a symbolic link or a junction itself.
/// Returns false when the entry cannot be read.
bool isLinkPath(const std::wstring& p) {
    WIN32_FIND_DATAW fd;
    HANDLE f = ::FindFirstFileW(longPath(p).c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return false;
    ::FindClose(f);
    return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && isLinkTag(fd.dwReserved0);
}

/// Sets `out` to the 11-Int stat list of open handle `h`. `follow` says whether a final link was followed when `h`
/// was opened; when it was not, a link whose reparse tag can be read is reported as a Symlink. Returns 0, or the
/// Win32 error, leaving `out` unchanged.
///
/// A character device is reported as a Device and a pipe as a Pipe, with 0 for everything but the entity and
/// blksize. For anything else, ctime is the change time, or the modification time when that cannot be read, and
/// blocks comes from the allocation size, or from the file size when that cannot be read.
DWORD statHandle(HANDLE h, bool follow, std::vector<int64_t>& out) {
    int64_t entity = 0, dev = 0, size = 0, blocks = 0, atime = 0, mtime = 0, ctime = 0, birth = 0;
    DWORD type = ::GetFileType(h);
    if (type == FILE_TYPE_CHAR) {
        entity = 4;
    } else if (type == FILE_TYPE_PIPE) {
        entity = 5;
    } else {
        BY_HANDLE_FILE_INFORMATION info;
        if (!::GetFileInformationByHandle(h, &info)) return ::GetLastError();
        dev = static_cast<int64_t>(info.dwVolumeSerialNumber);
        size = static_cast<int64_t>((static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow);
        atime = fileTimeMs(fileTimeUnits(info.ftLastAccessTime));
        mtime = fileTimeMs(fileTimeUnits(info.ftLastWriteTime));
        birth = fileTimeMs(fileTimeUnits(info.ftCreationTime));
        ctime = mtime;
        FILE_BASIC_INFO basic;
        if (::GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic))
            ctime = fileTimeMs(basic.ChangeTime.QuadPart);
        blocks = (size + 511) / 512;
        FILE_STANDARD_INFO standard;
        if (::GetFileInformationByHandleEx(h, FileStandardInfo, &standard, sizeof standard))
            blocks = standard.AllocationSize.QuadPart / 512;
        entity = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        if (!follow && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            FILE_ATTRIBUTE_TAG_INFO tag;
            if (::GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof tag) &&
                isLinkTag(tag.ReparseTag))
                entity = 3;
        }
    }
    out = {entity, dev, 0, 0, size, 4096, blocks, atime, mtime, ctime, birth};
    return 0;
}

/// Writes all `len` bytes at `data` to `h`: at the end of the file if `h` has append access and no other write
/// access, and otherwise at byte `offset`, or at the file pointer when `offset` is negative. Returns 0 or the Win32
/// error of the failing write, after which some bytes may have been written. `h` must be a synchronous handle. A
/// positioned write moves its file pointer too, as WriteFile with an OVERLAPPED offset does on such a handle.
DWORD writeAllHandle(HANDLE h, const char* data, size_t len, int64_t offset) {
    size_t done = 0;
    while (done < len) {
        size_t rest = len - done;
        DWORD chunk = static_cast<DWORD>(rest > (1u << 30) ? (1u << 30) : rest);
        DWORD put = 0;
        BOOL ok;
        if (offset >= 0) {
            OVERLAPPED ov = {};
            uint64_t at = static_cast<uint64_t>(offset) + done;
            ov.Offset = static_cast<DWORD>(at & 0xFFFFFFFFu);
            ov.OffsetHigh = static_cast<DWORD>(at >> 32);
            ok = ::WriteFile(h, data + done, chunk, &put, &ov);
        } else {
            ok = ::WriteFile(h, data + done, chunk, &put, nullptr);
        }
        if (!ok) return ::GetLastError();
        if (put == 0) return ERROR_WRITE_FAULT;
        done += put;
    }
    return 0;
}

/// Opens `a.s1` for writing with access `access` and disposition `disposition`, truncates it when `truncate`,
/// writes all of `a.s2`, and closes it. A failing open or truncation is reported as `open`, and a failing write or
/// close as `sc`, quoting `a.s1`. A failure after the open can leave the file truncated or partly written. The
/// result may keep the pointer `sc`, as for `winFail`.
FsRes writeWhole(const FsArgs& a, DWORD access, DWORD disposition, bool truncate, const char* sc) {
    std::wstring p = widePath(a.s1);
    HANDLE h = ::CreateFileW(p.c_str(), access, kShareAll, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return openFail(::GetLastError(), p, "open", "open", a.s1);
    if (truncate && !::SetEndOfFile(h)) {   // the file pointer is at 0 after the open
        DWORD code = ::GetLastError();
        ::CloseHandle(h);
        return winFail(code, "open", a.s1);
    }
    DWORD code = writeAllHandle(h, a.s2.data(), a.s2.size(), -1);
    if (!::CloseHandle(h) && code == 0) code = ::GetLastError();
    if (code) return winFail(code, sc, a.s1);
    return FsRes{};
}

/// Returns the OS handle of CRT fd `fd`, which must be an open fd that `opOpen` gave, or INVALID_HANDLE_VALUE on
/// failure. The handle is valid until `fd` is closed, and the caller must not close it.
HANDLE handleOfFd(int64_t fd) {
    return reinterpret_cast<HANDLE>(::_get_osfhandle(static_cast<int>(fd)));
}

// --- Directories -------------------------------------------------------------------

/// Returns whether `p`, a path cut before a separator, has the form of a root, which `mkdirRecursive` must not try
/// to create: it is empty, ends in ':' as a drive does, or begins with "\\" and has at most one more '\', as
/// "\\server\share" does. A share written "\\?\UNC\server\share" is not recognised.
bool isRootPath(const std::wstring& p) {
    if (p.empty() || p.back() == L':') return true;
    if (p.compare(0, 2, L"\\\\") == 0) {
        size_t seps = 0;
        for (size_t i = 2; i < p.size(); ++i)
            if (p[i] == L'\\') ++seps;
        return seps < 2;
    }
    return false;
}

/// Creates directory `p` and any missing ancestors, as `mkdir -p` does. Returns 0 when it creates `p` or finds that
/// the attributes of `p` show a directory, as those of a directory link can even when its target is missing. Otherwise
/// returns a Win32 error, which may be that of creating an ancestor. Ancestors created before a failure remain.
DWORD mkdirRecursive(const std::wstring& p) {
    if (p.empty()) return ERROR_PATH_NOT_FOUND;
    if (::CreateDirectoryW(longPath(p).c_str(), nullptr)) return 0;
    DWORD code = ::GetLastError();
    if (code == ERROR_ALREADY_EXISTS || code == ERROR_ACCESS_DENIED) {
        DWORD attrs = ::GetFileAttributesW(longPath(p).c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) return 0;
        return code;
    }
    if (code != ERROR_PATH_NOT_FOUND) return code;
    // A missing ancestor: create the parent, then retry.
    std::wstring parent = p;
    while (parent.size() > 1 && isSep(parent.back())) parent.pop_back();
    size_t slash = parent.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return code;
    parent.resize(slash);
    if (isRootPath(parent) || parent == p) return code;
    DWORD pe = mkdirRecursive(parent);
    if (pe) return pe;
    if (::CreateDirectoryW(longPath(p).c_str(), nullptr)) return 0;
    code = ::GetLastError();
    if (code == ERROR_ALREADY_EXISTS) {
        DWORD attrs = ::GetFileAttributesW(longPath(p).c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    }
    return code;
}

/// Removes the file or link `p`, whose attributes are `attrs`; a link to a directory is removed, not its target.
/// Returns 0 or the Win32 error. A read-only file loses that attribute first, so that it can be removed as POSIX
/// unlink would, and does not get it back if the removal then fails.
DWORD removeEntry(const std::wstring& p, DWORD attrs) {
    std::wstring lp = longPath(p);
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) return ::RemoveDirectoryW(lp.c_str()) ? 0 : ::GetLastError();
    if (attrs & FILE_ATTRIBUTE_READONLY) {
        DWORD keep = attrs & (FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED |
                              FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_TEMPORARY);
        ::SetFileAttributesW(lp.c_str(), keep ? keep : FILE_ATTRIBUTE_NORMAL);
    }
    return ::DeleteFileW(lp.c_str()) ? 0 : ::GetLastError();
}

/// Removes directory `dir` with its contents, without following links inside it. `dir` must not be a link itself,
/// or its target's contents are removed. Returns 0 or the Win32 error of the first failure, after which some
/// entries may be gone.
///
/// Removing each emptied directory is retried up to four times, after waits of 150 ms in all, while it fails with
/// ERROR_DIR_NOT_EMPTY, since a deleted file that is still open elsewhere can linger until it is closed.
DWORD removeTree(const std::wstring& dir) {
    std::wstring base = withSep(dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = ::FindFirstFileW(longPath(base + L'*').c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) {
        DWORD c = ::GetLastError();
        if (c != ERROR_FILE_NOT_FOUND) return c;
    } else {
        DWORD code = 0;
        do {
            const wchar_t* n = fd.cFileName;
            if (std::wcscmp(n, L".") == 0 || std::wcscmp(n, L"..") == 0) continue;
            std::wstring child = base + n;
            bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && isLinkTag(fd.dwReserved0);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !link) code = removeTree(child);
            else code = removeEntry(child, fd.dwFileAttributes);
            if (code) break;
        } while (::FindNextFileW(f, &fd));
        if (code == 0) {
            DWORD c = ::GetLastError();
            if (c != ERROR_NO_MORE_FILES) code = c;
        }
        ::FindClose(f);
        if (code) return code;
    }
    std::wstring lp = longPath(dir);
    for (int attempt = 0;; ++attempt) {
        if (::RemoveDirectoryW(lp.c_str())) return 0;
        DWORD c = ::GetLastError();
        if (c != ERROR_DIR_NOT_EMPTY || attempt == 4) return c;
        ::Sleep(10u << attempt);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Directory getter helpers (FileSystem.hpp)
// ---------------------------------------------------------------------------

std::string win32CurrentDirectoryUtf8() {
    DWORD n = ::GetCurrentDirectoryW(0, nullptr);
    if (n == 0) return std::string();
    std::wstring w(n, L'\0');
    DWORD got = ::GetCurrentDirectoryW(n, &w[0]);
    if (got == 0 || got >= n) return std::string();
    return toUtf8(w.data(), got);
}

std::string win32EnvUtf8(const wchar_t* name) {
    DWORD n = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return std::string();
    std::wstring w(n, L'\0');
    DWORD got = ::GetEnvironmentVariableW(name, &w[0], n);
    if (got == 0 || got >= n) return std::string();
    return toUtf8(w.data(), got);
}

// ---------------------------------------------------------------------------
// Path operations
// ---------------------------------------------------------------------------

// A failure is reported as `stat` when `i0` is not 0, and otherwise as `lstat`.
FsRes opStat(const FsArgs& a) {
    const bool follow = a.i0 != 0;
    const char* sc = follow ? "stat" : "lstat";
    std::wstring p = widePath(a.s1);
    // Without FILE_FLAG_BACKUP_SEMANTICS, CreateFileW does not open a directory.
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT);
    HANDLE h = ::CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) return winFail(::GetLastError(), sc, a.s1);
    FsRes r;
    DWORD code = statHandle(h, follow, r.ints);
    ::CloseHandle(h);
    if (code) return winFail(code, sc, a.s1);
    r.kind = FsRes::Kind::Ints;
    return r;
}

FsRes opAccess(const FsArgs& a) { return unsupported(a); }
FsRes opChmod(const FsArgs& a) { return unsupported(a); }
FsRes opChown(const FsArgs& a) { return unsupported(a); }

// A failure is reported as `utime` when `i0` is not 0, and otherwise as `lutime`.
FsRes opUtimes(const FsArgs& a) {
    const char* sc = a.i0 ? "utime" : "lutime";
    std::wstring p = widePath(a.s1);
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | (a.i0 ? 0 : FILE_FLAG_OPEN_REPARSE_POINT);
    HANDLE h = ::CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) return winFail(::GetLastError(), sc, a.s1);
    FILETIME at = secondsToFileTime(a.i1);
    FILETIME mt = secondsToFileTime(a.i2);
    DWORD code = ::SetFileTime(h, nullptr, &at, &mt) ? 0 : ::GetLastError();
    ::CloseHandle(h);
    if (code) return winFail(code, sc, a.s1);
    return FsRes{};
}

// Asks Windows to replace an existing `s2`. Windows can refuse, as it does with EACCES when `s2` is another
// directory, even an empty one. A failure quotes `s2`.
FsRes opRename(const FsArgs& a) {
    std::wstring from = widePath(a.s1);
    std::wstring to = widePath(a.s2);
    if (!::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING))
        return winFail(::GetLastError(), "rename", a.s2);
    return FsRes{};
}

// The result is without the "\\?\" prefix the system gives it ("\\?\UNC\" becomes "\\").
FsRes opRealpath(const FsArgs& a) {
    std::wstring p = widePath(a.s1);
    HANDLE h = ::CreateFileW(p.c_str(), 0, kShareAll, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return winFail(::GetLastError(), "realpath", a.s1);
    std::vector<wchar_t> buf(512);
    DWORD n;
    for (;;) {
        n = ::GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()),
                                        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0) {
            DWORD code = ::GetLastError();
            ::CloseHandle(h);
            return winFail(code, "realpath", a.s1);
        }
        if (n < buf.size()) break;
        buf.resize(static_cast<size_t>(n) + 1);   // `n` is the size needed, with the terminating NUL
    }
    ::CloseHandle(h);
    std::wstring w(buf.data(), n);
    if (w.compare(0, 8, L"\\\\?\\UNC\\") == 0) w = L"\\\\" + w.substr(8);
    else if (w.compare(0, 4, L"\\\\?\\") == 0) w = w.substr(4);
    return stringRes(toUtf8(w.data(), w.size()));
}

FsRes opCopyFile(const FsArgs& a) { return unsupported(a); }

// The file is opened with append access and no other write access, which is what puts each write at its end. A failing
// write or close is reported as `write`.
FsRes opAppendFile(const FsArgs& a) {
    return writeWhole(a, FILE_APPEND_DATA | SYNCHRONIZE, OPEN_ALWAYS, false, "write");
}

// A failing read or close is reported as `read`, and so is EISDIR for a directory.
FsRes opReadFile(const FsArgs& a) {
    std::wstring p = widePath(a.s1);
    HANDLE h = ::CreateFileW(p.c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
    if (h == INVALID_HANDLE_VALUE) return openFail(::GetLastError(), p, "open", "read", a.s1);
    FsRes r;
    r.kind = FsRes::Kind::Bytes;
    LARGE_INTEGER size;
    if (::GetFileSizeEx(h, &size) && size.QuadPart > 0) r.data.reserve(static_cast<size_t>(size.QuadPart));
    std::vector<char> buf(kChunk);
    DWORD code = 0;
    for (;;) {
        DWORD got = 0;
        if (!::ReadFile(h, buf.data(), kChunk, &got, nullptr)) {
            code = ::GetLastError();
            if (code == ERROR_HANDLE_EOF || code == ERROR_BROKEN_PIPE) code = 0;
            break;
        }
        if (got == 0) break;
        r.data.append(buf.data(), got);
    }
    if (!::CloseHandle(h) && code == 0) code = ::GetLastError();
    if (code) return winFail(code, "read", a.s1);
    return r;
}

// The file is truncated rather than recreated, so an existing file keeps its identity, and attributes such as hidden,
// as with POSIX O_TRUNC. A failing write or close is reported as `write`.
FsRes opWriteFile(const FsArgs& a) {
    return writeWhole(a, GENERIC_WRITE, OPEN_ALWAYS, true, "write");
}

FsRes opTruncate(const FsArgs& a) { return unsupported(a); }

// A failure with an errno, or with EIO for an error that has none, is reported as `rm`. The attributes are read from
// `s1` as given, but the check for a link and the removal use `s1` without its trailing separators, except the one of a
// drive root. When `s1` has a trailing separator, or the check cannot read the entry, a directory link may be taken for
// the directory it leads to, and the removal, when `i0` is not 0, then goes through the link and removes the target's
// contents.
FsRes opRemove(const FsArgs& a) {
    std::wstring raw = toWide(a.s1);
    if (raw.empty()) return FsRes::fail(ENOENT, "rm", a.s1);
    DWORD attrs = ::GetFileAttributesW(longPath(raw).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return winFail(::GetLastError(), "rm", a.s1);
    std::wstring entry = raw;
    while (entry.size() > 1 && isSep(entry.back()) && entry[entry.size() - 2] != L':') entry.pop_back();
    bool link = (attrs & FILE_ATTRIBUTE_REPARSE_POINT) && isLinkPath(entry);
    DWORD code;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) && !link) {
        if (!a.i0) {
            FsRes r;
            r.code = "ERR_FS_EISDIR";
            r.message = "Path is a directory: rm returned EISDIR (is a directory) " + a.s1;
            return r;
        }
        code = removeTree(entry);
    } else {
        code = removeEntry(entry, attrs);
    }
    if (code) return winFail(code, "rm", a.s1);
    return FsRes{};
}

// Anything that is neither a link nor a directory is reported as File. If the listing cannot start, an `s1` whose
// attributes can be read and do not show a directory gives ENOTDIR.
FsRes opListDirectory(const FsArgs& a) {
    std::wstring raw = toWide(a.s1);
    if (raw.empty()) return FsRes::fail(ENOENT, "scandir", a.s1);
    WIN32_FIND_DATAW fd;
    HANDLE f = ::FindFirstFileExW(longPath(withSep(raw) + L'*').c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                  nullptr, FIND_FIRST_EX_LARGE_FETCH);
    FsRes r;
    r.kind = FsRes::Kind::Dir;
    if (f == INVALID_HANDLE_VALUE) {
        DWORD code = ::GetLastError();
        DWORD attrs = ::GetFileAttributesW(longPath(raw).c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY))
            return FsRes::fail(ENOTDIR, "scandir", a.s1);
        if (attrs != INVALID_FILE_ATTRIBUTES && code == ERROR_FILE_NOT_FOUND) return r;   // as for an empty root
        return winFail(code, "scandir", a.s1);
    }
    DWORD code = 0;
    do {
        const wchar_t* n = fd.cFileName;
        if (std::wcscmp(n, L".") == 0 || std::wcscmp(n, L"..") == 0) continue;
        int64_t kind = 0;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && isLinkTag(fd.dwReserved0)) kind = 3;
        else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) kind = 1;
        r.entries.emplace_back(toUtf8(n, std::wcslen(n)), kind);
    } while (::FindNextFileW(f, &fd));
    code = ::GetLastError();
    ::FindClose(f);
    if (code != ERROR_NO_MORE_FILES) return winFail(code, "scandir", a.s1);
    std::sort(r.entries.begin(), r.entries.end(),
              [](const auto& x, const auto& y) { return std::strcmp(x.first.c_str(), y.first.c_str()) < 0; });
    return r;
}

FsRes opMakeDirectory(const FsArgs& a) {
    std::wstring raw = toWide(a.s1);
    if (raw.empty()) return FsRes::fail(ENOENT, "mkdir", a.s1);
    DWORD code;
    if (a.i0) code = mkdirRecursive(raw);
    else code = ::CreateDirectoryW(longPath(raw).c_str(), nullptr) ? 0 : ::GetLastError();
    if (code) return winFail(code, "mkdir", a.s1);
    return FsRes{};
}

FsRes opMakeTempDirectory(const FsArgs& a) { return unsupported(a); }
FsRes opLink(const FsArgs& a) { return unsupported(a); }
FsRes opSymlink(const FsArgs& a) { return unsupported(a); }
FsRes opReadLink(const FsArgs& a) { return unsupported(a); }
FsRes opUnlink(const FsArgs& a) { return unsupported(a); }

// ---------------------------------------------------------------------------
// File handles
// ---------------------------------------------------------------------------

FsRes opOpen(const FsArgs& a) {
    const std::string& f = a.s2;
    DWORD access, disposition;
    bool truncate = false;
    int crtFlags = 0;
    if (f == "r") { access = GENERIC_READ; disposition = OPEN_EXISTING; crtFlags = _O_RDONLY; }
    else if (f == "r+") { access = GENERIC_READ | GENERIC_WRITE; disposition = OPEN_EXISTING; }
    else if (f == "w") { access = GENERIC_WRITE; disposition = OPEN_ALWAYS; truncate = true; }
    else if (f == "wx") { access = GENERIC_WRITE; disposition = CREATE_NEW; }
    else if (f == "w+") { access = GENERIC_READ | GENERIC_WRITE; disposition = OPEN_ALWAYS; truncate = true; }
    else if (f == "wx+") { access = GENERIC_READ | GENERIC_WRITE; disposition = CREATE_NEW; }
    else return FsRes::fail(EINVAL, "open", a.s1);
    std::wstring p = widePath(a.s1);
    HANDLE h = ::CreateFileW(p.c_str(), access, kShareAll, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return openFail(::GetLastError(), p, "open", "open", a.s1);
    if (truncate && !::SetEndOfFile(h)) {   // the file pointer is at 0 after the open
        DWORD code = ::GetLastError();
        ::CloseHandle(h);
        return winFail(code, "open", a.s1);
    }
    int fd = ::_open_osfhandle(reinterpret_cast<intptr_t>(h), crtFlags);
    if (fd < 0) {
        ::CloseHandle(h);
        return FsRes::fail(EMFILE, "open", a.s1);
    }
    FsRes r;
    r.kind = FsRes::Kind::Int;
    r.n = fd;
    return r;
}

FsRes opClose(const FsArgs& a) {
    if (::_close(static_cast<int>(a.i0)) != 0) return FsRes::fail(errno, "close");
    return FsRes{};
}

FsRes opFstat(const FsArgs& a) { return unsupported(a); }
FsRes opFchmod(const FsArgs& a) { return unsupported(a); }
FsRes opFchown(const FsArgs& a) { return unsupported(a); }
FsRes opFutimes(const FsArgs& a) { return unsupported(a); }
FsRes opReadFromOffset(const FsArgs& a) { return unsupported(a); }

// A write at an offset moves the file pointer, so it is saved before and restored after. The three steps are not
// atomic: another operation on the same fd in between can use the moved pointer, or have its own advance undone.
FsRes opWriteFromOffset(const FsArgs& a) {
    HANDLE h = handleOfFd(a.i0);
    if (h == INVALID_HANDLE_VALUE) return FsRes::fail(EBADF, "write");
    const int64_t offset = a.i1 < 0 ? -1 : a.i1;
    LARGE_INTEGER zero = {};
    LARGE_INTEGER saved = {};
    bool restore = offset >= 0 && ::SetFilePointerEx(h, zero, &saved, FILE_CURRENT);
    DWORD code = writeAllHandle(h, a.s2.data(), a.s2.size(), offset);
    if (restore) ::SetFilePointerEx(h, saved, nullptr, FILE_BEGIN);
    if (code) return winFail(code, "write");
    return FsRes{};
}

FsRes opFtruncate(const FsArgs& a) { return unsupported(a); }

// ERROR_ACCESS_DENIED counts as success: FlushFileBuffers gives it for a handle opened only for reading, which has
// nothing to flush and for which POSIX fsync succeeds.
FsRes opFsync(const FsArgs& a) {
    HANDLE h = handleOfFd(a.i0);
    if (h == INVALID_HANDLE_VALUE) return FsRes::fail(EBADF, "fsync");
    if (!::FlushFileBuffers(h)) {
        DWORD code = ::GetLastError();
        if (code != ERROR_ACCESS_DENIED) return winFail(code, "fsync");
    }
    return FsRes{};
}

FsRes opFdatasync(const FsArgs& a) { return unsupported(a); }
FsRes opReadFileStream(const FsArgs& a) { return unsupported(a); }
FsRes opWriteFileStream(const FsArgs& a) { return unsupported(a); }

} // namespace Eco::System::Fs
