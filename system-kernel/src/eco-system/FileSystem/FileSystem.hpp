//===- FileSystem.hpp - eco/system kernel module FileSystem (internal) ----===//
//
// File system calls may block, and the eco thread, the thread that runs the Elm scheduler, must not. This
// component carries a file operation from an Elm Task to a worker thread and its result back. It also keeps the
// table of the files the program has opened by handle. It serves the `Eco.Kernel.FileSystem` kernels, except the one
// that watches files, which belongs to FileSystemManager and WatchService.
//
// Most of those kernels are *P-mode*, which means that they run on the worker pool, `SysWorkPool`. The rule that
// shapes them is that a worker may not touch the Elm heap or call Elm. The Task of such a kernel is an async
// binding (`makeAsyncBinding`), and it runs in three steps. On the eco thread, its body copies the arguments out of
// the Elm heap into an `FsArgs`, parks the closure that resumes the Task, and submits a *worker operation*. On a
// worker, that operation makes the system calls and returns an `FsRes`. Back on the eco thread, a completion turns
// the `FsRes` into the Task's result. `FsArgs` and `FsRes` are plain C++ data. One body, `fsPoolSubmit`, serves all
// P-mode kernels; what differs between them is the worker operation and an `FsKind`.
//
// The four directory getters are *S-mode*: their Task is a synchronous binding (`makeBinding`) whose body computes
// the answer on the eco thread. Such a Task cannot fail, so a C++ exception in the body ends the process.
//
// A failing operation fails its Task with an FErr, `( code, message )`, as `Eco::System::failFErr` builds it. The
// code is usually the errno's name, and the message is usually in the style of node, giving the code, the
// description, the failing call and the path: "ENOENT: no such file or directory, open '/x'".
//
// The arguments of a P-mode kernel travel to its body as one Elm value, the *payload*, which `packFsArgs` builds
// and which has the same shape for each of them:
//     tuple2( boxed tuple2( s1, s2 ), boxed tuple3( Int i0, Int i1, Int i2 ) )
// What a slot means depends on the operation, and each worker operation's declaration below lists the slots it
// reads. A slot an operation does not use holds "" or 0.
//
// A program names an open file by a *handle*, an integer id that `open` gives it in place of the fd. The system
// may reuse an fd's number as soon as the fd is closed, so an fd kept after its close could reach an unrelated file;
// handle ids count up from 1 and are never reused. The open-handle table maps each id to its fd. An operation on an
// id that is not in the table, or whose close is pending, fails with EBADF and is not submitted. A close waits on its
// worker until the operations started on the handle before it have finished, then closes the fd and removes the id. If
// a heap reset drops the handle first, the close may not wait for them.
//
// The kernels' C exports are in FileSystemExports.cpp. The worker operations are defined in FileSystemOps.cpp, and on
// Windows in FileSystemOpsWin32.cpp, which implements a subset and fails the rest with ENOTSUP. File streams are
// different from handles: their fd goes to an `FdChannel`, and never enters the table.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_FILESYSTEM_FILESYSTEM_HPP
#define ECO_SYSTEM_FILESYSTEM_FILESYSTEM_HPP

#include "eco-system/Core/Core.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Eco::System::Fs {

/// The arguments of one worker operation, copied out of the Elm heap.
///
/// The members are the slots of the payload that the file comment describes, and what each means depends on the
/// operation. `s1` is UTF-8 text. `s2` is raw bytes for the operations that write Bytes, and UTF-8 text otherwise.
struct FsArgs {
    std::string s1;
    std::string s2;
    int64_t i0 = 0;
    int64_t i1 = 0;
    int64_t i2 = 0;
};

/// The outcome of one worker operation: either a failure or a value of one of the kinds in `Kind`.
///
/// The outcome is a failure when `err` is not 0 or `code` is not empty, and `kind` is then ignored. Otherwise
/// `kind` says which of the value members hold the result. This is a convention that nothing enforces. A result
/// that carries an fd does not own it: destroying the result leaves the fd open.
struct FsRes {
    /// What a successful result carries, and so what Elm value its Task succeeds with. `Ints` gives a
    /// `List Int`, `Dir` a `List ( String, Int )`, and `ReadStream` and `WriteStream` the Int id of a new
    /// stream on the opened fd.
    enum class Kind : uint8_t { Unit, Int, Str, Bytes, Ints, Dir, ReadStream, WriteStream };
    Kind kind = Kind::Unit;

    // The failure
    int err = 0;                ///< The errno, or 0.
    std::string code;           ///< An error code to report in place of `err`'s name, such as "ERR_FS_EISDIR".
    std::string message;        ///< The FErr message, used only when `code` is set.
    /// The name of the failing call, used in the message built for `err`; null or "" leaves the call and the path out
    /// of it. Not owned: it must point to storage that lives until the result's Task has been built, as a string
    /// literal does.
    const char* syscall = "";
    std::string path;           ///< The path quoted in the message built for `err`; "" quotes none.

