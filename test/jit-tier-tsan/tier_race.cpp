// The JIT compiles a program in pieces called units, and may compile a busy unit again, at tier 1, while the program is
// still running its tier-0 code. To do that, several threads share memory: slots, pages of code, stack maps, counters
// and the words through which a running loop moves to new code. An ordering mistake in the C++ code that handles this
// memory could stay hidden in ordinary tests. This program runs that code under ThreadSanitizer, which reports data
// races, and also checks what the threads read.
//
// The program is a standalone project (see CMakeLists.txt) that compiles the runtime's sources with ThreadSanitizer.
// Building the target `jit-tier-tsan` does not run it. There is no Elm heap and no JIT code. The thread that runs
// the Elm program in a real run is called the mutator. Where a test needs it, an ordinary thread stands in for it, and
// does with atomic operations what tier-0 code does to the shared words with plain loads and stores. ThreadSanitizer
// cannot see JIT code, so such a test checks the C++ side of the sharing, and not the accesses of the JIT code.
//
// The program is divided into twelve arms, which run one after another. Each prints a line that begins `ok <arm>`:
//
// - slots: every value that four threads load from a slot, while one thread stores a million values into it, is one of
//   the two values stored. The loads and stores are atomic, so ThreadSanitizer can find no ordering mistake here. The
//   arm is little more than a check that `EcoSlot.h` compiles and runs.
// - slab-pages: over 10,000 links with `LinkPlacement::FreshPages`, no page that holds finished code is made writable
//   and no page that holds data is made executable, by the page states that `CodeSlab` records. A second thread reads
//   the states during the links. As a control, packed links must make a page of finished code writable.
// - coresync: while four threads call `CoreSync::registerProcess`, `registered` and `beforeRedirect` at once, every
//   call of `registerProcess` gives the same answer, and `registered` agrees with it afterwards. Where registration is
//   refused, `beforeRedirect` is not called, and the arm passes with a note.
// - stackmap: four threads that take lookups of a `StackMap` find the record of each section that they had seen
//   announced before the lookup, while one thread adds 2,000 sections and announces each.
// - index: a thread that looks up addresses in a `UnitCodeIndex` finds each record that it tries, picked from those
//   already announced, while another thread adds 100,000 records. A last pass finds them all.
// - ring: the entries that one thread pops from a `SampleRing` are whole and in order, while another thread pushes a
//   million. The entries popped and those counted as dropped add up to the number pushed.
// - count: a `HotMonitor` that polls a `CountSource`, both while another thread raises the words and after it has
//   finished, gives one verdict (the finding that a unit is hot) to each counted unit whose word reaches the threshold,
//   and none to any other unit.
// - count-lowbar: the same with a lower threshold set for some units while the monitor polls. Of the units that stay
//   below the full threshold, only the counted ones with the low one get a verdict, and it is marked as such.
// - either: an `EitherSource` over a stand-in for the sampler and a `CountSource` gives each unit that either finds hot
//   one verdict from one source, and its totals for each source agree with that.
// - swap: a thread that sees a unit's swap word armed reads a complete swap table through it, and no transfer that it
//   counts is lost.
// - lazy: each loop that is wanted makes its request, and gets either a complete loop entry of its own or a refusal.
// - profile: two threads copy and evaluate the profile blocks of units while another thread counts in them. Afterwards
//   each block holds the expected counts and gives the expected feedback.
//
// The program passes if it prints a line for each arm and then `ok`, exits with status 0, and ThreadSanitizer prints no
// warning. A failed check prints `FAILED <arm>` and the reason, and ends the program with status 1.
//
// Among what is not tested: the orders that JIT code uses, changes of page protection and instruction fetch as a
// running core sees them, and whether `beforeRedirect` serialises other cores. ThreadSanitizer sees none of these.
// `test/jit/JitTierTest.cpp` runs JIT code beside links and redirects. LLVM's support library is not compiled with
// ThreadSanitizer, so races inside it can be missed. The signal and the timer of the sampler, the removal of stack map
// sections and an `EitherSource` whose sampling source cannot start are not tested here either.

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

