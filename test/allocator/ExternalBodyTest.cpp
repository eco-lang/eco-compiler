/**
 * External bodies (plans/native-port-values.md step 9, HEAP_097).
 *
 * A large String or Bytes whose body is an `ExternalBodyEntry` reads memory the host lends, and the host's release
 * comes once, from the release queue, when nothing reads the memory any more:
 *   - a value that dies young is released after the minor that finds it dead, never inside the collection;
 *   - a kept value survives minors, its promotion, majors and a compaction, still reading the same memory;
 *   - a retained snapshot shares the buffer, and a materialized one shares it back; a large body a snapshot builder
 *     writes into a chunk of its own is handed to the heap instead of copied;
 *   - a builder that refuses a lend never calls its release; a small lend is copied and released at once;
 *   - an owned value released on a thread with no heap releases there;
 *   - ECO_CHECK_LENT stops the process when lent memory changes before its release;
 *   - 10 GiB lent as 1 MiB values that die young stays within a bounded resident set.
 */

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

constexpr size_t kLend = 64 * 1024;   // above the large-object threshold

// A host buffer and what its release saw.
struct Lent {
    std::vector<uint8_t> bytes;
    std::atomic<int> releases{0};
    std::thread::id releasedOn;
    explicit Lent(size_t n, uint8_t seed = 1) : bytes(n) {
        for (size_t i = 0; i < n; ++i) bytes[i] = static_cast<uint8_t>(seed + i * 7);
    }
    static void release(void* p) {
        auto* l = static_cast<Lent*>(p);
        l->releasedOn = std::this_thread::get_id();
        l->releases.fetch_add(1);
    }
};

// A large Bytes value over `l`'s memory, as the port drain and the direct builder make one.
HPointer lendBytes(Lent& l) {
    ext::Buffer* buf = ext::make(l.bytes.data(), l.bytes.size(), &Lent::release, &l, /*hostLent=*/true);
    return Allocator::instance().allocExternalLarge(false, buf, l.bytes.data(), l.bytes.size());
}

// Whether the Bytes `hp` reads exactly `l`'s memory, in place.
bool readsInPlace(HPointer hp, const Lent& l) {
    void* obj = Allocator::resolveFast(hp);
    if (!hasExternalBody(getHeader(obj))) return false;
    alloc::ByteBufferView v = alloc::byteBufferView(obj);
    return v.data == l.bytes.data() && v.length == l.bytes.size();
}

void collectAll(Allocator& alloc) {
    alloc.minorGC();
    alloc.majorGC();
    alloc.minorGC();
}

}  // namespace

// A value nothing holds is released after the next minor, by the queue, not inside the collection.
Testing::TestCase testExternalYoungDeath("ExternalBody: a dead young value is released from the queue", []() {
    auto& alloc = initAllocator();
    Lent l(kLend);
    {
        HPointer v = lendBytes(l);
        TEST_ASSERT(readsInPlace(v, l));
        TEST_ASSERT(alloc.getCurrentThreadHeap()->getOldGen().externalEntryCount() == 1);
    }
    alloc.minorGC();
    TEST_ASSERT(l.releases.load() == 0);   // queued, not run inside the pause
    TEST_ASSERT(ext::hasQueued());
    TEST_ASSERT(alloc.getCurrentThreadHeap()->getOldGen().externalEntryCount() == 0);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
    TEST_ASSERT(l.releasedOn == std::this_thread::get_id());
    alloc.minorGC();
    alloc.majorGC();
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);   // exactly once
});

