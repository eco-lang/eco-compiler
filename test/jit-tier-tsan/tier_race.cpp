// Tier publication under ThreadSanitizer (plans/eco-run-tiering-03-concurrent-publication.md,
// Step 10, HEAP_105) and hot detection beside it (plans/eco-run-tiering-05-hot-sampler.md,
// SYS_014). Eleven arms (swap, lazy and profile below), each printing "ok <arm>":
//
// - slots: smoke only. EcoSlot.h compiles and runs here; one writer stores 10^6 values into a
//   slot while four readers load it, and every value read is one of the two bodies. The
//   operations are atomic, so this arm can report no ordering mistake.
// - slab-pages: a protocol check. One thread runs 10,000 FreshPages links with random code and
//   data sizes while another reads `CodeSlab::pageStates()` and requires that no page holding
//   finished code ever became writable and no page holding data ever became executable. The
//   control runs the same links packed, where the first must happen.
// - coresync: CoreSync's registration state, written by `registerProcess` and read by
//   `registered` and `beforeRedirect` on four threads.
// - stackmap: one thread adds 2,000 sections while four threads take a lookup and require the
//   record of every section added before it (HEAP_100).
// - index: one thread adds 100,000 records to a `UnitCodeIndex`, as the publication hook does,
//   while another looks addresses up, as the monitor does; every record the writer has
//   announced is found by a lookup made afterwards, and the reader's last pass finds them all.
// - ring: one thread pushes a million entries into a `SampleRing`, standing in for the signal
//   handler, while another pops them; the entries pushed and not dropped arrive whole, once and
//   in order.
// - count: the counting detector's reader (CGEN_108). One thread raises the words of a counter
//   page (a `CodeSlab` allocation) while a `HotMonitor` thread scans them through a
//   `CountSource`, a third thread reads the source's and the monitor's counters, and the
//   mutator's side stops the monitor. Every unit raised to the threshold gets one verdict and
//   no other unit gets one. The writer stores with a relaxed atomic store: it stands in for
//   JIT code's plain store, which ThreadSanitizer cannot see (the read beside it is a relaxed
//   load of an aligned word, and a count is a heuristic), so the arm checks the reader's and
//   the monitor's own state, not that store.
// - either: the either detector's shared state (CGEN_108, `EitherSource`). The count arm's
//   writer and page again, with a second source beside the `CountSource` that stands in for the
//   sampler: it names every fifth unit once the unit's word passed half the threshold, so the
//   two sources race to give those units their verdict. A third thread reads which source gave
//   each verdict, the per-source totals and whether sampling runs, while the monitor polls and
//   the mutator's side stops it. Every unit either source names gets exactly one verdict and
//   one source, and the per-source totals add up to the monitor's.
//
// ThreadSanitizer sees neither JIT-emitted code nor mprotect nor instruction fetch: see
// CMakeLists.txt for the cases that cover those. Pass: every arm's line, "ok", exit 0, and no
// ThreadSanitizer warning.

#include "CodeSlab.h"
#include "EcoCoreSync.h"
#include "EcoHotSampler.h"
#include "EcoSlot.h"
#include "EcoLoopSwapPage.h"
#include "EcoUnitCounters.h"
#include "EcoUnitProfile.h"
#include "StackMap.hpp"

#include <atomic>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

[[noreturn]] void fail(const char *arm, const std::string &what) {
    std::fprintf(stderr, "FAILED %s: %s\n", arm, what.c_str());
    std::exit(1);
}

// ---- slots ------------------------------------------------------------------------------------

void armSlots() {
    constexpr uint64_t kBodyA = 0x1000, kBodyB = 0x2000;
    uint64_t slot = kBodyA;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> wrong{0}, reads{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t)
        readers.emplace_back([&] {
            uint64_t n = 0, bad = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                const uint64_t v = eco::jit::slotLoad(&slot);
                bad += v != kBodyA && v != kBodyB;
                ++n;
            }
            wrong.fetch_add(bad);
            reads.fetch_add(n);
        });
    for (int k = 0; k < 1000000; ++k) eco::jit::slotStore(&slot, k & 1 ? kBodyA : kBodyB);
    stop = true;
    for (std::thread &t : readers) t.join();
    if (wrong.load() != 0) fail("slots", std::to_string(wrong.load()) + " torn values");
    if (reads.load() == 0) fail("slots", "the readers never ran");
    std::printf("ok slots\n");
}

// ---- slab-pages -------------------------------------------------------------------------------

struct Violations {
    uint64_t codeMadeWritable = 0, dataMadeExecutable = 0, codePages = 0, dataPages = 0;
    uint64_t wrongProtection = 0;
};

Violations violationsOf(const eco::jit::CodeSlab &slab) {
    Violations v;
    for (const eco::jit::CodeSlab::PageState &p : slab.pageStates()) {
        v.codeMadeWritable += p.codeMadeWritable;
        v.dataMadeExecutable += p.dataMadeExecutable;
        v.codePages += p.code;
        v.dataPages += p.data;
        v.wrongProtection += p.code && p.protection != eco::jit::CodeSlab::PageState::ReadExecute;
        v.wrongProtection += p.data && p.protection != eco::jit::CodeSlab::PageState::ReadWrite;
    }
    return v;
}

