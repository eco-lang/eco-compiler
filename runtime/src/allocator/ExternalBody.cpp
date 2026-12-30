#include "ExternalBody.hpp"

#include "Allocator.hpp"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

namespace Elm {
namespace ext {

namespace {

/// The number of buffers made and not yet freed.
std::atomic<size_t> g_live{0};
/// The number of buffers released since the process started.
std::atomic<size_t> g_released{0};

/// The buffers with no reference left whose release waits for `runQueued`.
struct Queue {
    std::mutex mutex;
    std::vector<Buffer*> items;     ///< Guarded by `mutex`. The queue owns these buffers.
    std::atomic<size_t> count{0};   ///< The size of `items`: written under `mutex`, read without it.
};

/// Returns the process's one queue, which is valid until the process ends.
Queue& queue() {
    // Never freed: the teardown of a heap may queue a release after static destructors have begun.
    static Queue* q = new Queue();
    return *q;
}

/// Whether host-lent memory is checked: 1 if so, 0 if not, -1 while that is not settled.
std::atomic<int> g_checkLent{-1};

/// Returns whether host-lent memory is to be checked, reading `ECO_CHECK_LENT` if nothing has settled it yet.
bool checkLent() {
    int on = g_checkLent.load(std::memory_order_relaxed);
    if (on < 0) {
        const char* v = std::getenv("ECO_CHECK_LENT");
        on = (v != nullptr && v[0] == '1') ? 1 : 0;
        g_checkLent.store(on, std::memory_order_relaxed);
    }
    return on != 0;
}

/// Returns the 64-bit FNV-1a hash of the `n` bytes at `data`, which may be null when `n` is 0.
uint64_t hashBytes(const void* data, size_t n) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/// Calls the release function of `b`, if it has one, and frees `b`, which must have no reference left. Aborts the
/// process first if `b` is checked and its bytes have changed.
void runRelease(Buffer* b) {
    if (b->checked && hashBytes(b->data, b->length) != b->checksum) {
        std::fprintf(stderr,
                     "eco: lent memory changed before its release: %zu bytes at %p (ECO_CHECK_LENT); a host must "
                     "keep lent memory valid and unchanged until its release function is called\n",
                     b->length, b->data);
        std::fflush(stderr);
        std::abort();
    }
    if (b->release) b->release(b->ctx);
    delete b;
    g_live.fetch_sub(1, std::memory_order_relaxed);
    g_released.fetch_add(1, std::memory_order_relaxed);
}

/// Hands `b`, which must have no reference left, to the queue. May be called from any thread.
void enqueue(Buffer* b) {
    Queue& q = queue();
    std::lock_guard<std::mutex> lock(q.mutex);
    q.items.push_back(b);
    q.count.store(q.items.size(), std::memory_order_release);
}

}  // namespace

Buffer* make(const void* data, size_t length, ReleaseFn release, void* ctx, bool hostLent) {
    auto* b = new Buffer();
    b->data = data;
    b->length = length;
    b->release = release;
    b->ctx = ctx;
    if (hostLent && checkLent()) {
        b->checksum = hashBytes(data, length);
        b->checked = true;
    }
    g_live.fetch_add(1, std::memory_order_relaxed);
    return b;
}

void ref(Buffer* b) { b->refs.fetch_add(1, std::memory_order_relaxed); }

void unref(Buffer* b) {
    if (b == nullptr || b->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    if (Allocator::instance().getCurrentThreadHeap() != nullptr) {
        enqueue(b);
    } else {
        runRelease(b);
    }
}

void unrefFromCollector(Buffer* b) {
    if (b == nullptr || b->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    enqueue(b);
}

void disarm(Buffer* b) {
    b->release = nullptr;
    b->checked = false;
}

void runQueued() {
    Queue& q = queue();
    if (q.count.load(std::memory_order_acquire) == 0) return;
    std::vector<Buffer*> items;
    {
        std::lock_guard<std::mutex> lock(q.mutex);
        items.swap(q.items);
        q.count.store(0, std::memory_order_release);
    }
    for (Buffer* b : items) runRelease(b);
}

bool hasQueued() { return queue().count.load(std::memory_order_acquire) != 0; }

void setCheckLentForTest(bool on) { g_checkLent.store(on ? 1 : 0, std::memory_order_relaxed); }

size_t liveBuffers() { return g_live.load(std::memory_order_relaxed); }
size_t releasesRun() { return g_released.load(std::memory_order_relaxed); }

}  // namespace ext
}  // namespace Elm