    // The value
    int64_t n = 0;              ///< The value for `Int`; the opened fd for `ReadStream` and `WriteStream`.
    int64_t readLimit = -1;     ///< `ReadStream`: the channel's `FdChannelOptions::readLimit`.
    bool truncateOnClose = false;   ///< `WriteStream`: the channel's `FdChannelOptions::truncateOnClose`.
    bool syncOnClose = false;       ///< `WriteStream`: the channel's `FdChannelOptions::syncOnClose`.
    std::string data;           ///< The value for `Str` (UTF-8 text) and `Bytes` (raw bytes).
    std::vector<int64_t> ints;  ///< The value for `Ints`.
    std::vector<std::pair<std::string, int64_t>> entries;   ///< The value for `Dir`: each entry's name and Int.

    /// Returns a failure for errno `e` from the call named `sc`, quoting path `p`. `sc` is kept as `syscall`, so
    /// it must live as long as that member requires.
    static FsRes fail(int e, const char* sc, std::string p = std::string()) {
        FsRes r;
        r.err = e;
        r.syscall = sc;
        r.path = std::move(p);
        return r;
    }
};

/// A worker operation: a function that performs one file operation, called on a `SysWorkPool` worker thread, where it
/// may block. It must not touch the Elm heap or call Elm. An exception it throws fails the Task, as
/// `SysWorkPool::submit` describes.
using FsOp = FsRes (*)(const FsArgs&);

// --- Worker operations ------------------------------------------------------
// Each is an `FsOp`. Its comment names the `FsArgs` slots it reads, and the kind of a successful result unless that is
// `Unit`. An "fd" slot is a real fd: `fsPoolSubmit` has put it there in place of the handle id. On Windows, those that
// FileSystemOpsWin32.cpp does not implement fail with ENOTSUP.