// Runs `links` links with `placement` on a tracked slab, with a second thread reading the page
// states throughout when `withReader`. Returns the violations at the end.
Violations slabLinks(eco::jit::LinkPlacement placement, int links, bool withReader) {
    auto slabOr = eco::jit::CodeSlab::create(256ull << 20);
    if (!slabOr) fail("slab-pages", "cannot reserve the slab: " + llvm::toString(slabOr.takeError()));
    eco::jit::CodeSlab &slab = **slabOr;
    slab.trackPages();
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> seenWritable{0}, seenExecutable{0}, snapshots{0};
    std::atomic<int> done{0};
    std::thread reader;
    if (withReader)
        reader = std::thread([&] {
            int last = -1;
            while (!stop.load(std::memory_order_acquire)) {
                const int now = done.load(std::memory_order_acquire);
                if (now == last) {
                    std::this_thread::yield();
                    continue;
                }
                last = now;
                // A snapshot at any moment, a window open or not: the two flags are sticky.
                const Violations v = violationsOf(slab);
                seenWritable.fetch_add(v.codeMadeWritable);
                seenExecutable.fetch_add(v.dataMadeExecutable);
                snapshots.fetch_add(1);
                (void)slab.freeBytes();
                (void)slab.usedBytes();
            }
        });
    std::mt19937 rng(11);
    for (int j = 0; j < links; ++j) {
        const uint64_t code = 1 + rng() % 6000, data = rng() % 2000;
        if (std::string e = slab.prepareLink(code + data + 8192, placement); !e.empty())
            fail("slab-pages", "prepareLink: " + e);
        uint8_t *c = slab.allocateCode(code, 16);
        uint8_t *d = data ? slab.allocateData(data, 8) : nullptr;
        if (!c || (data && !d)) fail("slab-pages", "the slab is full");
        std::memset(c, 0xCC, code);
        if (d) std::memset(d, 1, data);
        if (j % 3 != 0 && !slab.sealCode(c, code)) fail("slab-pages", "sealCode failed");
        if (!slab.endLink()) fail("slab-pages", "endLink failed");
        done.store(j + 1, std::memory_order_release);
    }
    stop.store(true, std::memory_order_release);
    if (reader.joinable()) reader.join();
    Violations v = violationsOf(slab);
    if (withReader) {
        if (snapshots.load() == 0) fail("slab-pages", "the reader took no snapshot");
        if (seenWritable.load() != 0 || seenExecutable.load() != 0)
            fail("slab-pages", "the reader saw a page of finished code made writable or a data page made executable");
    }
    return v;
}

void armSlabPages() {
    const Violations fresh = slabLinks(eco::jit::LinkPlacement::FreshPages, 10000, true);
    if (fresh.codePages < 10000) fail("slab-pages", "fewer code pages than links");
    if (fresh.codeMadeWritable != 0)
        fail("slab-pages", std::to_string(fresh.codeMadeWritable) + " pages of finished code became writable under FreshPages");
    if (fresh.dataMadeExecutable != 0) fail("slab-pages", "a data page became executable");
    if (fresh.wrongProtection != 0) fail("slab-pages", "a page ended with the wrong protection");
    // The control: packed links re-open the page that holds the code end.
    const Violations packed = slabLinks(eco::jit::LinkPlacement::Packed, 2000, false);
    if (packed.codeMadeWritable == 0)
        fail("slab-pages", "the control failed: packed links made no page of finished code writable");
    if (packed.dataMadeExecutable != 0) fail("slab-pages", "a data page became executable (packed)");
    std::printf("ok slab-pages\n");
}

// ---- coresync ---------------------------------------------------------------------------------

void armCoreSync() {
    std::atomic<int> registeredTrue{0}, registerTrue{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&] {
            for (int k = 0; k < 2000; ++k) {
                (void)eco::jit::CoreSync::registered();
                const bool ok = eco::jit::CoreSync::registerProcess();
                if (ok) {
                    registerTrue.fetch_add(1);
                    if (!eco::jit::CoreSync::registered()) fail("coresync", "registered() is false after registration");
                    eco::jit::CoreSync::beforeRedirect();
                } else if (eco::jit::CoreSync::registered()) {
                    fail("coresync", "registered() is true after a failed registration");
                }
                registeredTrue.fetch_add(eco::jit::CoreSync::registered());
            }
        });
    for (std::thread &t : threads) t.join();
    if (registerTrue.load() != 0 && registerTrue.load() != 4 * 2000)
        fail("coresync", "registration succeeded on some calls only");
    if (!eco::jit::CoreSync::publicUnwinderLocked()) fail("coresync", "the unwinder flag is not the compiled one");
    std::printf("ok coresync%s\n", registerTrue.load() ? "" : " (no membarrier SYNC_CORE here: registration refused on every thread)");
}

// ---- stackmap ---------------------------------------------------------------------------------

// A v3 stack map section with one function at `address` and one record, without locations, at
// offset 0x10 of it: the layout test/allocator/StackMapTest.cpp's SectionBuilder writes.
struct Section {
    std::vector<uint64_t> words;
    size_t size = 0;
    const uint8_t *data() const { return reinterpret_cast<const uint8_t *>(words.data()); }
};

Section sectionAt(uint64_t address) {
    std::vector<uint8_t> b;
    auto put = [&b](auto v) {
        const size_t at = b.size();
        b.resize(at + sizeof v);
        std::memcpy(b.data() + at, &v, sizeof v);
    };
    auto pad8 = [&b] {
        while (b.size() % 8) b.push_back(0);
    };
    put(uint8_t{3});
    put(uint8_t{0});
    put(uint16_t{0});
    put(uint32_t{1});   // functions
    put(uint32_t{0});   // constants
    put(uint32_t{1});   // records
    put(uint64_t{address});
    put(uint64_t{64});  // stack size
    put(uint64_t{1});   // its records
    put(uint64_t{address});   // record id
    put(uint32_t{0x10});      // instruction offset
    put(uint16_t{0});
    put(uint16_t{0});   // locations
    pad8();
    put(uint16_t{0});
    put(uint16_t{0});   // live-outs
    pad8();
    Section s;
    s.size = b.size();
    s.words.assign((b.size() + 7) / 8 + 1, 0);
    std::memcpy(s.words.data(), b.data(), b.size());
    return s;
}

