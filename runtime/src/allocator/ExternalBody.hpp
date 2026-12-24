// A large String or Bytes can read its contents in place from memory the runtime heap does not own, and this component
// decides when that memory may be given back.
//
// Such contents are an *external body*. The memory is either lent by a host or a part of a snapshot (a value kept
// outside the heap, SnapshotSpace.hpp). Large Strings and Bytes in the heap, snapshots, and a builder
// (DynamicBuilder.hpp) that has not yet stored the value can all be reading it, and no one of them can say when it is
// free, so they hold references on a `Buffer`, a counted record of the memory and of the *release function* to call
// when the last reference goes. The exception is a snapshot whose own memory is read this way: it holds no reference
// on the buffer, and the release function gives up only the buffer's share of that memory. How a String or Bytes
// leads to its buffer is described at `ExternalBodyEntry` (Heap.hpp).
//
// Most of the component is about which thread calls the release function, and when. A release function may be a
// host's code, and on the eco thread, the one that runs Elm code, the last reference can go inside a collection, a
// host callback or a builder call, where such code must not run. So the release is put off or not according to where
// the last reference is dropped:
//
//   - by `unref` on a thread that has a heap (normally the eco thread), or by `unrefFromCollector` on any thread, the
//     buffer joins a process-wide queue, and its release function is called by whichever thread next calls
//     `runQueued`;
//   - by `unref` on a thread that has no heap, such as a host thread dropping the last reference to a snapshot, the
//     release function is called at once, on that thread, inside `unref`.
//
// Nothing here calls `runQueued`, and if nothing else does before the process ends, a queued release never runs.
//
// With `ECO_CHECK_LENT` set in the environment to a value that starts with `1`, memory lent by a host is hashed when
// its buffer is made and, unless `disarm` was called, again just before its release. The process aborts with a
// message if the two differ.

#ifndef ECO_EXTERNAL_BODY_H
#define ECO_EXTERNAL_BODY_H

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Elm {
namespace ext {

/// A function that takes back the memory of a `Buffer`, given the `ctx` the buffer was made with.
///
/// It is called at most once for each buffer, when no reference is left, with none of this component's locks held. The
/// thread is the one that called `runQueued`, or, if `unref` dropped the last reference on a thread with no heap, that
/// thread. It may be called while a heap is being torn down, so it must not use the Elm heap. It must not throw: an
/// exception leaving `runQueued` would lose the releases still to run.
using ReleaseFn = void (*)(void* ctx);

/// A record of memory that is read in place and not owned, shared by counting references.
///
/// `make` creates one, and it is freed when its last reference has gone and its release has run. A pointer to one is
/// valid only while a reference is held. The count alone may change while the buffer is shared: the other members are
/// written by `make` and `disarm` and read without a lock.
struct Buffer {
    const void* data = nullptr;      ///< Not owned; may be null when `length` is 0.
    size_t length = 0;               ///< In bytes, for a String too.
    ReleaseFn release = nullptr;     ///< Null if there is nothing to call.
    void* ctx = nullptr;             ///< Passed to `release` and not otherwise used; may be null.
    std::atomic<uint64_t> refs{1};
    uint64_t checksum = 0;           ///< The hash of the bytes when lent, if `checked`.
    bool checked = false;            ///< Whether the bytes are compared with `checksum` at release.
};

/// Returns a new buffer over the `length` bytes at `data`, holding one reference, which the caller must pass on or
/// drop.
///
/// The memory must stay valid and unchanged until `release(ctx)` is called or, if `release` is null or `disarm` is
/// used, for as long as the buffer exists. `release` may be null, for memory that needs no release. `data` may be
/// null only when `length` is 0. `hostLent` says that the memory comes from a host, which makes it subject to the
/// `ECO_CHECK_LENT` check; the check reads all of the memory here and again at the release.
Buffer* make(const void* data, size_t length, ReleaseFn release, void* ctx, bool hostLent);

/// Adds a reference to `b`, which must not be null and must already have one that lasts through the call. May be called
/// from any thread.
void ref(Buffer* b);

/// Drops a reference to `b`, or does nothing if `b` is null. May be called from any thread.
///
/// If it was the last and the calling thread has a heap, the release is queued for `runQueued`. If it was the last
/// and the thread has no heap, the release function, if there is one, runs before this returns, so such a caller must
/// hold no lock that function could need.
void unref(Buffer* b);

/// Drops a reference to `b`, or does nothing if `b` is null, without ever calling the release function: if it was the
/// last, the release is queued for `runQueued`, whether or not the calling thread has a heap. It is for a collection,
/// and for the teardown of a heap, during which the thread may already have none. May be called from any thread.
void unrefFromCollector(Buffer* b);

/// Makes the release of `b` call nothing and check nothing, so that the memory stays with whoever lent it. It is for a
/// lend that is refused after its buffer was made.
///
/// `b` must not be null, and the caller must hold its only reference, which it must still drop.
void disarm(Buffer* b);

/// Runs the releases that are queued, on the calling thread, whichever threads queued them.
///
/// No lock of this component is held while a release function runs. A release queued meanwhile, by a release function
/// or by another thread, may be left for the next call. May be called from any thread, but not inside a collection or a
/// host callback, nor with a lock held that a release function could need.
void runQueued();

/// Returns whether a release is queued. May be called from any thread, and does not take the queue's lock. Another
/// thread may change the answer at any time.
bool hasQueued();

/// Returns how many buffers exist in the process, those whose release is queued or running included. For tests.
size_t liveBuffers();
/// Returns how many buffers have been released since the process started, those with no release function included. For
/// tests.
size_t releasesRun();
/// Turns the `ECO_CHECK_LENT` check on or off for buffers made from now on, whatever the environment says. For tests.
void setCheckLentForTest(bool on);

}  // namespace ext
}  // namespace Elm

#endif  // ECO_EXTERNAL_BODY_H
