// The fixture and the coverage of the external body tests; ExternalBodyTest.hpp says why they exist.
//
// In most tests the host is played by `Lent`, a patterned buffer whose release function counts its calls and records
// the thread, and the lend is 64 KiB. A release caused by a collection, or by a drop on a thread that has a heap, only
// joins a queue, so a test that expects one calls `ext::runQueued()` itself, as an event loop would.
//
// What the tests establish:
//
//   - A Bytes value that nothing holds loses its heap entry at the next minor collection. Its release is then queued,
//     not yet called, and is called exactly once, by the thread that runs the queue.
//   - A rooted value reads the same memory after each of six minors, by which time it is old, and after two majors.
//     Once it is dropped, a minor does not release it and a major does.
//   - A value reads the same memory after a compaction has been requested and has finished.
//   - A lent String has the host's address and gives the right text through `StringOps::forEachSegment`.
//   - A snapshot made by `retain`, and the value `materialize` makes from it, read the host's memory too, and the
//     release waits until the original, the snapshot and the copy have all gone.
//   - A 1 MiB body written by a snapshot builder is handed to the heap at the same address, outlives the snapshot, and
//     gives its chunk back when the heap value dies.
//   - A builder calls no release for a lend it refuses because of the expected type, a null address or an earlier
//     failure. A 100-byte lend is released, and the value made from it has no external body. A 64 KiB lend becomes an
//     external body of a snapshot, and the heap value made from that reads it in place. A snapshot builder destroyed
//     unfinished releases what it was lent.
//   - Dropping the last snapshot of a lend on a thread with no heap releases it there, without the queue.
//   - With the `ECO_CHECK_LENT` check on, a process in which lent memory changed ends with SIGABRT, and one in which it
//     did not change ends normally. On Windows this test checks nothing.
//   - While 10,240 values of 1 MiB are lent and dropped, with the queue run after each, fewer than 512 buffers are left
//     alive by any of those runs, and none at the end.
//
// Among what is not tested:
//
//   - whether the compaction moved anything: it finishes at once if it finds no block worth emptying;
//   - the contents of Bytes made from lent memory, which no test compares with what was lent: the checks are of the
//     address, in most cases with the length, and for the copy of the 100-byte lend only that it has no external body;
//   - operations on a lent String that slice or flatten it;
//   - a lend that fails after the builder has made its buffer, such as when snapshot space runs out;
//   - the message printed when lent memory has changed;
//   - the process's resident memory, for which the count of live buffers stands in.

#include "ExternalBodyTest.hpp"

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "DynamicBuilder.hpp"
#include "ExternalBody.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "OldGenSpace.hpp"
#include "SnapshotSpace.hpp"
#include "SnapshotStore.hpp"
#include "StringOps.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"
#include "TypeGraphFixture.hpp"

using namespace Elm;

namespace {

/// The size in bytes of the lend in most tests. It is above the default large-object threshold, so a builder that
/// accepts the lend keeps it in place instead of copying it.
constexpr size_t kLend = 64 * 1024;

/// A buffer that the host lends, with a record of its releases.
///
/// Its address is the context of the release function, so it must stay where it is until the release has been called.
struct Lent {
    std::vector<uint8_t> bytes;
    std::atomic<int> releases{0};
    std::thread::id releasedOn;   ///< The thread of the latest release; no thread before the first.
    /// Creates a buffer of `n` bytes in a pattern that starts at `seed` and goes up by 7, modulo 256.
    explicit Lent(size_t n, uint8_t seed = 1) : bytes(n) {
        for (size_t i = 0; i < n; ++i) bytes[i] = static_cast<uint8_t>(seed + i * 7);
    }
    /// Records a release of the `Lent` at `p`, which must not be null. It is the release function given with a lend,
    /// and frees nothing.
    static void release(void* p) {
        auto* l = static_cast<Lent*>(p);
        l->releasedOn = std::this_thread::get_id();
        l->releases.fetch_add(1);
    }
};

/// Returns a new Bytes value that reads the memory of `l` in place. The size of `l` should be at least the large-object
/// threshold, which is not checked.
///
/// `l` must outlive the release. The call may collect, and the returned word is stale after the next collection unless
/// it is rooted.
HPointer lendBytes(Lent& l) {
    ext::Buffer* buf = ext::make(l.bytes.data(), l.bytes.size(), &Lent::release, &l, /*hostLent=*/true);
    return Allocator::instance().allocExternalLarge(false, buf, l.bytes.data(), l.bytes.size());
}

/// Returns whether the Bytes value `hp` has an external body with the address and length of the memory of `l`. The
/// bytes themselves are not compared. `hp` must be current and must not be an embedded constant.
bool readsInPlace(HPointer hp, const Lent& l) {
    void* obj = Allocator::resolveFast(hp);
    if (!hasExternalBody(getHeader(obj))) return false;
    alloc::ByteBufferView v = alloc::byteBufferView(obj);
    return v.data == l.bytes.data() && v.length == l.bytes.size();
}

/// Runs a minor collection, a major and another minor, which the tests expect to free a dropped value, young or old.
void collectAll(Allocator& alloc) {
    alloc.minorGC();
    alloc.majorGC();
    alloc.minorGC();
}

}  // namespace

