//===- FdChannel.hpp - ByteChannel over a file descriptor -----------------===//
//
// Many eco/system streams are a file descriptor underneath: the program's own
// stdio, the pipes to a child process, open files. Reading and writing an fd
// can block, and the eco thread (the thread that runs the Elm scheduler) must
// not, so this component does the IO on a thread of the fd's own and presents
// the fd as a `ByteChannel`.
//
// Three facts about fds shape it.
//
// An fd number may be reused as soon as it is closed, so an IO call after the
// close could reach an unrelated file. The channel's own thread therefore also
// closes the fd, once no IO call can follow. Only when that thread could not be
// started does the constructor close it. fds 0, 1 and 2 are never closed:
// closing a channel over one of them only stops serving it.
//
// On POSIX, whether IO blocks is a property of the *open file description*, the
// kernel's record of the open file. Duplicated and inherited fds share one, across
// processes too, so making one of them non-blocking changes them all. The
// channel sets the flag only when `FdChannelOptions::nonBlocking` says the
// description is its own. Otherwise it relies on waiting until the fd is ready
// and, except on a regular file, on writing little at a time. It writes to a
// socket with a `send` that is non-blocking for that call alone.
//
// A wait for readiness has to be interruptible, or a new request or a close
// would go unnoticed. On POSIX the *channel thread*, one per channel and
// detached, polls the fd together with a *wake pipe*, to which the eco thread
// writes a byte after queueing a request. The thread serves the oldest read
// and the oldest write as the fd becomes ready, and posts each answer with
// `postChannelResult`.
//
// Windows has no `poll` for arbitrary handles, so there a channel makes
// blocking calls on the fd's OS handle (`GetStdHandle` for fds 0 to 2) from two
// detached threads. The reader thread serves reads, with `ReadFile`, or
// `ReadConsoleW` on a console. The writer thread serves writes, with
// `WriteFile`, or `WriteConsoleW` on a console after converting UTF-8 to
// UTF-16, and it also finishes the channel. When a channel over an fd above 2
// finishes, a read still blocked in the system is interrupted with
// `CancelSynchronousIo`, so that the fd can be closed. For stdio the reader is
// left blocked, and what it reads is dropped. A blocked write is not
// interrupted.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_FD_CHANNEL_HPP
#define ECO_SYSTEM_CORE_FD_CHANNEL_HPP

#include "eco-system/Core/ByteChannel.hpp"

#include <cstdint>
#include <memory>

