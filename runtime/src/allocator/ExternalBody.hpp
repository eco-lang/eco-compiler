// External bodies: the bytes of a large String or Bytes held in memory someone else owns (plans/native-port-values.md
// step 9, HEAP_097).
//
// A large String or Bytes is a header object and a body (HEAP_026, HEAP_081). An *external* one has the
// `kLargeExternalFlag` bit set in its header, and its `body` word addresses an `ExternalBodyEntry` (Heap.hpp)
// instead of the payload: `{ data, buffer }`, where `data` is the first payload unit and `buffer` an `ext::Buffer`,
// a refcounted record of memory a host lent (`eco_put_bytes_lent`, `eco_port_send_buffer`) or a run of snapshot
// space handed over (SnapshotSpace.cpp). The accessors in Heap.hpp read through the entry, so every reader of a
// String or Bytes reads an external one unchanged.
//
// An entry in the heap is a header-less large-object cell, raw like any body, registered in the large-object
// index as a body is: the collectors mark, age, promote and free it exactly as they do a body, by address, and
// never read it. `OldGenSpace::freeLosCell` is the one place a heap entry dies; it drops the entry's reference on
// its buffer there. An entry in a snapshot is snapshot memory, and the snapshot holds the reference.
//
// A buffer's last reference, dropped on a thread that has a heap (the eco thread: inside a collection, a callback
// or a builder call), queues its release; the event loop runs the queue at its next pass (`runQueued`), never in
// a pause, never in a callback, never under a runtime lock. Dropped on any other thread (a host letting go of an
// owned value), it runs the release there and then. A release runs exactly once.

#ifndef ECO_EXTERNAL_BODY_H
#define ECO_EXTERNAL_BODY_H

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Elm {
namespace ext {

// A function that takes back lent memory: called once with the `ctx` it was lent with.
using ReleaseFn = void (*)(void* ctx);

// Memory a body reads but does not own.
struct Buffer {
    const void* data = nullptr;
    size_t length = 0;               // in bytes
    ReleaseFn release = nullptr;     // null: nothing to call (a disarmed lend)
    void* ctx = nullptr;
    std::atomic<uint64_t> refs{1};
    uint64_t checksum = 0;           // ECO_CHECK_LENT: the bytes' hash at lend
    bool checked = false;            // whether `checksum` is to be verified at release
};

// Returns a new buffer over `length` bytes at `data`, with one reference, which calls `release(ctx)` when the last
// one goes. With `hostLent` and ECO_CHECK_LENT=1 in the environment, the bytes are hashed now and again at release,
// and a difference stops the process.
Buffer* make(const void* data, size_t length, ReleaseFn release, void* ctx, bool hostLent);

// Adds a reference to `b`. Any thread.
void ref(Buffer* b);

// Drops a reference to `b`. The last one releases it: queued on a thread with a heap, at once on any other.
void unref(Buffer* b);

// Drops a reference to `b` from the collector (inside a pause): the last one always queues.
void unrefFromCollector(Buffer* b);

// Clears `b`'s release function, so that its last reference calls nothing: for a lend the call that took it
// refused after all, which leaves the memory with the host.
void disarm(Buffer* b);

// Runs every queued release, on the calling thread, outside every lock. The event loop calls it (an async source
// registered by the scheduler); so do a heap's teardown and the tests.
void runQueued();

// Returns whether a release is queued. Lock-free.
bool hasQueued();

// Counters, for tests: buffers alive, releases run.
size_t liveBuffers();
size_t releasesRun();
// Tests only: turns the ECO_CHECK_LENT hashing on or off for buffers made from now on, whatever the environment.
void setCheckLentForTest(bool on);

}  // namespace ext
}  // namespace Elm

#endif  // ECO_EXTERNAL_BODY_H