void armStackMap() {
    constexpr int kSections = 2000;
    constexpr uint64_t kBase = 0x7000000000ull;
    std::vector<Section> sections;
    for (int k = 0; k < kSections; ++k) sections.push_back(sectionAt(kBase + (uint64_t)k * 0x1000));
    Elm::StackMap map;
    std::atomic<int> added{0};
    std::atomic<uint64_t> misses{0}, lookups{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t)
        readers.emplace_back([&] {
            uint64_t bad = 0, n = 0;
            for (;;) {
                // The count first: a section whose add returned before the lookup is in it.
                const int have = added.load(std::memory_order_acquire);
                const Elm::StackMapLookup l = map.lookup();
                for (int k = 0; k < have; ++k) bad += !l.find(kBase + (uint64_t)k * 0x1000 + 0x10);
                ++n;
                if (have == kSections) break;
            }
            misses.fetch_add(bad);
            lookups.fetch_add(n);
        });
    for (int k = 0; k < kSections; ++k) {
        std::string error;
        if (map.addSection(sections[k].data(), sections[k].size, Elm::StackMap::Ownership::Borrow, 0, &error) == 0)
            fail("stackmap", "addSection: " + error);
        added.store(k + 1, std::memory_order_release);
    }
    for (std::thread &t : readers) t.join();
    if (misses.load() != 0) fail("stackmap", std::to_string(misses.load()) + " records of added sections not found");
    if (lookups.load() < 4) fail("stackmap", "the readers never ran");
    std::printf("ok stackmap\n");
}

// ---- index ------------------------------------------------------------------------------------

void armIndex() {
    constexpr uint32_t kRecords = 100000;
    constexpr uint64_t kBase = 0x100000, kStep = 64, kSize = 48;
    eco::jit::UnitCodeIndex index;
    // Records the writer has finished adding: a lookup of any of them must succeed from then on,
    // as a sample taken in a unit's code is taken after the unit's record was added.
    std::atomic<uint32_t> announced{0};
    std::atomic<uint64_t> rounds{0};   // reader rounds, so the writer can wait for one
    std::thread writer([&] {
        for (uint32_t k = 0; k < kRecords; ++k) {
            index.add(kBase + kStep * k, kBase + kStep * k + kSize, k, (int)(k & 1));
            announced.store(k + 1, std::memory_order_release);
            // Every 64 records, let the reader make a round, so adds and lookups interleave
            // all the way instead of the writer finishing first.
            if (k % 64 == 63) {
                const uint64_t seen = rounds.load(std::memory_order_acquire);
                while (rounds.load(std::memory_order_acquire) == seen)
                    std::this_thread::yield();
            }
        }
    });
    uint64_t lookups = 0, wrong = 0;
    std::mt19937_64 rng(5);
    for (;;) {
        const uint32_t n = announced.load(std::memory_order_acquire);
        if (n > 0) {
            const uint32_t k = (uint32_t)(rng() % n);
            const eco::jit::UnitCodeIndex::Hit hit = index.find(kBase + kStep * k + (rng() % kSize));
            wrong += hit.unit != k || hit.tier != (int)(k & 1);
            const eco::jit::UnitCodeIndex::Hit gap = index.find(kBase + kStep * k + kSize);
            wrong += gap.unit != eco::jit::kHostUnit;
            lookups += 2;
        }
        rounds.fetch_add(1, std::memory_order_release);
        if (n == kRecords)
            break;
    }
    writer.join();
    for (uint32_t k = 0; k < kRecords; ++k)
        wrong += index.find(kBase + kStep * k).unit != k;
    if (wrong != 0)
        fail("index", std::to_string(wrong) + " wrong lookups");
    if (index.size() != kRecords || index.overlaps() != 0 || index.full() != 0)
        fail("index", "the log's counts are wrong");
    std::printf("ok index (%llu lookups beside %u adds)\n", (unsigned long long)lookups, kRecords);
}

// ---- ring -------------------------------------------------------------------------------------

void armRing() {
    constexpr uint64_t kPushes = 1000000;
    eco::jit::SampleRing ring(eco::jit::kTierSampleRing);
    std::atomic<bool> done{false};
    std::thread producer([&] {
        for (uint64_t k = 1; k <= kPushes; ++k)
            ring.push({k, (uint32_t)(k & 0xffff) + 1, (uint32_t)(k >> 16)});
        done.store(true, std::memory_order_release);
    });
    uint64_t got = 0, last = 0, torn = 0, disorder = 0;
    eco::jit::SampleRing::Entry batch[256];
    for (;;) {
        const bool finished = done.load(std::memory_order_acquire);
        const size_t n = ring.pop(batch, 256);
        for (size_t k = 0; k < n; ++k) {
            const uint64_t pc = batch[k].pc;
            torn += batch[k].weight != (uint32_t)(pc & 0xffff) + 1 || batch[k].generation != (uint32_t)(pc >> 16);
            disorder += pc <= last;
            last = pc;
        }
        got += n;
        if (n == 0 && finished)
            break;
    }
    producer.join();
    if (torn != 0 || disorder != 0)
        fail("ring", std::to_string(torn) + " torn entries, " + std::to_string(disorder) + " out of order");
    if (got + ring.dropped() != kPushes)
        fail("ring", "popped " + std::to_string(got) + " and dropped " + std::to_string(ring.dropped()) +
                         " of " + std::to_string(kPushes));
    if (got == 0)
        fail("ring", "nothing arrived");
    std::printf("ok ring (%llu popped, %llu dropped by a full ring)\n", (unsigned long long)got,
                (unsigned long long)ring.dropped());
}