/// Reads the metadata of `s1`, following a final symlink only when `i0` is not 0. Succeeds with `Ints`, the *stat
/// list*: entity code, device, uid, gid, size, block size, blocks, then the access, modification, change and birth
/// times in milliseconds since the Unix epoch. Except on Windows, the change time stands in for a birth time that is
/// not known or is before 1970.
/// An entity code is a file's type: 0 file, 1 directory, 2 socket, 3 symlink, 4 device, 5 pipe.
FsRes opStat(const FsArgs&);
/// Checks that the process may access `s1` in the ways set in `i0`: 4 read, 2 write, 1 execute. 0 checks only that
/// it exists.
FsRes opAccess(const FsArgs&);
/// Sets the permission bits of `s1` to `i0`.
FsRes opChmod(const FsArgs&);
/// Sets the owner of `s1` to uid `i1` and gid `i2`. An id of -1 leaves that one unchanged. When `i0` is 0, a final
/// symlink is changed itself.
FsRes opChown(const FsArgs&);
/// Sets the access time of `s1` to `i1` and its modification time to `i2`, in seconds since the Unix epoch. When `i0`
/// is 0, a final symlink is changed itself.
FsRes opUtimes(const FsArgs&);
/// Renames `s1` to `s2`.
FsRes opRename(const FsArgs&);
/// Succeeds with the absolute path of `s1`, with symlinks resolved, as a `Str`.
FsRes opRealpath(const FsArgs&);
/// Copies the contents and permission bits of file `s1` to `s2`, replacing the contents of `s2`. The paths must name
/// different files: copying a regular file onto itself can succeed and leave it empty. A failure partway can leave `s2`
/// partly written.
FsRes opCopyFile(const FsArgs&);
/// Appends the bytes `s2` to file `s1`, creating it if needed. A failure can leave some of them written.
FsRes opAppendFile(const FsArgs&);
/// Succeeds with the whole contents of file `s1`, as `Bytes`.
FsRes opReadFile(const FsArgs&);
/// Replaces the contents of file `s1` with the bytes `s2`, creating it if needed. A failure can leave the file
/// truncated or partly written.
FsRes opWriteFile(const FsArgs&);
/// Sets the length of file `s1` to `i0` bytes.
FsRes opTruncate(const FsArgs&);
/// Removes `s1`, without following a final symlink. A directory is removed with its contents when `i0` is not 0, and
/// otherwise fails with the code "ERR_FS_EISDIR". A failure partway can leave some of the contents removed.
FsRes opRemove(const FsArgs&);
/// Succeeds with the entries of directory `s1` other than "." and "..", as `Dir` pairs of name and entity code (as
/// `opStat` lists them), sorted by the bytes of the name. A symlink is reported as one, and not as its target.
FsRes opListDirectory(const FsArgs&);
/// Creates directory `s1`. When `i0` is not 0, it also creates missing ancestors, and succeeds if `s1` is already a
/// directory.
FsRes opMakeDirectory(const FsArgs&);
/// Creates a new directory whose path is `s1` followed by six characters chosen to make it unique, and succeeds with
/// that path as a `Str`.
FsRes opMakeTempDirectory(const FsArgs&);
/// Creates `s2` as a hard link to `s1`.
FsRes opLink(const FsArgs&);
/// Creates `s2` as a symlink whose target is the text `s1`.
FsRes opSymlink(const FsArgs&);
/// Succeeds with the target of symlink `s1`, as a `Str`.
FsRes opReadLink(const FsArgs&);
/// Removes the name `s1`, as unlink(2) does.
FsRes opUnlink(const FsArgs&);
/// Opens `s1` with the flags `s2`, one of node's strings "r", "r+", "w", "wx", "w+" and "wx+"; any other fails with
/// EINVAL. Succeeds with the new fd as an `Int`, which the caller must close.
FsRes opOpen(const FsArgs&);
/// Closes fd `i0`.
FsRes opClose(const FsArgs&);
/// Reads the metadata of fd `i0`, and succeeds with the stat list that `opStat` describes.
FsRes opFstat(const FsArgs&);
/// Sets the permission bits of fd `i0` to `i1`.
FsRes opFchmod(const FsArgs&);
/// Sets the owner of fd `i0` to uid `i1` and gid `i2`. An id of -1 leaves that one unchanged.
FsRes opFchown(const FsArgs&);
/// Sets the access time of fd `i0` to `i1` and its modification time to `i2`, in seconds since the Unix epoch.
FsRes opFutimes(const FsArgs&);
/// Reads up to `i2` bytes of fd `i0` from offset `i1`, or to the end of the file when `i2` is negative, and succeeds
/// with them as `Bytes`. A negative `i1` reads from 0. The file position does not move.
FsRes opReadFromOffset(const FsArgs&);
/// Writes the bytes `s2` to fd `i0` at offset `i1`, leaving the file position where it was. When `i1` is negative it
/// writes at the file position instead, and advances it. On Windows, a write at an offset moves the position and then
/// restores it, so another write on the fd at the same time can go to the wrong offset or leave the position wrong. A
/// failure can leave some of the bytes written.
FsRes opWriteFromOffset(const FsArgs&);
/// Sets the length of the file of fd `i0` to `i1` bytes.
FsRes opFtruncate(const FsArgs&);
/// Flushes the data and metadata of fd `i0` to storage.
FsRes opFsync(const FsArgs&);
/// Flushes the data of fd `i0` to storage.
FsRes opFdatasync(const FsArgs&);
/// Opens file `s1` for a stream that reads from offset `i0` (from 0 when negative) to offset `i1` inclusive, or to the
/// end of the file when `i1` is negative. Succeeds with a `ReadStream`, whose fd the caller must close.
FsRes opReadFileStream(const FsArgs&);
/// Opens file `s1` for a stream that writes, and succeeds with a `WriteStream`, whose fd the caller must close.
///
/// Bits 0 and 1 of `i0` are the mode. Mode 0 replaces the contents. Mode 1 writes over an existing file from offset
/// `i1` and asks for the file to be cut off, on close, at the position the stream reached. Mode 2 appends. Modes 0 and
/// 2 create a missing file. Bit 2 (4) requires that the file does not exist yet, and creates it in any mode. Bit 3 (8)
/// asks for a flush to storage on close.
FsRes opWriteFileStream(const FsArgs&);

// --- Directory getters -------------------------------------------------------
// They do not touch the Elm heap, but must be called on the eco thread: `getenv` and `getpwuid`, which some of them
// call, are not safe against every other thread, and `getpwuid` returns static storage.

/// Returns the user's home directory: `HOME` when set and not empty, then on Windows `USERPROFILE`, and
/// elsewhere the password database's entry for the real user. Returns "" when none gives one.
std::string homeDirectoryString();
/// Returns the absolute path of the current working directory, or "." if it cannot be read.
std::string currentWorkingDirectoryString();
/// Returns the first of `TMPDIR`, `TMP` and `TEMP` that is set and not empty, without trailing '/'
/// characters (but "/" stays), or else "/tmp", or "C:/Windows/Temp" on Windows.
std::string tmpDirectoryString();
/// Returns the path of the null device: "/dev/null", or "//./nul" on Windows.
std::string devNullString();

