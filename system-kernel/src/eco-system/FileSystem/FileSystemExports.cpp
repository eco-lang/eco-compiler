//===- FileSystemExports.cpp - C exports of Eco.Kernel.FileSystem ---------===//
//
// The Elm modules `FileSystem` and `FileSystem.Handle` name their kernels as `Eco.Kernel.FileSystem.<name>`, and a
// native program calls each kernel as a C function. This file defines those functions.
//
// A kernel here only describes work. It returns a Task, which may be run many times or never, and the file system is
// touched when the Task runs, not when the function is called. The four directory getters at the end return a
// synchronous binding over a body that finds the answer on the eco thread, and their Tasks cannot fail. Every other
// function packs its arguments into one payload with `packFsArgs` and returns an async binding over `fsPoolBody`,
// which hands the kernel's worker operation to another thread. What differs between those functions is the slots the
// arguments go into, the operation, and the `FsKind`. FileSystem.hpp describes the payload, the kinds, and the error,
// called FErr below, that such a Task fails with.
//
// The comment on each function gives the kernel's Elm type, and the C parameters follow the order of its arguments.
// An Int is passed as an `int64_t`, and any other value as a 64-bit heap word. A Bool is thus the word of the True or
// the False constant; the payload has room for flags only among its Ints, so it is packed as 1 or 0. The types are
// written out again in the Elm modules.
//
// A parameter named `handle` is an id that the Task of `open` succeeded with, not an fd. A Task given an id that is
// not open fails with EBADF.
//
// On Windows many of the worker operations are not implemented, and their Tasks fail with ENOTSUP.
// `attachWatchListener`, which FileSystem.elm also names, has no function here, because in a native program
// FileSystemManager does the watching.
//
// Each function allocates on the Elm heap, so it is called on the eco thread. A C++ exception while the Task is being
// made ends the process, through `ECO_KERNEL_GUARD`.
//
//===----------------------------------------------------------------------===//

#include "eco-system/FileSystem/FileSystem.hpp"

using namespace Eco::System;
using namespace Eco::System::Fs;

extern "C" {

/// Returns a Task that gets the metadata of the file at `path`, as the stat list that `opStat` describes. When
/// `resolveLink` is False and `path` is a symbolic link, the metadata is the link's own.
///
/// Elm type: `Bool -> String -> Task FErr (List Int)`.
uint64_t Eco_Kernel_FileSystem_stat(uint64_t resolveLink, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, Export::decodeBoxedBool(resolveLink) ? 1 : 0);
        return enc(makeAsyncBinding<fsPoolBody<opStat, FsKind::Path>>(payload));
    )
}

/// Returns a Task that succeeds if this process may access the file at `path` in the ways `mode` asks for: the sum
/// of 4 to read, 2 to write and 1 to execute, or 0 to ask only whether it exists.
///
/// Elm type: `Int -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_access(int64_t mode, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, mode);
        return enc(makeAsyncBinding<fsPoolBody<opAccess, FsKind::Path>>(payload));
    )
}

/// Returns a Task that sets the permission bits of the file at `path` to `mode`.
///
/// Elm type: `Int -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_chmod(int64_t mode, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, mode);
        return enc(makeAsyncBinding<fsPoolBody<opChmod, FsKind::Path>>(payload));
    )
}

/// Returns a Task that sets the owner of the file at `path` to user `uid` and group `gid`, where an id of -1 leaves
/// that id unchanged. When `resolveLink` is False and `path` is a symbolic link, the link itself is changed.
///
/// Elm type: `Bool -> Int -> Int -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_chown(uint64_t resolveLink, int64_t uid, int64_t gid, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, Export::decodeBoxedBool(resolveLink) ? 1 : 0, uid, gid);
        return enc(makeAsyncBinding<fsPoolBody<opChown, FsKind::Path>>(payload));
    )
}

