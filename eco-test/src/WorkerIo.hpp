//===- WorkerIo.hpp - Reading many worker pipes at once ---------------------===//
//
// A process that writes to a full pipe stops until somebody reads from it. The supervisor runs several workers, which
// are child processes that run the tests, and it reads from two pipes of each: stdout, which carries the lines of the
// worker protocol, and stderr, which carries diagnostics. This component lets the supervisor wait on all those pipes
// at once, so that reading one worker does not leave another stopped.
//
// `WorkerIo` is the interface, and it hides how the waiting is done. There are two backends:
//
//   - The poll backend makes one `poll()` call over every watched descriptor and reads on the caller's thread. It
//     exists on POSIX only.
//   - The thread backend starts one reader thread per descriptor. The threads put what they read into a queue, up to
//     a limit for each descriptor, and the caller takes it from there. It is the backend for Windows, where an
//     anonymous pipe cannot be polled, and it works on POSIX too.
//
// With either backend, a process that writes to a watched pipe can still stop if the caller does not keep taking
// events.
//
// Each descriptor is watched under a key that the caller chooses, and what is read from it comes back as events that
// carry the key. The caller owns the descriptors: nothing here closes one, apart from `closeFd`.
//
// `writeAll`, an ordinary blocking write, and `closeFd` each work on a single descriptor, and need no `WorkerIo`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_WORKER_IO_H
#define ECO_TEST_WORKER_IO_H

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Elm::EcoTest {

/// A set of watched pipes, whose data can be waited for together.
///
/// The functions must be called from one thread at a time. A watched descriptor must be in blocking mode, and must
/// stay open until its `eof` event has been received or `unwatch` has returned.
///
/// Destroying the thread backend ends every watch as `unwatch` does, so it can block in the same way. Destroying the
/// poll backend does not block.
class WorkerIo {
public:
    /// The outcome of one read from a watched descriptor: some data, or the end of the watch.
    ///
    /// The events of one descriptor come in the order in which its data was read.
    struct Event {
        int key = 0;
        std::string data;  ///< Empty when `eof` is set.
        bool eof = false;  ///< The read met end of file or failed. The key is no longer watched.
    };

    virtual ~WorkerIo() = default;

    /// Starts watching `fd` under `key`, which must not be -1 or a key that is being watched. The thread backend
    /// throws `std::system_error` if it cannot start a thread. `key` then counts as watched until `unwatch` is called
    /// for it, but no event comes for it.
    virtual void watch(int fd, int key) = 0;

    /// Stops watching `key` before its `eof` event. Does nothing if `key` is not being watched.
    ///
    /// The thread backend waits for the key's reader thread to end. That thread may be in a read, or about to begin
    /// one, so the wait may last for ever while a process that could still write to the pipe is alive. That can be a
    /// child of the worker that still holds the pipe after the worker has exited. What the thread backend has read and
    /// not yet handed over is lost.
    virtual void unwatch(int key) = 0;

    /// Waits up to `timeoutMs` milliseconds, which must not be negative, until a watched descriptor has data or has
    /// ended, and appends the events to `events`. Appends nothing if the time runs out.
    ///
    /// The poll backend reads at most once from each descriptor per call, so more data may be left in a pipe. While it
    /// watches something, it also returns early, without events, when a signal interrupts the wait or `poll()`
    /// fails. With nothing watched, and in the thread backend, a signal does not shorten the wait.
    virtual void wait(int timeoutMs, std::vector<Event>& events) = 0;

    /// Appends to `events` what `key` has available now, without waiting for more. Appends nothing if `key` is not
    /// being watched. The last event may be the `eof` event, which ends the watch.
    ///
    /// The poll backend reads until the pipe is empty or has ended. The thread backend hands over only what its reader
    /// thread has already queued, so data may still be in the pipe when it returns.
    virtual void drainNow(int key, std::vector<Event>& events) = 0;

    /// Returns whether `key` is being watched: `watch` has been called for it, and since then neither has its `eof`
    /// event been handed over nor `unwatch` been called.
    virtual bool watching(int key) const = 0;
};

/// Creates a poll backend that watches nothing yet. Defined on POSIX only, so a call does not link on Windows.
std::unique_ptr<WorkerIo> makePollWorkerIo();

/// Creates a thread backend that watches nothing yet. Available on every platform.
std::unique_ptr<WorkerIo> makeThreadWorkerIo();

/// Creates the platform's default backend: the thread backend on Windows, and the poll backend elsewhere.
std::unique_ptr<WorkerIo> makeDefaultWorkerIo();

/// Writes all of `data` to `fd`, trying again after an interrupt, and returns whether that succeeded. On failure
/// `errno` holds the reason, and part of `data` may have been written.
///
/// The call may block, for example while a pipe is full. The calling thread takes no events in the meantime, so if the
/// process that should read from `fd` is itself waiting for its output to be read, the two can wait for each other for
/// ever. On POSIX, writing to a pipe whose reader is gone fails with `EPIPE` if SIGPIPE is ignored. By default that
/// signal ends the process.
bool writeAll(int fd, std::string_view data);

/// Closes `fd` unless it is negative, and sets it to -1. An error from closing is ignored.
void closeFd(int& fd);

} // namespace Elm::EcoTest

#endif // ECO_TEST_WORKER_IO_H