/// Checks that a minor removes the heap entry of a value nothing holds and queues the release without calling it, that
/// `ext::runQueued` then calls it on this thread, and that later collections do not call it again.
Testing::TestCase testExternalYoungDeath("ExternalBody: a dead young value is released from the queue", []() {
    auto& alloc = initAllocator();
    Lent l(kLend);
    {
        HPointer v = lendBytes(l);
        TEST_ASSERT(readsInPlace(v, l));
        TEST_ASSERT(alloc.getCurrentThreadHeap()->getOldGen().externalEntryCount() == 1);
    }
    alloc.minorGC();
    TEST_ASSERT(l.releases.load() == 0);
    TEST_ASSERT(ext::hasQueued());
    TEST_ASSERT(alloc.getCurrentThreadHeap()->getOldGen().externalEntryCount() == 0);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
    TEST_ASSERT(l.releasedOn == std::this_thread::get_id());
    alloc.minorGC();
    alloc.majorGC();
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
});

/// Checks that a rooted value reads the same memory after each of six minors and after two majors. It is old after the
/// minors, and once it is dropped a minor does not release it and a major does.
Testing::TestCase testExternalKeptThroughCollections("ExternalBody: a kept value outlives minors, promotion and majors", []() {
    auto& alloc = initAllocator();
    Lent l(kLend);
    HPointer v = lendBytes(l);
    alloc.getRootSet().addRoot(&v);
    for (int i = 0; i < 6; ++i) {   // More than promotion needs.
        alloc.minorGC();
        TEST_ASSERT(readsInPlace(v, l));
    }
    TEST_ASSERT(!alloc.getCurrentThreadHeap()->isInNursery(Allocator::resolveFast(v)));
    alloc.majorGC();
    alloc.majorGC();
    ext::runQueued();
    TEST_ASSERT(readsInPlace(v, l));
    TEST_ASSERT(l.releases.load() == 0);
    alloc.getRootSet().removeRoot(&v);
    alloc.minorGC();
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 0);
    alloc.majorGC();
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
});

/// Checks that, after a compaction of the old generation, a rooted external value reads the same memory and has not
/// been released, and that the Ints kept beside it have their values. The value is released once it is dropped.
///
/// Whether the compaction moved anything is not checked.
Testing::TestCase testExternalCompaction("ExternalBody: a compaction leaves an external value in place", []() {
    using OA = OldGenSpaceTestAccess;
    auto& alloc = initAllocator();
    OldGenSpace& og = alloc.getCurrentThreadHeap()->getOldGen();
    Lent l(kLend);
    HPointer v = lendBytes(l);
    alloc.getRootSet().addRoot(&v);
    // Neighbours for the value, half of them dropped later, to give the compaction garbage to squeeze out.
    std::vector<HPointer> keep(2000);
    for (auto& k : keep) alloc.getRootSet().addRoot(&k);
    for (size_t i = 0; i < keep.size(); ++i) keep[i] = alloc::allocInt(static_cast<i64>(i));
    for (int i = 0; i < 6; ++i) alloc.minorGC();
    for (size_t i = 0; i < keep.size(); i += 2) keep[i] = alloc::listNil();
    alloc.majorGC();
    OA::scheduleCompaction(og);
    for (int guard = 0; OA::getCompactPhase(og) != CompactionPhase::Idle && guard < 100000; ++guard) {
        OA::incrementalCompactionSlice(og, 256);
    }
    TEST_ASSERT(OA::getCompactPhase(og) == CompactionPhase::Idle);
    TEST_ASSERT(readsInPlace(v, l));
    for (size_t i = 1; i < keep.size(); i += 2) {
        TEST_ASSERT(static_cast<ElmInt*>(Allocator::resolveFast(keep[i]))->value == static_cast<i64>(i));
    }
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 0);
    for (auto& k : keep) alloc.getRootSet().removeRoot(&k);
    alloc.getRootSet().removeRoot(&v);
    alloc.majorGC();
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
});