/// Returns a Task that sets the access and modification times of the file at `path` to `atime` and `mtime`, in
/// whole seconds since the Unix epoch. When `resolveLink` is False and `path` is a symbolic link, the link itself
/// is changed.
///
/// Elm type: `Bool -> Int -> Int -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_utimes(uint64_t resolveLink, int64_t atime, int64_t mtime, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, Export::decodeBoxedBool(resolveLink) ? 1 : 0, atime, mtime);
        return enc(makeAsyncBinding<fsPoolBody<opUtimes, FsKind::Path>>(payload));
    )
}

/// Returns a Task that renames the file or directory `from` to `to`.
///
/// Elm type: `String -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_rename(uint64_t from, uint64_t to) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(from, to);
        return enc(makeAsyncBinding<fsPoolBody<opRename, FsKind::Path>>(payload));
    )
}

/// Returns a Task that gets the absolute path of `path`, with every symbolic link resolved.
///
/// Elm type: `String -> Task FErr String`.
uint64_t Eco_Kernel_FileSystem_realpath(uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0);
        return enc(makeAsyncBinding<fsPoolBody<opRealpath, FsKind::Path>>(payload));
    )
}

/// Returns a Task that copies the contents and permission bits of the file `src` to `dest`, replacing the contents
/// of a file already there. If both name the same regular file, opening it as the destination empties it before it
/// is read, and the Task can still succeed.
///
/// Elm type: `String -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_copyFile(uint64_t src, uint64_t dest) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(src, dest);
        return enc(makeAsyncBinding<fsPoolBody<opCopyFile, FsKind::Path>>(payload));
    )
}

/// Returns a Task that appends `bytes` to the file at `path`, creating it if needed.
///
/// Elm type: `Bytes -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_appendFile(uint64_t bytes, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, bytes);
        return enc(makeAsyncBinding<fsPoolBody<opAppendFile, FsKind::PathBytes>>(payload));
    )
}

/// Returns a Task that reads the whole contents of the file at `path`.
///
/// Elm type: `String -> Task FErr Bytes`.
uint64_t Eco_Kernel_FileSystem_readFile(uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0);
        return enc(makeAsyncBinding<fsPoolBody<opReadFile, FsKind::Path>>(payload));
    )
}

/// Returns a Task that replaces the contents of the file at `path` with `bytes`, creating it if needed.
///
/// Elm type: `Bytes -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_writeFile(uint64_t bytes, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, bytes);
        return enc(makeAsyncBinding<fsPoolBody<opWriteFile, FsKind::PathBytes>>(payload));
    )
}

/// Returns a Task that sets the length of the file at `path` to `length` bytes.
///
/// Elm type: `Int -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_truncate(int64_t length, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, length);
        return enc(makeAsyncBinding<fsPoolBody<opTruncate, FsKind::Path>>(payload));
    )
}

/// Returns a Task that removes the file, symbolic link or directory at `path`. A directory is removed, with its
/// contents, only when `recursive` is True; otherwise the Task fails.
///
/// Elm type: `Bool -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_remove(uint64_t recursive, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, Export::decodeBoxedBool(recursive) ? 1 : 0);
        return enc(makeAsyncBinding<fsPoolBody<opRemove, FsKind::Path>>(payload));
    )
}

/// Returns a Task that lists the directory at `path`, without `.` and `..`, sorted by name. Each entry is its name
/// and its entity code, as `opStat` lists them.
///
/// Elm type: `String -> Task FErr (List ( String, Int ))`.
uint64_t Eco_Kernel_FileSystem_listDirectory(uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0);
        return enc(makeAsyncBinding<fsPoolBody<opListDirectory, FsKind::Path>>(payload));
    )
}

/// Returns a Task that creates a directory at `path`. When `recursive` is True it also creates any missing
/// ancestors, and a directory that already exists is not an error.
///
/// Elm type: `Bool -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_makeDirectory(uint64_t recursive, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, Export::decodeBoxedBool(recursive) ? 1 : 0);
        return enc(makeAsyncBinding<fsPoolBody<opMakeDirectory, FsKind::Path>>(payload));
    )
}