/// Prints `FAILED <arm>: <what>` to standard error and ends the process with status 1, from whichever thread calls it.
/// `arm` must not be null.
[[noreturn]] void fail(const char *arm, const std::string &what) {
    std::fprintf(stderr, "FAILED %s: %s\n", arm, what.c_str());
    std::exit(1);
}

// ---- slots ------------------------------------------------------------------------------------

/// Runs the slots arm: checks that four threads load only the two values that this thread stores in turn into one slot,
/// and that they made at least one load.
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

/// Numbers of pages of a `CodeSlab`, counted from one copy of its page states.
struct Violations {
    // Pages with the member of `PageState` that has the same name, then pages of code and pages of data.
    uint64_t codeMadeWritable = 0, dataMadeExecutable = 0, codePages = 0, dataPages = 0;
    /// Pages of finished code that are not readable and executable, and pages of data that are not readable and
    /// writable. It means something only while no link window is open: inside one, finished code on a page that the
    /// link also uses may be writable.
    uint64_t wrongProtection = 0;
};

/// Counts the pages of `slab`, which must be tracking its pages, or else every count is 0.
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

/// Runs `links` links with `placement` in a new slab that tracks its pages, and returns the counts after the last one.
///
/// Each link writes 1 to 6,000 bytes of code and 0 to 1,999 bytes of data. The sizes are pseudo-random, from a fixed
/// seed. Every third link does not seal its code, and leaves that to `CodeSlab::endLink`. A step of a link that fails
/// ends the program.
///
/// With `withReader`, a second thread counts the pages in its first round, which may come before any link has
/// finished, and again whenever it sees that another link has finished. The links do not wait for it, so it can miss
/// some. The program then also fails if the thread never counted, or if it ever saw a page of finished code that was
/// made writable or a page of data that was made executable.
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
                // The next link's window may be open now. That is no matter, because the two counts used here are of
                // flags that stay set once they are set.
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

/// Runs the slab-pages arm: 10,000 links on fresh pages with a reader, then 2,000 packed links without one.
///
/// Checks that the links on fresh pages leave at least as many pages of code as there are links, make no page of
/// finished code writable and no page of data executable, and leave every page of code or data with its proper
/// protection. The packed links must have made a page of finished code writable, which shows that the check of the
/// fresh pages for this can fail, and no page of data executable.
void armSlabPages() {
    const Violations fresh = slabLinks(eco::jit::LinkPlacement::FreshPages, 10000, true);
    if (fresh.codePages < 10000) fail("slab-pages", "fewer code pages than links");
    if (fresh.codeMadeWritable != 0)
        fail("slab-pages", std::to_string(fresh.codeMadeWritable) + " pages of finished code became writable under FreshPages");
    if (fresh.dataMadeExecutable != 0) fail("slab-pages", "a data page became executable");
    if (fresh.wrongProtection != 0) fail("slab-pages", "a page ended with the wrong protection");
    // The control: a packed link makes the page that holds the code end writable again.
    const Violations packed = slabLinks(eco::jit::LinkPlacement::Packed, 2000, false);
    if (packed.codeMadeWritable == 0)
        fail("slab-pages", "the control failed: packed links made no page of finished code writable");
    if (packed.dataMadeExecutable != 0) fail("slab-pages", "a data page became executable (packed)");
    std::printf("ok slab-pages\n");
}

// ---- coresync ---------------------------------------------------------------------------------

/// Runs the coresync arm: four threads each register the process 2,000 times and read the registration.
///
/// Checks that all the calls of `registerProcess` agree, that `registered` is true after a success and false after a
/// refusal, and that `beforeRedirect` returns after a success. Also checks that `publicUnwinderLocked` returns true,
/// which CMakeLists.txt makes it do in this program. Passes where every registration is refused.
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

/// The bytes of one stack map section, stored so that they are aligned to 8 bytes.
struct Section {
    std::vector<uint64_t> words;
    size_t size = 0;   ///< In bytes. `words` is longer.
    /// Returns the first byte of the section. The pointer is valid until `words` is changed or destroyed.
    const uint8_t *data() const { return reinterpret_cast<const uint8_t *>(words.data()); }
};