/// Checks that a lent String of 40,000 units, after a minor, is a large String with an external body at the host's
/// address, that `StringOps::forEachSegment` gives its text, and that it is released once dropped. No other String
/// operation is tried.
Testing::TestCase testExternalString("ExternalBody: a lent String reads in place", []() {
    auto& alloc = initAllocator();
    std::u16string text(40000, u'x');
    for (size_t i = 0; i < text.size(); ++i) text[i] = static_cast<char16_t>(u'a' + i % 26);
    std::atomic<int> released{0};
    ext::Buffer* buf = ext::make(text.data(), text.size() * 2,
                                 [](void* c) { static_cast<std::atomic<int>*>(c)->fetch_add(1); }, &released, true);
    HPointer s = alloc.allocExternalLarge(true, buf, text.data(), text.size());
    alloc.getRootSet().addRoot(&s);
    alloc.minorGC();
    void* obj = Allocator::resolveFast(s);
    TEST_ASSERT(getHeader(obj)->tag == Tag_LargeStringHeader && hasExternalBody(getHeader(obj)));
    TEST_ASSERT(largeStringChars(static_cast<LargeStringHeader*>(obj)) == reinterpret_cast<u16*>(text.data()));
    std::u16string read;
    StringOps::forEachSegment(obj, [&](const u16* p, u32 n) { read.append(reinterpret_cast<const char16_t*>(p), n); });
    TEST_ASSERT(read == text);
    alloc.getRootSet().removeRoot(&s);
    collectAll(alloc);
    ext::runQueued();
    TEST_ASSERT(released.load() == 1);
});

/// Checks that the snapshot `retain` makes of an external value, and the separate heap value `materialize` makes from
/// that, both read the host's memory, and that the release comes only when the original, the snapshot and the copy have
/// gone.
Testing::TestCase testExternalSnapshotShares("ExternalBody: retain and materialize share the buffer", []() {
    auto& alloc = initAllocator();
    Lent l(kLend);
    HPointer v = lendBytes(l);
    alloc.getRootSet().addRoot(&v);
    std::string err;
    snapshot::Snapshot* s = snapshot::retain(tg::Slot{hpBits(v), 0, tg::kNoType}, &err);
    TEST_ASSERT(s != nullptr);
    void* sobj = hpToAddr(hpFromBits(s->root.bits));
    TEST_ASSERT(SnapshotSpace::instance().contains(sobj) && hasExternalBody(getHeader(sobj)));
    TEST_ASSERT(alloc::byteBufferView(sobj).data == l.bytes.data());
    HPointer m = hpFromBits(snapshot::materialize(*s).bits);
    alloc.getRootSet().addRoot(&m);
    TEST_ASSERT(readsInPlace(m, l));
    TEST_ASSERT(Allocator::resolveFast(m) != Allocator::resolveFast(v));
    alloc.getRootSet().removeRoot(&v);
    collectAll(alloc);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 0);   // The snapshot and the copy hold it.
    snapshot::unref(s);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 0);   // The copy holds it.
    TEST_ASSERT(readsInPlace(m, l));
    alloc.getRootSet().removeRoot(&m);
    collectAll(alloc);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
});