// ---- count ------------------------------------------------------------------------------------

void armCount() {
    constexpr uint32_t kUnits = 4096;
    constexpr uint64_t kHot = 1000;
    auto slabOr = eco::jit::CodeSlab::create(1 << 20);
    if (!slabOr)
        fail("count", llvm::toString(slabOr.takeError()));
    std::string error;
    auto page = eco::jit::CounterPage::create(**slabOr, kUnits, error);
    if (!page)
        fail("count", error);
    eco::jit::CountSource::Config cc;
    cc.counted.assign(kUnits, 0);
    for (uint32_t u = 0; u < kUnits; ++u)
        cc.counted[u] = u % 3 != 0;   // every third unit has no counter
    cc.hotCalls = kHot;
    eco::jit::CountSource source(cc);
    source.attach(page->words());
    std::vector<std::atomic<uint32_t>> told(kUnits);
    eco::jit::HotMonitor::Config mc;
    mc.units = kUnits;
    mc.period = std::chrono::milliseconds(1);
    eco::jit::HotMonitor monitor(source, mc);
    monitor.setOverListener([&](uint32_t unit, uint64_t) { told[unit].fetch_add(1, std::memory_order_relaxed); });
    std::string why;
    if (!monitor.start(why))
        fail("count", why);
    std::atomic<bool> done{false};
    // The mutator's stand-in: units u with u % 2 == 0 reach the threshold, the others stay
    // one below it; uncounted words are written too and must never be read as hot.
    std::thread writer([&] {
        auto *words = reinterpret_cast<std::atomic<uint64_t> *>(page->address(0));
        for (uint64_t round = 1; round <= kHot; ++round)
            for (uint32_t u = 0; u < kUnits; ++u)
                if (round < kHot || u % 2 == 0)
                    words[u].store(round, std::memory_order_relaxed);
        done.store(true, std::memory_order_release);
    });
    std::thread reader([&] {
        uint64_t sum = 0;
        while (!done.load(std::memory_order_acquire))
            sum += source.scans() + source.verdicts() + monitor.unitsOver() + page->read(7);
        (void)sum;
    });
    writer.join();
    reader.join();
    // A scan after the last store, then the stop (which polls once more).
    const uint64_t scans = source.scans();
    while (source.scans() < scans + 2)
        std::this_thread::yield();
    monitor.stop();
    uint32_t want = 0, wrong = 0;
    for (uint32_t u = 0; u < kUnits; ++u) {
        const uint32_t expect = (u % 3 != 0 && u % 2 == 0) ? 1 : 0;
        want += expect;
        wrong += told[u].load() != expect;
    }
    if (wrong != 0 || monitor.unitsOver() != want)
        fail("count", std::to_string(wrong) + " units with the wrong verdict, " +
                          std::to_string(monitor.unitsOver()) + " over of " + std::to_string(want));
    std::printf("ok count (%u of %u units over, %llu scans)\n", want, kUnits,
                (unsigned long long)source.scans());
}

// ---- count with the low bar ------------------------------------------------------------------

// The run profile's low bar (plans/jit-runtime-opt-02-cached-profiles.md, JitRunProfile): as
// `count`, with a third thread calling `setLowBar` on the units u % 4 == 1 (which stay one below
// the full bar) while the monitor polls. Each such counted unit is over exactly once and at the
// low bar; the even counted units are over once at the full bar; no other unit is over.
void armCountLowBar() {
    constexpr uint32_t kUnits = 4096;
    constexpr uint64_t kHot = 1000;
    auto slabOr = eco::jit::CodeSlab::create(1 << 20);
    if (!slabOr)
        fail("count-lowbar", llvm::toString(slabOr.takeError()));
    std::string error;
    auto page = eco::jit::CounterPage::create(**slabOr, kUnits, error);
    if (!page)
        fail("count-lowbar", error);
    eco::jit::CountSource::Config cc;
    cc.counted.assign(kUnits, 0);
    for (uint32_t u = 0; u < kUnits; ++u)
        cc.counted[u] = u % 3 != 0;
    cc.hotCalls = kHot;
    eco::jit::CountSource source(cc);
    source.attach(page->words());
    std::vector<std::atomic<uint32_t>> told(kUnits), toldLow(kUnits);
    eco::jit::HotMonitor::Config mc;
    mc.units = kUnits;
    mc.period = std::chrono::milliseconds(1);
    eco::jit::HotMonitor monitor(source, mc);
    monitor.setOverListener([&](uint32_t unit, uint64_t) {
        told[unit].fetch_add(1, std::memory_order_relaxed);
        if (source.lowBarVerdict(unit))
            toldLow[unit].fetch_add(1, std::memory_order_relaxed);
    });
    std::string why;
    if (!monitor.start(why))
        fail("count-lowbar", why);
    std::atomic<bool> done{false};
    std::thread writer([&] {
        auto *words = reinterpret_cast<std::atomic<uint64_t> *>(page->address(0));
        for (uint64_t round = 1; round <= kHot; ++round)
            for (uint32_t u = 0; u < kUnits; ++u)
                if (round < kHot || u % 2 == 0)
                    words[u].store(round, std::memory_order_relaxed);
        done.store(true, std::memory_order_release);
    });
    std::thread joiner([&] {
        for (uint32_t u = 1; u < kUnits; u += 4)
            source.setLowBar(u);
    });
    std::thread reader([&] {
        uint64_t sum = 0;
        while (!done.load(std::memory_order_acquire))
            sum += source.lowBarVerdicts() + monitor.unitsOver() + source.lowBarVerdict(5);
        (void)sum;
    });
    writer.join();
    joiner.join();
    reader.join();
    const uint64_t scans = source.scans();
    while (source.scans() < scans + 2)
        std::this_thread::yield();
    monitor.stop();
    uint32_t wrong = 0, low = 0;
    for (uint32_t u = 0; u < kUnits; ++u) {
        const bool counted = u % 3 != 0;
        const bool lowSet = u % 4 == 1;
        const uint32_t expect = counted && (u % 2 == 0 || lowSet) ? 1 : 0;
        wrong += told[u].load() != expect;
        if (counted && lowSet) {
            ++low;
            wrong += toldLow[u].load() != 1;
        } else {
            wrong += toldLow[u].load() != 0;
        }
    }
    if (wrong != 0 || source.lowBarVerdicts() != low)
        fail("count-lowbar", std::to_string(wrong) + " units with the wrong verdict, " +
                                 std::to_string(source.lowBarVerdicts()) + " low-bar verdicts of " +
                                 std::to_string(low));
    std::printf("ok count-lowbar (%u low-bar verdicts)\n", low);
}