/// Returns a Task that creates a new directory in the temporary directory, named `prefix` followed by random
/// characters, and succeeds with its path.
///
/// Elm type: `String -> Task FErr String`.
uint64_t Eco_Kernel_FileSystem_makeTempDirectory(uint64_t prefix) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(prefix, 0);
        return enc(makeAsyncBinding<fsPoolBody<opMakeTempDirectory, FsKind::TempDir>>(payload));
    )
}

/// Returns a Task that creates a hard link at `dest` to the file `src`.
///
/// Elm type: `String -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_link(uint64_t src, uint64_t dest) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(src, dest);
        return enc(makeAsyncBinding<fsPoolBody<opLink, FsKind::Path>>(payload));
    )
}

/// Returns a Task that creates a symbolic link at `dest` whose target is the text `src`.
///
/// Elm type: `String -> String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_symlink(uint64_t src, uint64_t dest) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(src, dest);
        return enc(makeAsyncBinding<fsPoolBody<opSymlink, FsKind::Path>>(payload));
    )
}

/// Returns a Task that gets the target of the symbolic link at `path`, as the text stored in it.
///
/// Elm type: `String -> Task FErr String`.
uint64_t Eco_Kernel_FileSystem_readLink(uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0);
        return enc(makeAsyncBinding<fsPoolBody<opReadLink, FsKind::Path>>(payload));
    )
}

/// Returns a Task that removes the file or symbolic link at `path`. A directory makes it fail.
///
/// Elm type: `String -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_unlink(uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0);
        return enc(makeAsyncBinding<fsPoolBody<opUnlink, FsKind::Path>>(payload));
    )
}

/// Returns a Task that opens the file at `path` and succeeds with the id of a new handle on it. `flags` is `r` to
/// read or `w` to write, with a `+` added to do both. The `w` forms create the file if needed and empty it if it
/// exists; `wx` and `wx+` fail instead if it exists. Any other text makes the Task fail with EINVAL.
///
/// Elm type: `String -> String -> Task FErr Int`.
uint64_t Eco_Kernel_FileSystem_open(uint64_t flags, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, flags);
        return enc(makeAsyncBinding<fsPoolBody<opOpen, FsKind::Open>>(payload));
    )
}

/// Returns a Task that closes `handle`, once the operations already under way on it have finished. An operation on
/// `handle` that starts after the close has begun, even while it waits, fails with EBADF.
///
/// Elm type: `Int -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_close(int64_t handle) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle);
        return enc(makeAsyncBinding<fsPoolBody<opClose, FsKind::Close>>(payload));
    )
}

