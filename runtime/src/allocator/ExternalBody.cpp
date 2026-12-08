// External bodies' buffers and their release queue (ExternalBody.hpp, HEAP_097).

#include "ExternalBody.hpp"

#include "Allocator.hpp"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

namespace Elm {
namespace ext {

namespace {

std::atomic<size_t> g_live{0};
std::atomic<size_t> g_released{0};

// The releases waiting for the event loop.
struct Queue {
    std::mutex mutex;
    std::vector<Buffer*> items;
    std::atomic<size_t> count{0};
};

Queue& queue() {
    // Leaked on purpose: a release may be queued by a thread's teardown after static destructors have begun.
    static Queue* q = new Queue();
    return *q;
}

// -1: not yet read from the environment; else whether ECO_CHECK_LENT=1 hashes lent memory at lend and release.
std::atomic<int> g_checkLent{-1};

bool checkLent() {
    int on = g_checkLent.load(std::memory_order_relaxed);
    if (on < 0) {
        const char* v = std::getenv("ECO_CHECK_LENT");
        on = (v != nullptr && v[0] == '1') ? 1 : 0;
        g_checkLent.store(on, std::memory_order_relaxed);
    }
    return on != 0;
}

// FNV-1a over the bytes.
uint64_t hashBytes(const void* data, size_t n) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

// Calls `b`'s release, if it has one, after the ECO_CHECK_LENT check, and frees `b`.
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