namespace Eco::System {

/// The settings an `FdChannel` takes at construction. The defaults give a
/// channel with no read limit, which does nothing on close but close the fd.
struct FdChannelOptions {
    /// When 0 or more, the total number of bytes the channel will read; once
    /// that many have been read, a read is answered with EOF. Negative means
    /// no limit.
    int64_t readLimit = -1;
    /// Whether a requested `close` truncates the file at the fd's current
    /// offset before closing it. A failure becomes the Close result's error.
    /// Not done for fds 0 to 2, nor when `close` was never called.
    bool truncateOnClose = false;
    /// Whether a requested `close` flushes the file to storage before closing
    /// it, after any truncation (`fsync`, or `FlushFileBuffers` on Windows). A
    /// failure becomes the Close result's error unless the truncation already
    /// failed. Not done for fds 0 to 2, nor when `close` was never called.
    bool syncOnClose = false;
    /// The origin, in the sense of `failureReason`, that the channel's
    /// `failureOrigin` returns. Must not be null. The channel keeps the
    /// pointer, so the string must outlive it; a string literal does.
    const char* origin = "file";
    /// Whether the fd's open file description belongs to this channel alone, as for a file just opened or the
    /// parent's end of a new pipe. The constructor then tries to make the fd non-blocking, so that a write cannot
    /// block the channel thread. It leaves regular files, sockets and fds 0 to 2 as they are, and ignores a failure
    /// to set the flag. Leave this false for an inherited fd or a duplicate of one: `O_NONBLOCK` would change for
    /// every holder of the description, a parent shell included. Ignored on Windows.
    bool nonBlocking = false;
};

/// A `ByteChannel` over one file descriptor, which it owns.
///
/// The channel takes the fd at construction and closes it when it *finishes*:
/// after `shutdown`, or after `close` once the writes already queued are
/// answered. fds 0 to 2 are never closed. Destroying the object calls
/// `shutdown` unless `close` or `shutdown` was called before. It does not wait
/// for the channel to finish, so a requested close, its queued writes included,
/// still completes and posts its results afterwards.
///
/// One Read result carries at most 1 MiB. A write is answered once all of its
/// bytes are written or a write call fails, in which case `written` counts the
/// bytes that did go out. It is 0 although some may have gone out when a write
/// to a Windows console fails, and when a partly written request is answered
/// with one of the errors below. A Windows console write that ends inside a
/// UTF-8 sequence can succeed with the incomplete sequence held back until the
/// next write; it is lost if there is none.
///
/// On POSIX, IO follows readiness, so a read that waits for the fd to become
/// ready does not hold up writes. A regular file is written with as few calls as
/// the system allows, and anything else at most `PIPE_BUF` bytes at a time. A
/// socket is written with a `send` that does not block, whatever its mode. IO on
/// a regular file can wait for the storage. On another fd in blocking mode, two
/// things that can still block the channel thread are a write to a terminal with
/// less room than the write needs, or to a pipe that another writer fills first,
/// and a read whose data another holder of the same description takes first.
/// While the thread is blocked nothing else is served, and `close` and
/// `shutdown` take effect only once the call returns.
///
/// A POSIX channel also answers requests with an error when it cannot wait on
/// the fd, and goes on accepting requests:
/// - `EBADF`, if it finds the fd closed behind its back while waiting to serve a
///   request. It then never uses the number again, not even to close it, since
///   it may already name another file. Later reads and writes get `EBADF` too.
///   An fd that is closed and its number reused between two waits goes
///   unnoticed.
/// - `ENOTSUP`, if the fd is open but neither `poll` nor `select` can wait on
///   it, as when `poll` rejects it and its number is `FD_SETSIZE` or more.
/// - The errno of `poll` or `select`, if the call itself fails with anything
///   but `EINTR` or `EAGAIN`.
///
/// The reads and writes still pending when the channel finishes are answered
/// with `ECANCELED`, before the Close result is posted. A request made after `close` or
/// `shutdown` is answered with `ECANCELED` at once, possibly ahead of requests
/// still pending. If the constructor could not start the channel, every request
/// is answered with that failure's errno instead.
class FdChannel final : public ByteChannel {
public:
    /// Takes ownership of `fd` and starts serving it. Eco thread.
    ///
    /// If the wake pipe or a thread cannot be created it does not throw: it
    /// closes `fd` (unless it is 0 to 2), and the channel answers every request
    /// with the errno of that failure.
    explicit FdChannel(int fd, FdChannelOptions opts = {});
    ~FdChannel() override;

    /// Treats a `maxBytes` of 0 as 1, and one above 1 MiB as 1 MiB.
    void requestRead(uint64_t token, size_t maxBytes) override;
    void requestWrite(uint64_t token, std::string bytes) override;
    /// Also applies `FdChannelOptions::truncateOnClose` and `syncOnClose`, in
    /// that order, before closing the fd. The Close result's error is the first
    /// of those steps to fail, or 0; an `EINTR` from closing a POSIX fd is not
    /// counted as a failure. It is also 0 for a POSIX fd already found closed,
    /// for which all three are skipped. Reads go on being served until the
    /// queued writes are done. A second `close`, or one after `shutdown`, is
    /// answered with `ECANCELED`.
    void close(uint64_t token) override;
    /// Returns without waiting for the channel to finish. On POSIX, a read or
    /// write call already under way returns first. On Windows, the write request
    /// being served is first completed or fails, and then a read still blocked
    /// is interrupted, or abandoned for fds 0 to 2. Truncates or syncs only if a
    /// `close` was requested before, whose Close result is then still posted.
    void shutdown() override;

    /// Returns the fd the channel was given, or -1 once a POSIX channel has
    /// found it closed behind its back. Once the channel has finished, the fd
    /// may already be closed and its number reused.
    int fd() const;
    const char* failureOrigin() const override { return origin_; }

    /// What the object and its threads share: the queues, the flags and the fd.
    /// It lives until the last of them lets go. Defined, and used, only in the
    /// source file.
    struct State;

private:
    std::shared_ptr<State> st_;
    const char* origin_;   ///< `FdChannelOptions::origin`; not owned, and must outlive the channel.
};

/// Creates a pipe whose two ends are close-on-exec, and non-blocking if
/// `nonBlocking`, storing the read end in `fds[0]` and the write end in
/// `fds[1]`. Returns 0, or the errno of the failure, in which case no pipe is
/// left open and `fds` holds nothing usable.
///
/// Outside Linux the flags are set after the pipe is made, so a child that
/// another thread starts in between may inherit one or both ends. On Windows it
/// always returns `ENOTSUP`.
int makeCloexecPipe(int fds[2], bool nonBlocking);

#ifdef _WIN32
/// Returns the errno that best names Win32 error `code` (a `GetLastError()`
/// value), or 0 when none fits. Any thread.
int errnoFromWin32Error(unsigned long code);
#endif

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_FD_CHANNEL_HPP