/// Checks that a 1 MiB body written into a snapshot has a chunk of its own, that `materialize` makes a heap value
/// reading it at the same address, that it is still readable after the snapshot has gone, and that one chunk is given
/// back when the heap value dies.
///
/// After the snapshot has gone, one byte in every 4093 is compared.
Testing::TestCase testExternalSnapshotHandOver("ExternalBody: a snapshot's own-chunk body is handed over", []() {
    auto& alloc = initAllocator();
    const size_t n = 1 << 20;
    dyn::BasicBuilder<snapshot::SnapshotStore> b(snapshot::SnapshotStore{}, tg::kNoType);
    TEST_ASSERT(b.putBytesFill(n, [](uint8_t* out, size_t cap, void*) {
        for (size_t i = 0; i < cap; ++i) out[i] = static_cast<uint8_t>(i * 3);
        return cap;
    }, nullptr));
    tg::Slot root;
    TEST_ASSERT(b.finishSlot(&root));
    snapshot::Snapshot* s = b.store().release();
    s->root = root;
    TEST_ASSERT(s->ownBodies.size() == 1);
    const void* body = s->ownBodies[0].first;
    HPointer m = hpFromBits(snapshot::materialize(*s).bits);
    alloc.getRootSet().addRoot(&m);
    void* obj = Allocator::resolveFast(m);
    TEST_ASSERT(hasExternalBody(getHeader(obj)));
    TEST_ASSERT(alloc::byteBufferView(obj).data == body);
    snapshot::unref(s);
    ext::runQueued();
    const size_t chunksHeld = SnapshotSpace::instance().liveChunks();   // Includes the body's chunk.
    const u8* p = alloc::byteBufferView(Allocator::resolveFast(m)).data;
    bool same = true;
    for (size_t i = 0; i < n; i += 4093) same = same && p[i] == static_cast<uint8_t>(i * 3);
    TEST_ASSERT(same);
    alloc.getRootSet().removeRoot(&m);
    collectAll(alloc);
    ext::runQueued();
    TEST_ASSERT(SnapshotSpace::instance().liveChunks() == chunksHeld - 1);
});

/// Checks what becomes of memory lent to a builder: refused, it is not released; small, it is released, and the value
/// made from it has no external body; large, in a snapshot, it is one of the snapshot's external bodies, is read in
/// place by the heap value made from it, and is released when both have gone. A snapshot builder destroyed before it is
/// finished releases a lend it had accepted.
///
/// Lends that a builder refuses after making a buffer for them are not tried, nor is a large lend that a heap builder
/// accepts. The copy of the small lend is not compared with what was lent.
Testing::TestCase testExternalBuilderLent("ExternalBody: builder lends: refused, small and large", []() {
    auto& alloc = initAllocator();
    {
        // Refused because an Int is expected, because the address is null, and because the second builder has failed.
        fixture::FixtureGraph fg;
        const uint32_t tInt = fg.prim(EcoPrimKind::Int);
        fixture::ScopedGraph scope(fg.finish());
        Lent l(kLend);
        dyn::Builder typed(dyn::HeapStore{}, tInt);
        TEST_ASSERT(!typed.putBytesLent(l.bytes.data(), l.bytes.size(), &Lent::release, &l));
        dyn::Builder b(dyn::HeapStore{}, tg::kNoType);
        TEST_ASSERT(!b.putBytesLent(nullptr, 5, &Lent::release, &l));
        TEST_ASSERT(!b.putBytesLent(l.bytes.data(), l.bytes.size(), &Lent::release, &l));
        ext::runQueued();
        TEST_ASSERT(l.releases.load() == 0);
    }
    {
        // Small. The builder drops the buffer at once, but this thread has a heap, so the release waits in the queue.
        Lent l(100);
        dyn::Builder b(dyn::HeapStore{}, tg::kNoType);
        TEST_ASSERT(b.putBytesLent(l.bytes.data(), l.bytes.size(), &Lent::release, &l));
        HPointer out;
        TEST_ASSERT(b.finish(&out));
        TEST_ASSERT(!hasExternalBody(getHeader(Allocator::resolveFast(out))));
        ext::runQueued();
        TEST_ASSERT(l.releases.load() == 1);
    }
    {
        // Large, into a snapshot.
        Lent l(kLend);
        dyn::BasicBuilder<snapshot::SnapshotStore> b(snapshot::SnapshotStore{}, tg::kNoType);
        TEST_ASSERT(b.putBytesLent(l.bytes.data(), l.bytes.size(), &Lent::release, &l));
        tg::Slot root;
        TEST_ASSERT(b.finishSlot(&root));
        snapshot::Snapshot* s = b.store().release();
        s->root = root;
        TEST_ASSERT(s->externals.size() == 1);
        HPointer m = hpFromBits(snapshot::materialize(*s).bits);
        alloc.getRootSet().addRoot(&m);
        TEST_ASSERT(readsInPlace(m, l));
        snapshot::unref(s);
        ext::runQueued();
        TEST_ASSERT(l.releases.load() == 0);
        alloc.getRootSet().removeRoot(&m);
        collectAll(alloc);
        ext::runQueued();
        TEST_ASSERT(l.releases.load() == 1);
    }
    {
        // Accepted by a snapshot builder that is destroyed unfinished.
        Lent l(kLend);
        {
            dyn::BasicBuilder<snapshot::SnapshotStore> b(snapshot::SnapshotStore{}, tg::kNoType);
            TEST_ASSERT(b.putBytesLent(l.bytes.data(), l.bytes.size(), &Lent::release, &l));
        }
        ext::runQueued();
        TEST_ASSERT(l.releases.load() == 1);
    }
});