// ---- either -----------------------------------------------------------------------------------

// The sampler's stand-in for the either arm: `poll` names each unit u with u % 5 == 0 once its
// word reached `threshold`. Polled by the monitor thread only; started and stopped elsewhere.
class WordSource final : public eco::jit::HotSource {
public:
    WordSource(const uint64_t *words, uint32_t units, uint64_t threshold)
        : words_(words), threshold_(threshold), named_(units, 0) {}
    bool start(std::string &) override {
        started_.store(true);
        return true;
    }
    void stop() override { stopped_.store(true); }
    void poll(int64_t, std::vector<eco::jit::HotVerdict> &over) override {
        if (!started_.load())
            return;
        for (uint32_t u = 0; u < named_.size(); u += 5) {
            const uint64_t n = __atomic_load_n(words_ + u, __ATOMIC_RELAXED);
            if (!named_[u] && n >= threshold_) {
                named_[u] = 1;
                over.push_back({u, n});
            }
        }
    }
    const char *name() const override { return "sample"; }
    void describe(eco::jit::HotLog &log) override { log.columns = {"samples", "cpu_s"}; }
    uint64_t score(uint32_t) const override { return 0; }

private:
    const uint64_t *words_;
    const uint64_t threshold_;
    std::atomic<bool> started_{false}, stopped_{false};
    std::vector<uint8_t> named_;   // `poll` only
};

void armEither() {
    constexpr uint32_t kUnits = 4096;
    constexpr uint64_t kHot = 1000;
    auto slabOr = eco::jit::CodeSlab::create(1 << 20);
    if (!slabOr)
        fail("either", llvm::toString(slabOr.takeError()));
    std::string error;
    auto page = eco::jit::CounterPage::create(**slabOr, kUnits, error);
    if (!page)
        fail("either", error);
    eco::jit::CountSource::Config cc;
    cc.counted.assign(kUnits, 0);
    for (uint32_t u = 0; u < kUnits; ++u)
        cc.counted[u] = u % 3 != 0;
    cc.hotCalls = kHot;
    auto counter = std::make_unique<eco::jit::CountSource>(cc);
    counter->attach(page->words());
    eco::jit::EitherSource source(std::make_unique<WordSource>(page->words(), kUnits, kHot / 2),
                                  std::move(counter), kUnits);
    std::vector<std::atomic<uint32_t>> told(kUnits);
    eco::jit::HotMonitor::Config mc;
    mc.units = kUnits;
    mc.period = std::chrono::milliseconds(1);
    eco::jit::HotMonitor monitor(source, mc);
    monitor.setOverListener([&](uint32_t unit, uint64_t) { told[unit].fetch_add(1, std::memory_order_relaxed); });
    std::string why;
    if (!monitor.start(why))
        fail("either", why);
    std::atomic<bool> done{false};
    // As the count arm's writer: even units reach the threshold, odd ones stay one below it.
    std::thread writer([&] {
        auto *words = reinterpret_cast<std::atomic<uint64_t> *>(page->address(0));
        for (uint64_t round = 1; round <= kHot; ++round)
            for (uint32_t u = 0; u < kUnits; ++u)
                if (round < kHot || u % 2 == 0)
                    words[u].store(round, std::memory_order_relaxed);
        done.store(true, std::memory_order_release);
    });
    std::thread reader([&] {
        uint64_t sum = 0;
        while (!done.load(std::memory_order_acquire)) {
            for (uint32_t u = 0; u < kUnits; u += 7)
                sum += (uint64_t)source.by(u);
            sum += source.verdictsBy(eco::jit::EitherSource::By::Sample) +
                   source.verdictsBy(eco::jit::EitherSource::By::Count) + source.sampling() +
                   source.sampleOff().size() + monitor.unitsOver() + source.totals().samples;
        }
        (void)sum;
    });
    writer.join();
    reader.join();
    const uint64_t scans = source.count().scans();
    while (source.count().scans() < scans + 2)
        std::this_thread::yield();
    monitor.stop();
    // A unit has a verdict when the stand-in names it (every fifth: all pass half the
    // threshold) or its count reaches the threshold (counted and even).
    uint32_t want = 0, wrong = 0, bySample = 0, byCount = 0;
    for (uint32_t u = 0; u < kUnits; ++u) {
        const bool sampled = u % 5 == 0, counted = u % 3 != 0 && u % 2 == 0;
        const uint32_t expect = (sampled || counted) ? 1 : 0;
        const eco::jit::EitherSource::By by = source.by(u);
        want += expect;
        wrong += told[u].load() != expect;
        wrong += (by != eco::jit::EitherSource::By::None) != (expect == 1);
        wrong += by == eco::jit::EitherSource::By::Sample && !sampled;
        wrong += by == eco::jit::EitherSource::By::Count && !counted;
        bySample += by == eco::jit::EitherSource::By::Sample;
        byCount += by == eco::jit::EitherSource::By::Count;
    }
    if (wrong != 0 || monitor.unitsOver() != want ||
        source.verdictsBy(eco::jit::EitherSource::By::Sample) != bySample ||
        source.verdictsBy(eco::jit::EitherSource::By::Count) != byCount || bySample + byCount != want)
        fail("either", std::to_string(wrong) + " units with the wrong verdict, " +
                           std::to_string(monitor.unitsOver()) + " over of " + std::to_string(want));
    std::printf("ok either (%u of %u units over: %u by the stand-in sampler, %u by count)\n", want, kUnits,
                bySample, byCount);
}