#if defined(_WIN32)
/// Windows: returns the current directory, from GetCurrentDirectoryW, as UTF-8, or "" when it cannot be read.
/// Defined in FileSystemOpsWin32.cpp.
std::string win32CurrentDirectoryUtf8();
/// Windows: returns environment variable `name`, read as UTF-16, as UTF-8, or "" when it is unset or empty.
/// Defined in FileSystemOpsWin32.cpp.
std::string win32EnvUtf8(const wchar_t* name);
#endif

// --- Export side -------------------------------------------------------------

/// Returns a new payload, of the shape the file comment describes. `s1` is an encoded String word, and `s2` an
/// encoded String or Bytes word; 0 stands for an unused slot, which then holds the empty-string constant. Allocates on
/// the Elm heap and roots its own temporaries; eco thread only.
HPointer packFsArgs(uint64_t s1, uint64_t s2, int64_t i0 = 0, int64_t i1 = 0, int64_t i2 = 0);

/// The ways `fsPoolSubmit` can treat a kernel's payload and result: whether `s2` is copied out as text or as bytes,
/// whether `i0` is a handle, and what the operation does to the open-handle table.
enum class FsKind : uint8_t {
    Path,       ///< `s1` is a String, and `s2`, if used, a String.
    PathBytes,  ///< `s1` is a String and `s2` Bytes.
    Handle,     ///< `i0` is a handle, which must be open, or the Task fails with EBADF. The operation gets its fd in
                ///< `i0`, and a close of the handle waits for it, unless a heap reset drops the handle.
    HandleBytes,///< As `Handle`, and `s2` is Bytes.
    Close,      ///< As `Handle`, for the operation that closes the fd. It ends the handle.
    Open,       ///< As `Path`; the fd the operation succeeds with is given a new handle, which the Task succeeds
                ///< with in its place.
    TempDir,    ///< As `Path`, but `s1` is a name, and the operation gets its path in the temporary directory.
};

/// Starts worker operation `op` on the payload `captured`, and arranges for the closure `resume` to be called on the
/// eco thread with the Task built from its result. It is the body of the P-mode kernels' async bindings, and must be
/// called on the eco thread. `kind` must suit `op`, as `FsKind` describes.
///
/// For the handle kinds (`Handle`, `HandleBytes` and `Close`), a handle that is not open, or whose close is pending,
/// makes it call `resume` before returning, with the FErr `( "EBADF", "EBADF: bad file descriptor" )`, and submit
/// nothing. For `TempDir`, `op` gets `s1` joined to `tmpDirectoryString()`.
///
/// Until the result is delivered, a Task hold keeps the event loop running.
///
/// What a failed `Close` leaves behind depends on how it failed. Once the close is submitted, the handle accepts no
/// more operations, and its id is gone when the close has finished, even if `op` reports a failure. If the close could
/// not be submitted, the handle stays open, and a later close can still succeed.
///
/// A C++ exception thrown before the operation is submitted, such as on running out of memory, fails the Task with an
/// FErr of code "EIO".
///
/// Returns `()` as the kill handle, so killing the Task's process does not stop the operation: a write still happens,
/// and a file being opened is still opened, its fd staying open under an id the program never receives.
HPointer fsPoolSubmit(FsOp op, FsKind kind, HPointer captured, HPointer resume);

/// Calls `fsPoolSubmit` with `Op` and `K`. It is a template because `makeAsyncBinding` takes the body as a template
/// argument, a function of `captured` and `resume` alone.
template <FsOp Op, FsKind K>
HPointer fsPoolBody(HPointer captured, HPointer resume) {
    return fsPoolSubmit(Op, K, captured, resume);
}

#if ECO_TEST_HOOKS
/// Returns the fd of handle `id`, or -1 when the table has no such id; for tests. The table still owns the fd. Must be
/// called on the eco thread. If it is the first use of the table after a heap reset, it drops the old handles.
int fdOfHandleForTest(int64_t id);
#endif

// The synchronous binding bodies of the directory getters. Each ignores `captured`, allocates on the Elm heap and must
// be called on the eco thread. A C++ exception in one ends the process.

/// Returns a Task that succeeds with `homeDirectoryString()`.
HPointer fsHomeDirectoryBody(HPointer captured);
/// Returns a Task that succeeds with `currentWorkingDirectoryString()`.
HPointer fsCurrentWorkingDirectoryBody(HPointer captured);
/// Returns a Task that succeeds with `tmpDirectoryString()`.
HPointer fsTmpDirectoryBody(HPointer captured);
/// Returns a Task that succeeds with `devNullString()`.
HPointer fsDevNullBody(HPointer captured);

} // namespace Eco::System::Fs

#endif // ECO_SYSTEM_FILESYSTEM_FILESYSTEM_HPP