/// Checks that when a thread with no heap drops the last reference to a snapshot holding a lend, the release is called
/// on that thread and nothing is left in the queue.
Testing::TestCase testExternalReleaseOnHostThread("ExternalBody: an owned value released off the eco thread releases there", []() {
    initAllocator();
    Lent l(kLend);
    dyn::BasicBuilder<snapshot::SnapshotStore> b(snapshot::SnapshotStore{}, tg::kNoType);
    TEST_ASSERT(b.putBytesLent(l.bytes.data(), l.bytes.size(), &Lent::release, &l));
    tg::Slot root;
    TEST_ASSERT(b.finishSlot(&root));
    snapshot::Snapshot* s = b.store().release();
    s->root = root;
    std::thread::id host;
    std::thread t([&] {
        host = std::this_thread::get_id();
        snapshot::unref(s);
    });
    t.join();
    TEST_ASSERT(l.releases.load() == 1);
    TEST_ASSERT(l.releasedOn == host);
    TEST_ASSERT(!ext::hasQueued());
});

/// Checks that, with the check of lent memory on, a process that changes a lent byte before the release ends with
/// SIGABRT, and one that does not change it releases the memory and exits with 0.
///
/// Each case runs in a forked child, whose standard error is discarded unless `ECO_TEST_CHILD_STDERR` is set. The
/// message is not checked. The test does nothing on Windows.
Testing::TestCase testExternalCheckLent("ExternalBody: ECO_CHECK_LENT catches a write to lent memory", []() {
#if defined(_WIN32)
    return;
#else
    auto run = [](bool write) {
        std::fflush(stdout);
        std::fflush(stderr);
        pid_t pid = fork();
        if (pid == 0) {
            if (std::getenv("ECO_TEST_CHILD_STDERR") == nullptr) {
                int fd = open("/dev/null", O_WRONLY);
                if (fd >= 0) dup2(fd, 2);
            }
            ext::setCheckLentForTest(true);
            auto& alloc = initAllocator();
            Lent l(kLend);
            (void)lendBytes(l);
            if (write) l.bytes[1234] ^= 0xFF;
            alloc.minorGC();
            ext::runQueued();
            _exit(l.releases.load() == 1 ? 0 : 3);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        return st;
    };
    const int clean = run(false);
    TEST_ASSERT(WIFEXITED(clean) && WEXITSTATUS(clean) == 0);
    const int dirty = run(true);
    TEST_ASSERT(WIFSIGNALED(dirty) && WTERMSIG(dirty) == SIGABRT);
#endif
});

/// Checks that lent garbage does not pile up: 10,240 values of 1 MiB are made and dropped, the queue is run after each,
/// and no run leaves 512 buffers or more alive. None is left after a last minor and run.
///
/// Memory lent to the heap counts towards the bytes allocated outside the nursery, and enough of those bring on a minor
/// collection. The test itself asks for none during the loop. The process's resident memory is not measured.
Testing::TestCase testExternalPressure("ExternalBody: 10 GiB of lent garbage stays bounded", []() {
    auto& alloc = initAllocator();
    struct Host {
        // Frees `p`, the lent memory itself.
        static void release(void* p) { std::free(p); }
    };
    const size_t n = size_t(1) << 20;
    const size_t count = 10240;
    size_t peakLive = 0;
    for (size_t i = 0; i < count; ++i) {
        auto* p = static_cast<uint8_t*>(std::malloc(n));
        TEST_ASSERT(p != nullptr);
        std::memset(p, static_cast<int>(i), n);
        ext::Buffer* buf = ext::make(p, n, &Host::release, p, true);
        HPointer v = alloc.allocExternalLarge(false, buf, p, n);
        TEST_ASSERT(alloc::byteBufferView(Allocator::resolveFast(v)).data == p);
        ext::runQueued();
        peakLive = std::max(peakLive, ext::liveBuffers());
    }
    alloc.minorGC();
    ext::runQueued();
    // The bound is loose: how many values are lent between minors depends on the size of the nursery.
    TEST_ASSERT(peakLive < 512);
    TEST_ASSERT(ext::liveBuffers() == 0);
});