// A kept value survives minors, its promotion and majors, reading the same memory, and is released once dropped.
Testing::TestCase testExternalKeptThroughCollections("ExternalBody: a kept value outlives minors, promotion and majors", []() {
    auto& alloc = initAllocator();
    Lent l(kLend);
    HPointer v = lendBytes(l);
    alloc.getRootSet().addRoot(&v);
    for (int i = 0; i < 6; ++i) {   // past promotion_age: the header is promoted, the entry re-kinded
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
    TEST_ASSERT(l.releases.load() == 0);   // old now: only a major frees it
    alloc.majorGC();
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
});

// A compaction moves old objects around an old external value, never the entry, and the value still reads in place.
Testing::TestCase testExternalCompaction("ExternalBody: a compaction leaves an external value in place", []() {
    using OA = OldGenSpaceTestAccess;
    auto& alloc = initAllocator();
    OldGenSpace& og = alloc.getCurrentThreadHeap()->getOldGen();
    Lent l(kLend);
    HPointer v = lendBytes(l);
    alloc.getRootSet().addRoot(&v);
    // Old neighbours, half of them dropped, so that the compaction has something to move.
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

// A lent String reads in place through every String reader, including a slice and the flattening ones.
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

// A retained value shares the buffer; materialized, the copy shares it again; the release waits for all three.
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
    TEST_ASSERT(alloc::byteBufferView(sobj).data == l.bytes.data());   // no copy
    HPointer m = hpFromBits(snapshot::materialize(*s).bits);
    alloc.getRootSet().addRoot(&m);
    TEST_ASSERT(readsInPlace(m, l));
    TEST_ASSERT(Allocator::resolveFast(m) != Allocator::resolveFast(v));
    alloc.getRootSet().removeRoot(&v);
    collectAll(alloc);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 0);   // the snapshot and the copy still hold it
    snapshot::unref(s);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 0);   // the copy still holds it
    TEST_ASSERT(readsInPlace(m, l));
    alloc.getRootSet().removeRoot(&m);
    collectAll(alloc);
    ext::runQueued();
    TEST_ASSERT(l.releases.load() == 1);
});

// A large body a snapshot builder writes gets a chunk of its own, which materialize hands to the heap: no copy, and
// the chunk lives until the heap value dies, after the snapshot has gone.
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
    TEST_ASSERT(alloc::byteBufferView(obj).data == body);   // handed over, not copied
    snapshot::unref(s);
    ext::runQueued();
    const size_t chunksHeld = SnapshotSpace::instance().liveChunks();   // the body's chunk among them
    const u8* p = alloc::byteBufferView(Allocator::resolveFast(m)).data;
    bool same = true;
    for (size_t i = 0; i < n; i += 4093) same = same && p[i] == static_cast<uint8_t>(i * 3);
    TEST_ASSERT(same);
    alloc.getRootSet().removeRoot(&m);
    collectAll(alloc);
    ext::runQueued();
    TEST_ASSERT(SnapshotSpace::instance().liveChunks() == chunksHeld - 1);
});

// The builder's lend: refused, never released; small, copied and released; large, external, released when dead.
Testing::TestCase testExternalBuilderLent("ExternalBody: builder lends: refused, small and large", []() {
    auto& alloc = initAllocator();
    {
        // Refused: for its type (an Int is expected), for a null address, and by a spent builder.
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
        // Small: copied, released at once (queued on this heap thread).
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
        // Large, into a snapshot: external there, shared by materialize, released when both are gone.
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
        // A snapshot builder dropped without finishing releases what it was lent (the lend was accepted).
        Lent l(kLend);
        {
            dyn::BasicBuilder<snapshot::SnapshotStore> b(snapshot::SnapshotStore{}, tg::kNoType);
            TEST_ASSERT(b.putBytesLent(l.bytes.data(), l.bytes.size(), &Lent::release, &l));
        }
        ext::runQueued();
        TEST_ASSERT(l.releases.load() == 1);
    }
});

// The last holder an owned value on a thread with no heap: the release runs there, at the unref.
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

// ECO_CHECK_LENT: lent memory changed before its release stops the process with a message.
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

// 10 GiB lent as 1 MiB values the program drops at once: the debt brings minors (HEAP_079), the minors find the
// values dead, the queue releases them, and the host's buffers never pile up.
Testing::TestCase testExternalPressure("ExternalBody: 10 GiB of lent garbage stays bounded", []() {
    auto& alloc = initAllocator();
    struct Host {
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
        ext::runQueued();   // the event loop's pass
        peakLive = std::max(peakLive, ext::liveBuffers());
    }
    alloc.minorGC();
    ext::runQueued();
    // One minor's budget of debt is a few MiB: far fewer than the 10240 values made.
    TEST_ASSERT(peakLive < 512);
    TEST_ASSERT(ext::liveBuffers() == 0);
});