// ---- swap -------------------------------------------------------------------------------------

// The swap page (HEAP_107, plans/eco-run-tiering-08x5-loop-swapping.md): a tier thread fills a
// unit's swap table and then arms the unit's word with one release store, while a stand-in
// mutator polls the word as a swap site does and, once it is not null, reads every entry of
// the table and adds to the unit's transfers word; a third thread reads the totals meanwhile.
// The stand-in's loads and adds are relaxed atomics: JIT code's are single instructions.
void armSwap() {
    constexpr uint32_t kUnits = 512, kEntries = 4;
    auto slabOr = eco::jit::CodeSlab::create(1 << 20);
    if (!slabOr)
        fail("swap", llvm::toString(slabOr.takeError()));
    std::string error;
    auto page = eco::jit::SwapPage::create(**slabOr, kUnits, 32, error);
    if (!page)
        fail("swap", error);
    std::vector<std::unique_ptr<uint64_t[]>> tables(kUnits);
    std::atomic<bool> done{false};
    std::atomic<uint64_t> taken{0}, bad{0}, seen{0};
    std::thread mutator([&] {
        bool all = false;
        while (!all) {
            all = true;
            for (uint32_t u = 0; u < kUnits; ++u) {
                auto *word = reinterpret_cast<uint64_t *>(page->wordAddress(u));
                const auto *table = reinterpret_cast<const uint64_t *>(__atomic_load_n(word, __ATOMIC_ACQUIRE));
                if (!table) {
                    all = false;
                    continue;
                }
                for (uint32_t k = 0; k < kEntries; ++k)
                    if (table[k] != (uint64_t(u) << 8 | (k + 1)))
                        bad.fetch_add(1, std::memory_order_relaxed);
                __atomic_fetch_add(word + 1, 1, __ATOMIC_RELAXED);
                taken.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    std::thread reader([&] {
        while (!done.load(std::memory_order_acquire)) {
            uint64_t n = 0;
            for (uint32_t u = 0; u < kUnits; ++u)
                n += page->transfers(u) + (page->armed(u) ? 1 : 0);
            seen.store(n, std::memory_order_relaxed);
        }
    });
    for (uint32_t u = 0; u < kUnits; ++u) {
        auto table = std::make_unique<uint64_t[]>(kEntries);
        for (uint32_t k = 0; k < kEntries; ++k)
            table[k] = uint64_t(u) << 8 | (k + 1);
        tables[u] = std::move(table);
        page->arm(u, tables[u].get());
    }
    mutator.join();
    done.store(true, std::memory_order_release);
    reader.join();
    uint64_t total = 0;
    for (uint32_t u = 0; u < kUnits; ++u)
        total += page->transfers(u);
    if (bad.load() != 0 || total != taken.load() || total < kUnits)
        fail("swap", "a table was read before it was complete, or transfers were lost");
    std::printf("ok swap (%llu transfers over %u units)\n", (unsigned long long)total, kUnits);
}

// ---- lazy -------------------------------------------------------------------------------------

// The lazy page (HEAP_108, plans/eco-run-tiering-11-lazy-loop-entries.md): a publisher thread
// wants each unit's loop words with a countdown (as `publishHot` does) and adds the sites to a
// `LoopRequestScanner`; a stand-in mutator runs each wanted site's back edges (count down,
// request at 0, wait while the word is 0 after its request, as the wait mode does); a monitor
// thread scans and hands each seen site to a tier thread, which fills an "entry" and arms the
// word with one release store, or stores `never` for every seventh site. The mutator reads a
// whole entry once its word holds the address, and adds a transfer. The stand-in's stores and
// adds are relaxed atomics: JIT code's are single instructions.
void armLazy() {
    constexpr uint32_t kUnits = 64, kWords = 4, kEntryWords = 4;
    constexpr uint64_t kNever = 65535;   // eco::kLoopWordNever (EcoObjectLowering.h, not built here)
    auto slabOr = eco::jit::CodeSlab::create(1 << 20);
    if (!slabOr)
        fail("lazy", llvm::toString(slabOr.takeError()));
    std::string error;
    auto page = eco::jit::SwapPage::createLazy(**slabOr, 32, std::vector<uint32_t>(kUnits, kWords), error);
    if (!page)
        fail("lazy", error);
    page->setWait(true);
    eco::jit::LoopRequestScanner scanner(*page);
    constexpr uint32_t kSites = kUnits * kWords;
    std::vector<std::unique_ptr<uint64_t[]>> entries(kSites);
    std::atomic<bool> published{false}, stop{false};
    std::atomic<uint64_t> bad{0}, transfers{0}, nevers{0};
    std::mutex qm;
    std::condition_variable qcv;
    std::deque<eco::jit::LoopRequestScanner::Site> queue;
    std::thread publisher([&] {
        for (uint32_t u = 0; u < kUnits; ++u)
            for (uint32_t k = 0; k < kWords; ++k) {
                page->wantLoop(u, k, 1 + (u + k) % 5);
                scanner.add({u, k, u * kWords + k});
            }
        published.store(true, std::memory_order_release);
    });
    std::thread monitor([&] {
        while (!stop.load(std::memory_order_acquire)) {
            auto seen = scanner.scan();
            if (seen.empty()) {
                std::this_thread::yield();
                continue;
            }
            std::lock_guard<std::mutex> lock(qm);
            for (const auto &site : seen) queue.push_back(site);
            qcv.notify_one();
        }
    });
    std::thread tier([&] {
        for (;;) {
            eco::jit::LoopRequestScanner::Site site;
            {
                std::unique_lock<std::mutex> lock(qm);
                qcv.wait(lock, [&] { return !queue.empty() || stop.load(); });
                if (queue.empty()) return;
                site = queue.front();
                queue.pop_front();
            }
            if (site.id % 7 == 0) {
                page->neverLoop(site.unit, site.k);
                continue;
            }
            auto entry = std::make_unique<uint64_t[]>(kEntryWords);
            for (uint32_t i = 0; i < kEntryWords; ++i) entry[i] = uint64_t(site.id) << 8 | (i + 1);
            page->armLoop(site.unit, site.k, reinterpret_cast<uint64_t>(entry.get()));
            entries[site.id] = std::move(entry);   // only this thread touches the vector's slots
        }
    });
    std::thread mutator([&] {
        std::vector<uint8_t> state(kSites, 0);   // 0 running, 1 requested, 2 done
        uint32_t done = 0;
        while (done < kSites) {
            const bool all = published.load(std::memory_order_acquire);
            for (uint32_t id = 0; id < kSites; ++id) {
                if (state[id] == 2) continue;
                auto *word = reinterpret_cast<uint64_t *>(page->loopWordAddress(id / kWords, id % kWords));
                const uint64_t w = __atomic_load_n(word, __ATOMIC_ACQUIRE);
                if (w == 0) {
                    if (state[id] == 1)   // the wait: spin until the word changes
                        while (__atomic_load_n(word, __ATOMIC_ACQUIRE) == 0) std::this_thread::yield();
                    else if (all)
                        bad.fetch_add(1, std::memory_order_relaxed);   // wanted, yet idle
                    continue;
                }
                if (w < kNever) {
                    __atomic_store_n(word, w - 1, __ATOMIC_RELAXED);
                    if (w == 1) {
                        __atomic_fetch_add(reinterpret_cast<uint64_t *>(page->requestsAddress()), 1, __ATOMIC_RELEASE);
                        state[id] = 1;
                    }
                    continue;
                }
                if (w == kNever) {
                    nevers.fetch_add(1, std::memory_order_relaxed);
                } else {
                    const auto *entry = reinterpret_cast<const uint64_t *>(w);
                    for (uint32_t i = 0; i < kEntryWords; ++i)
                        if (entry[i] != (uint64_t(id) << 8 | (i + 1))) bad.fetch_add(1, std::memory_order_relaxed);
                    __atomic_fetch_add(reinterpret_cast<uint64_t *>(page->regionAddress(id / kWords)), 1,
                                       __ATOMIC_RELAXED);
                    transfers.fetch_add(1, std::memory_order_relaxed);
                }
                state[id] = 2;
                ++done;
            }
        }
    });
    mutator.join();
    publisher.join();
    stop.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(qm);
        qcv.notify_all();
    }
    monitor.join();
    tier.join();
    uint64_t counted = 0;
    for (uint32_t u = 0; u < kUnits; ++u) counted += page->transfers(u);
    uint32_t refused = 0;
    for (uint32_t id = 0; id < kSites; ++id) refused += id % 7 == 0;
    if (bad.load() != 0 || counted != transfers.load() || nevers.load() != refused ||
        transfers.load() + nevers.load() != kSites || scanner.wanted() != 0)
        fail("lazy", "an entry was read before it was complete, a request was lost, or the counts differ");
    std::printf("ok lazy (%llu transfers, %llu refused, %u sites)\n", (unsigned long long)transfers.load(),
                (unsigned long long)nevers.load(), kSites);
}

// ---- profile ----------------------------------------------------------------------------------

// The tier-0 target profile's reader (CGEN_112, CGEN_113, plans/jit-runtime-opt-01-branch-hints-
// and-guarded-inlining.md P4): blocks of a `ProfileArena` (from a `CodeSlab`) handed out one by one
// and published with a release store, as `linkAndPublish` publishes a unit's block; a writer
// standing in for tier-0 code runs the site probes of each published block for 1,000 calls of two
// closures (relaxed atomic loads and stores in place of JIT code's plain ones, which
// ThreadSanitizer cannot see): `reached`, then the first pair holding the descriptor or the first
// empty one (claimed); two readers standing in for the monitor's snapshot read and quantise every
// published block while it is written. After the writer, every block holds its exact table and
// quantises to the expected arms. (Until user ruling U20 the arm wrote branch edges and solved
// their flow.)
void armProfile() {
    constexpr uint32_t kUnits = 256;
    constexpr uint32_t kCalls = 1000;
    auto slabOr = eco::jit::CodeSlab::create(8 << 20);
    if (!slabOr)
        fail("profile", llvm::toString(slabOr.takeError()));
    std::string error;
    auto arena = eco::jit::ProfileArena::create(**slabOr, 8ull * eco::kTierProfileUnitWordsMax + (64 << 10), error);
    if (!arena)
        fail("profile", error);
    // One function with one site at word 0 (reached, generic, four pairs, other).
    eco::ProfileLayout layout;
    eco::ProfileFunction f;
    f.hash = "0123456789abcdef";
    f.blocks = 1;
    f.sites = {eco::ProfileSite{0, 1, 0, false}};
    layout.functions.push_back(f);
    layout.words = eco::kProfileSiteWords;
    eco::jit::DescriptorNames names;
    names.add(0x1000, "dB");
    names.add(0x2000, "dA");
    names.seal();
    std::vector<std::atomic<uint64_t>> blocks(kUnits);
    std::atomic<uint32_t> published{0};
    std::atomic<bool> done{false};
    std::thread writer([&] {
        auto word = [](uint64_t block, uint32_t w) {
            return std::atomic_ref<uint64_t>(reinterpret_cast<uint64_t *>(block)[w]);
        };
        auto bump = [&](uint64_t block, uint32_t w) {
            auto x = word(block, w);
            x.store(x.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        };
        uint32_t finished = 0;
        while (finished < kUnits) {
            const uint32_t n = published.load(std::memory_order_acquire);
            for (; finished < n; ++finished) {
                const uint64_t b = blocks[finished].load(std::memory_order_acquire);
                for (uint32_t i = 0; i < kCalls; ++i) {
                    const uint64_t desc = i % 4 == 0 ? 0x2000 : 0x1000;   // dA 250, dB 750
                    bump(b, 0);                                            // reached
                    bool counted = false;
                    for (uint32_t e = 0; e < eco::kProfileSiteEntries && !counted; ++e) {
                        auto d = word(b, 2 + 2 * e);
                        const uint64_t have = d.load(std::memory_order_relaxed);
                        if (have == desc) {
                            bump(b, 3 + 2 * e);
                            counted = true;
                        } else if (have == 0) {
                            d.store(desc, std::memory_order_relaxed);
                            word(b, 3 + 2 * e).store(1, std::memory_order_relaxed);
                            counted = true;
                        }
                    }
                    if (!counted)
                        bump(b, 10);   // other
                }
            }
        }
        done.store(true, std::memory_order_release);
    });
    std::atomic<uint64_t> snapshots{0};
    auto reader = [&] {
        while (!done.load(std::memory_order_acquire)) {
            const uint32_t n = published.load(std::memory_order_acquire);
            for (uint32_t u = 0; u < n; ++u) {
                const uint64_t b = blocks[u].load(std::memory_order_acquire);
                const std::vector<uint64_t> words = eco::jit::snapshotProfile(b, layout.words);
                eco::jit::ProfileStats st;
                (void)eco::jit::quantiseProfile(layout, words, eco::jit::kTierSiteSamplesMin, &st, &names);
                snapshots.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };
    std::thread r1(reader), r2(reader);
    // The linker's stand-in: one block per unit, under no lock but this thread's.
    for (uint32_t u = 0; u < kUnits; ++u) {
        const uint64_t b = arena->allocate(layout.words);
        if (!b)
            fail("profile", "the arena is full");
        blocks[u].store(b, std::memory_order_relaxed);
        published.store(u + 1, std::memory_order_release);
        if (u % 16 == 0)
            std::this_thread::yield();
    }
    writer.join();
    r1.join();
    r2.join();
    const std::string want = "m 0 0123456789abcdef\ns 0 dB dA\n";
    for (uint32_t u = 0; u < kUnits; ++u) {
        const std::vector<uint64_t> w = eco::jit::snapshotProfile(blocks[u].load(), layout.words);
        if (w[0] != kCalls || w[1] != 0 || w[2] != 0x2000 || w[3] != 250 || w[4] != 0x1000 || w[5] != 750 ||
            w[6] != 0 || w[10] != 0)
            fail("profile", "unit " + std::to_string(u) + " does not hold its table of 1000 calls");
        eco::jit::ProfileStats st;
        auto fb = eco::jit::quantiseProfile(layout, w, eco::jit::kTierSiteSamplesMin, &st, &names);
        if (!fb || fb->text != want)
            fail("profile", "unit " + std::to_string(u) + " quantises to '" + (fb ? fb->text : "") + "'");
    }
    std::printf("ok profile (%u units, %llu snapshots while writing)\n", kUnits,
                (unsigned long long)snapshots.load());
}

} // namespace

int main() {
    armSlots();
    armSlabPages();
    armCoreSync();
    armStackMap();
    armIndex();
    armRing();
    armCount();
    armCountLowBar();
    armEither();
    armSwap();
    armLazy();
    armProfile();
    std::printf("ok\n");
    return 0;
}