/// Returns a Task that gets the metadata of the open file `handle`, in the form `stat` gives it.
///
/// Elm type: `Int -> Task FErr (List Int)`.
uint64_t Eco_Kernel_FileSystem_fstat(int64_t handle) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle);
        return enc(makeAsyncBinding<fsPoolBody<opFstat, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that sets the permission bits of the open file `handle` to `mode`.
///
/// Elm type: `Int -> Int -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_fchmod(int64_t handle, int64_t mode) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle, mode);
        return enc(makeAsyncBinding<fsPoolBody<opFchmod, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that sets the owner of the open file `handle` to user `uid` and group `gid`, where an id of -1
/// leaves that id unchanged.
///
/// Elm type: `Int -> Int -> Int -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_fchown(int64_t handle, int64_t uid, int64_t gid) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle, uid, gid);
        return enc(makeAsyncBinding<fsPoolBody<opFchown, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that sets the access and modification times of the open file `handle` to `atime` and `mtime`, in
/// whole seconds since the Unix epoch.
///
/// Elm type: `Int -> Int -> Int -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_futimes(int64_t handle, int64_t atime, int64_t mtime) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle, atime, mtime);
        return enc(makeAsyncBinding<fsPoolBody<opFutimes, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that reads `length` bytes of the open file `handle` from byte `offset`, or fewer if the file ends
/// first. A negative `length` reads to the end of the file, and a negative `offset` counts as 0.
///
/// Elm type: `Int -> Int -> Int -> Task FErr Bytes`.
uint64_t Eco_Kernel_FileSystem_readFromOffset(int64_t handle, int64_t offset, int64_t length) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle, offset, length);
        return enc(makeAsyncBinding<fsPoolBody<opReadFromOffset, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that writes all of `bytes` to the open file `handle` at byte `offset`, or at the file's current
/// position, moving it, when `offset` is negative.
///
/// Elm type: `Int -> Int -> Bytes -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_writeFromOffset(int64_t handle, int64_t offset, uint64_t bytes) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, bytes, handle, offset);
        return enc(makeAsyncBinding<fsPoolBody<opWriteFromOffset, FsKind::HandleBytes>>(payload));
    )
}

/// Returns a Task that sets the length of the open file `handle` to `length` bytes.
///
/// Elm type: `Int -> Int -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_ftruncate(int64_t handle, int64_t length) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle, length);
        return enc(makeAsyncBinding<fsPoolBody<opFtruncate, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that flushes the data and metadata of the open file `handle` to storage.
///
/// Elm type: `Int -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_fsync(int64_t handle) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle);
        return enc(makeAsyncBinding<fsPoolBody<opFsync, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that flushes the data of the open file `handle` to storage.
///
/// Elm type: `Int -> Task FErr ()`.
uint64_t Eco_Kernel_FileSystem_fdatasync(int64_t handle) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(0, 0, handle);
        return enc(makeAsyncBinding<fsPoolBody<opFdatasync, FsKind::Handle>>(payload));
    )
}

/// Returns a Task that opens the file at `path` and succeeds with the id of a new readable stream of its bytes from
/// offset `start` to offset `endInclusive`. A negative `start` counts as 0, and a negative `endInclusive` means the
/// end of the file.
///
/// Elm type: `Int -> Int -> String -> Task FErr Int`.
uint64_t Eco_Kernel_FileSystem_readFileStream(int64_t start, int64_t endInclusive, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, start, endInclusive);
        return enc(makeAsyncBinding<fsPoolBody<opReadFileStream, FsKind::Path>>(payload));
    )
}

/// Returns a Task that opens the file at `path` and succeeds with the id of a new writable stream into it. Bits 0
/// and 1 of `mode` say where writing starts: 0 replaces the contents, 1 writes over them from byte `position` and,
/// when the stream is closed, cuts the file off where the writing ended, and 2 appends. The file is created if
/// needed, except that 1 needs it to exist. Bit 2 creates the file whichever of these is chosen, and makes the
/// Task fail if the file exists already. Bit 3 flushes the file to storage when the stream is closed.
///
/// Elm type: `Int -> Int -> String -> Task FErr Int`.
uint64_t Eco_Kernel_FileSystem_writeFileStream(int64_t mode, int64_t position, uint64_t path) {
    ECO_KERNEL_GUARD(
        HPointer payload = packFsArgs(path, 0, mode, position);
        return enc(makeAsyncBinding<fsPoolBody<opWriteFileStream, FsKind::Path>>(payload));
    )
}

/// Returns a Task that gets the user's home directory, as `homeDirectoryString` finds it.
///
/// Elm type: `Task Never String`.
uint64_t Eco_Kernel_FileSystem_homeDirectory() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<fsHomeDirectoryBody>(alloc::unit()));
    )
}

/// Returns a Task that gets the current working directory, as `currentWorkingDirectoryString` finds it.
///
/// Elm type: `Task Never String`.
uint64_t Eco_Kernel_FileSystem_currentWorkingDirectory() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<fsCurrentWorkingDirectoryBody>(alloc::unit()));
    )
}

/// Returns a Task that gets the directory for temporary files, as `tmpDirectoryString` finds it.
///
/// Elm type: `Task Never String`.
uint64_t Eco_Kernel_FileSystem_tmpDirectory() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<fsTmpDirectoryBody>(alloc::unit()));
    )
}

/// Returns a Task that gets the path of the null device, as `devNullString` gives it.
///
/// Elm type: `Task Never String`.
uint64_t Eco_Kernel_FileSystem_devNull() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<fsDevNullBody>(alloc::unit()));
    )
}

} // extern "C"
