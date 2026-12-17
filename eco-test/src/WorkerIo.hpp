//===- WorkerIo.hpp - Reading many worker pipes at once ---------------------===//
//
// The supervisor reads every worker's stdout (protocol lines) and stderr (diagnostics) while it waits, so that no
// worker ever blocks on a full pipe (plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md §1).
// This interface hides how the waiting is done:
//
//   - `makePollWorkerIo()`: one `poll()` over every watched descriptor (POSIX; the supervisor stays single-
//     threaded);
//   - `makeThreadWorkerIo()`: one reader thread per descriptor, feeding a queue that `wait` drains. It works on
//     POSIX too (the unit tests run it), and is the backend for Windows, where anonymous pipes cannot be polled.
//
// Data comes back as `Event`s tagged with the caller's key. A descriptor that reaches end of file gives one last
// event with `eof` set and is no longer watched; the caller closes it.
//
// Writing to a worker is a plain blocking write (`writeAll`): a command is only sent to a worker that waits for
// one, so its stdin pipe never fills.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_WORKER_IO_H
#define ECO_TEST_WORKER_IO_H

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Elm::EcoTest {

/**
 * Waits for data on a set of pipes.
 */
class WorkerIo {
public:
    /**
     * Data read from one watched descriptor.
     */
    struct Event {
        int key = 0;       // The key the descriptor was watched under.
        std::string data;  // The bytes read (may be empty when `eof`).
        bool eof = false;  // The descriptor reached end of file (or a read error); it is no longer watched.
    };

    virtual ~WorkerIo() = default;

    // Starts watching `fd` under `key`. Keys must be distinct among the watched descriptors.
    virtual void watch(int fd, int key) = 0;

    // Stops watching `key` before its end of file. The thread backend waits for its reader thread, which ends only
    // at end of file: the caller first makes sure the writer is gone (the worker has exited or been killed).
    virtual void unwatch(int key) = 0;

    // Waits up to `timeoutMs` milliseconds for data on any watched descriptor and appends what arrived to
    // `events`. Returns early when a signal interrupts the wait (the caller checks its flags).
    virtual void wait(int timeoutMs, std::vector<Event>& events) = 0;

    // Appends to `events` whatever `key` has available now, without blocking: what is already in the pipe
    // (poll backend), or already read by its thread (thread backend).
    virtual void drainNow(int key, std::vector<Event>& events) = 0;

    // Tells whether `key` is being watched.
    virtual bool watching(int key) const = 0;
};

// The `poll()` backend (POSIX only).
std::unique_ptr<WorkerIo> makePollWorkerIo();

// The thread-per-descriptor backend (every platform).
std::unique_ptr<WorkerIo> makeThreadWorkerIo();

// The platform's default backend: poll on POSIX, threads on Windows.
std::unique_ptr<WorkerIo> makeDefaultWorkerIo();

// Writes all of `data` to `fd`, retrying after interrupts. Returns false when the write fails (EPIPE when the
// reader is gone; SIGPIPE must be ignored by the caller).
bool writeAll(int fd, std::string_view data);

// Closes `fd` when it is not -1, and sets it to -1.
void closeFd(int& fd);

} // namespace Elm::EcoTest

#endif // ECO_TEST_WORKER_IO_H