/// Builds a stack map section in LLVM's version 3 format, with one function at `address` and one record. The record is
/// for the return address `address + 0x10` and has no locations.
Section sectionAt(uint64_t address) {
    std::vector<uint8_t> b;
    // Appends the bytes of `v`.
    auto put = [&b](auto v) {
        const size_t at = b.size();
        b.resize(at + sizeof v);
        std::memcpy(b.data() + at, &v, sizeof v);
    };
    // Appends zeros up to a multiple of 8 bytes.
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

/// Runs the stackmap arm: this thread adds 2,000 sections to a map while four threads take one lookup after another.
///
/// Checks that each lookup finds the record of each section counted in `added` when the reading thread loaded that
/// count, just before it took the lookup. A section added between the two is not tried. The last lookup of each thread
/// is taken after all the adds. Only the presence of a record is checked, not its contents.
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
                // The count is read before the lookup is taken, so the lookup must have the sections counted.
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

/// Runs the index arm: a thread adds 100,000 records to a `UnitCodeIndex`, as is done when a unit is published, while
/// this thread looks addresses up, as the monitor thread does.
///
/// Record `k` is for unit `k` and tier `k % 2`. It covers 48 bytes, and 16 bytes that belong to no unit follow it.
/// Each round of this thread that finds records announced picks one of them at random, and checks the unit and
/// tier found for an address in it, and that the address just past it belongs to no unit. After the last add, the first
/// address of every record must give its unit, and the index must have counted every record and no overlapping or
/// dropped one.
void armIndex() {
    constexpr uint32_t kRecords = 100000;
    constexpr uint64_t kBase = 0x100000, kStep = 64, kSize = 48;
    eco::jit::UnitCodeIndex index;
    // The number of records whose `add` has returned. A lookup made after reading it must find all of them, as a sample
    // taken in a unit's code must find the unit, whose record was added before the code could run.
    std::atomic<uint32_t> announced{0};
    std::atomic<uint64_t> rounds{0};   // Rounds of the reader, so that the writer can wait for one.
    std::thread writer([&] {
        for (uint32_t k = 0; k < kRecords; ++k) {
            index.add(kBase + kStep * k, kBase + kStep * k + kSize, k, (int)(k & 1));
            announced.store(k + 1, std::memory_order_release);
            // Without this wait the writer could finish before the reader has done much. With it, adds and lookups
            // alternate to the end.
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

/// Runs the ring arm: a thread, in the place of the signal handler, pushes a million entries into a `SampleRing` while
/// this thread pops them.
///
/// An entry's `pc` is its number, and its other two members are computed from that. Checks that the members of each
/// entry popped belong together, that the numbers only rise, that the entries popped and those the ring dropped add up
/// to the entries pushed, and that at least one was popped. Whether the ring is ever full depends on the timing.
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

/// Runs the count arm: a thread, in the place of the mutator, raises the words of a `CounterPage` while a `HotMonitor`
/// polls them through a `CountSource` every millisecond and a third thread reads the counters of both.
///
/// The words of the units with even numbers reach the threshold, and those of the others stop one below it. The units
/// whose number is a multiple of 3 are not counted, although their words are written too. Checks that the listener is
/// told once of each counted unit that reaches the threshold and of no other, and that the monitor's own total agrees.
///
/// The writer uses relaxed atomic stores where JIT code uses plain ones. The arm therefore checks the state that the
/// source and the monitor keep for themselves, and not the store into a word. In a run a reader may see an old count,
/// which is harmless because a count is a heuristic.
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
        cc.counted[u] = u % 3 != 0;   // Every third unit is not counted.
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
    // At the second new scan, the one before it has run from start to end after the last store. The stop then makes the
    // monitor poll once more.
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

/// Runs the count-lowbar arm: as `armCount`, with a further thread that calls `CountSource::setLowBar` for the units
/// with `u % 4 == 1` while the monitor polls. That gives a unit the low bar, a threshold that is a fraction of the
/// ordinary one, the full bar. The words of these units stop one below the full bar.
///
/// Checks that the listener is told once of each counted unit that has an even number or the low bar, and of no other.
/// Inside the listener, `CountSource::lowBarVerdict` must be true for the units with the low bar and false for the
/// other units reported. `lowBarVerdicts` must equal the number of counted units with the low bar. The count at which a
/// unit with the low bar gets its verdict is not checked, so any threshold up to one below the full bar would pass.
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

/// A hot source that stands in for the sampler in the either arm. It finds a unit hot when the unit's number is a
/// multiple of 5 and its counter word has reached a threshold.
///
/// It refers to the counter words, which it does not own and which must outlive its last `poll`. Like the sampler, it
/// can still report units in a `poll` after `stop`.
class WordSource final : public eco::jit::HotSource {
public:
    /// Creates a source for the `units` words at `words`, which must not be null unless `units` is 0. The source keeps
    /// the pointer. `threshold` is the count at which a unit is hot.
    WordSource(const uint64_t *words, uint32_t units, uint64_t threshold)
        : words_(words), threshold_(threshold), named_(units, 0) {}
    /// Always succeeds.
    bool start(std::string &) override {
        started_.store(true);
        return true;
    }
    void stop() override { stopped_.store(true); }
    /// Reports each unit once. Does nothing before the first `start`.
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
    /// Sets only the names of the sampler's columns. It gives no rows.
    void describe(eco::jit::HotLog &log) override { log.columns = {"samples", "cpu_s"}; }
    /// Always returns 0, so it does not give the measure of a unit that was reported.
    uint64_t score(uint32_t) const override { return 0; }

private:
    const uint64_t *words_;   ///< The counter words, by unit. Not owned. They must outlive the last `poll`.
    const uint64_t threshold_;
    std::atomic<bool> started_{false}, stopped_{false};   // Nothing reads `stopped_`.
    std::vector<uint8_t> named_;   ///< For each unit, whether it was reported. Used only by `poll`.
};

/// Runs the either arm: the writer and the words of `armCount`, with an `EitherSource` over a `WordSource` and a
/// `CountSource`. A third thread meanwhile reads which source gave the verdicts, the totals and whether sampling runs.
///
/// The `WordSource` has half the threshold, which every word passes, so it finds each fifth unit hot. Some of these
/// units reach the count source's threshold too. Either source may then give the verdict, although one thread polls
/// both, the `WordSource` first, so it nearly always comes from that one.
///
/// Checks that the listener is told once of each unit that either source finds hot and of no other, that
/// `EitherSource::by` names for each of them a source that finds it hot and `None` for the rest, and that the totals of
/// the two sources and of the monitor agree with that.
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

/// Runs the swap arm on a `SwapPage` with the eager layout. This thread, in the place of the thread that compiles
/// tier 1, fills a swap table for each unit and then arms the unit with it.
///
/// A second thread, in the place of the mutator, goes through the units until it has found all of them armed in one
/// pass. For each unit it finds armed it reads the whole table and adds 1 to the unit's transfers word. A third thread
/// reads the transfers and the armed state meanwhile, and what it reads is not checked.
///
/// Checks that each table read was complete and that the transfers words add up to the number of additions. The tables
/// are read and written without atomics, so ThreadSanitizer can report a race if `SwapPage::arm` does not order them.
///
/// The mutator's stand-in loads a unit's word with an acquire load and adds to the transfers with a relaxed atomic
/// addition, while JIT code uses plain accesses. The arm says nothing about whether those are enough.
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

/// Runs the lazy arm on a `SwapPage` with the lazy layout and a `LoopRequestScanner`, for 64 units with four loop words
/// each. Four threads take part:
///
/// - a publisher wants each site, with a countdown of 1 to 5, and then puts it on the scanner's list;
/// - a stand-in for the mutator counts the sites down. At 0 it adds 1 to the requests word, and from the next time it
///   comes to the site it waits until the word changes. When the word holds an address, it reads the whole entry there
///   and adds 1 to the unit's transfers word;
/// - a monitor scans for requests and queues the sites it finds;
/// - a tier thread takes the sites from the queue. It refuses those whose number is a multiple of 7, with
///   `SwapPage::neverLoop`, and for each other one it fills an entry and arms the site with its address.
///
/// Checks that each entry read was complete and that of its own site, that no site was found at 0 without a request
/// once all had been published, that the transfers and the refusals have the expected numbers, and that the
/// scanner's list is empty at the end. A request that is never answered makes the arm hang, not fail.
///
/// The mutator's stand-in loads a loop word with an acquire load, stores countdowns with relaxed atomic stores and adds
/// to the requests word with a release addition. JIT code uses plain accesses for all three, so the arm says nothing
/// about whether those are enough. The stand-in also waits whatever the wait word says.
void armLazy() {
    constexpr uint32_t kUnits = 64, kWords = 4, kEntryWords = 4;
    constexpr uint64_t kNever = 65535;   // The value of `eco::kLoopWordNever`, whose header is not included here.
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
            entries[site.id] = std::move(entry);   // Only this thread uses `entries` while the threads run.
        }
    });
    std::thread mutator([&] {
        std::vector<uint8_t> state(kSites, 0);   // By site: 0 counting down, 1 requested, 2 done.
        uint32_t done = 0;
        while (done < kSites) {
            const bool all = published.load(std::memory_order_acquire);
            for (uint32_t id = 0; id < kSites; ++id) {
                if (state[id] == 2) continue;
                auto *word = reinterpret_cast<uint64_t *>(page->loopWordAddress(id / kWords, id % kWords));
                const uint64_t w = __atomic_load_n(word, __ATOMIC_ACQUIRE);
                if (w == 0) {
                    if (state[id] == 1)   // The wait for an answer.
                        while (__atomic_load_n(word, __ATOMIC_ACQUIRE) == 0) std::this_thread::yield();
                    else if (all)
                        bad.fetch_add(1, std::memory_order_relaxed);   // Wanted, but it reads as not wanted.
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

/// Runs the profile arm. This thread takes a profile block for each of 256 units from a `ProfileArena`, and announces
/// each with a release store.
///
/// A second thread, in the place of tier-0 code, records 1,000 calls of one call site in each block. It uses relaxed
/// atomic loads and stores where JIT code uses plain ones. Each call adds 1 to the site's first word, which counts the
/// calls whose target was read. It then counts the call's target in the first pair of words that holds the target's
/// descriptor or is empty. A quarter of the calls go to the target `dA` and the rest to `dB`. Two more threads, in the
/// place of the monitor, keep copying the announced blocks with `snapshotProfile` and evaluating the copies with
/// `quantiseProfile`. Those results are not checked, and nor is it checked that there were any.
///
/// Checks at the end that each block holds the exact counts of the site and of its two targets, with the word for the
/// slow path, the one for further targets and the third pair's descriptor still 0. `quantiseProfile` must then give
/// both targets as arms, `dB` first because it has more than half of the calls.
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
    // One function with one site, whose words begin at 0: the calls whose target was read, the slow path, four pairs of
    // a descriptor and its count, and the calls of further targets.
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
        // Returns atomic access to word `w` of `block`.
        auto word = [](uint64_t block, uint32_t w) {
            return std::atomic_ref<uint64_t>(reinterpret_cast<uint64_t *>(block)[w]);
        };
        // Adds 1 to word `w` of `block` with a load and a store, as tier-0 code does.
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
                    const uint64_t desc = i % 4 == 0 ? 0x2000 : 0x1000;   // `dA` 250 times and `dB` 750 times.
                    bump(b, 0);                                            // The calls whose target was read.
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
                        bump(b, 10);   // The calls of further targets.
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
    // `allocate` takes no lock and needs its calls one at a time. Only this thread makes them.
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

/// Runs the arms one after another and returns 0 if all pass. The first arm that fails ends the process with status 1.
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
