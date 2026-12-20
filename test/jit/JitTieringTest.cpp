// Hot detection for eco-run's tiering (plans/eco-run-tiering-05-hot-sampler.md, SYS_014):
// JitTiering/*. The switch and how it resolves, the sample ring, the address index, the sampler
// on a real timer and on forged signals, the monitor on a scripted source, and the engine end to
// end with the unit log's hot.csv.
//
// Every case that installs the sample handler, arms a timer or loads a program runs in a forked
// child (ForkedChild.hpp): the handler stays installed for the life of a process and one engine
// runs per process.
//
// No case asserts a time or a number of signals. One signal stands for `1 + overrun` sample
// periods, and the kernel sends at most one per scheduler tick whatever the period, so the cases
// compare sampled CPU (the sum of weights times the period) with the thread's own CPU clock, and
// where they must see something happen they wait for it (bounded only so that a broken build
// fails instead of hanging). The numbers the cases print are for the developer. See JitTests.hpp.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/jit/EcoHotSampler.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/platform/SignalReserve.hpp"

#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <pthread.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using eco::jit::HotLog;
using eco::jit::HotMonitor;
using eco::jit::HotSampler;
using eco::jit::HotSource;
using eco::jit::HotVerdict;
using eco::jit::kEngineUnit;
using eco::jit::kHostUnit;
using eco::jit::SampleRing;
using eco::jit::TierOff;
using eco::jit::TierPolicy;
using eco::jit::TierProbes;
using eco::jit::UnitCodeIndex;

// ---------------------------------------------------------------------------------------------
// The switch (Step 1)
// ---------------------------------------------------------------------------------------------

void testPolicyNames() {
    TierPolicy p = TierPolicy::Default;
    TEST_ASSERT(eco::jit::parseTierPolicy("on", p) && p == TierPolicy::On);
    TEST_ASSERT(eco::jit::parseTierPolicy("off", p) && p == TierPolicy::Off);
    p = TierPolicy::On;
    for (const char *bad : {"yes", "", "ON", "1", "default", "on "})
        TEST_ASSERT(!eco::jit::parseTierPolicy(bad, p));
    TEST_ASSERT(p == TierPolicy::On);   // a refusal leaves the output alone
    TEST_ASSERT(std::string(eco::jit::tierPolicyName(TierPolicy::Default)) == "default");
    TEST_ASSERT(std::string(eco::jit::tierPolicyName(TierPolicy::Off)) == "off");
    TEST_ASSERT(std::string(eco::jit::tierPolicyName(TierPolicy::On)) == "on");
    TEST_ASSERT(eco::jit::kDefaultTierPolicy == TierPolicy::Off);

    // Every reason's spelling in `eco-run --verbose`, those step 06 produces included.
    const std::pair<TierOff, const char *> names[] = {
        {TierOff::None, ""},
        {TierOff::Default, "default"},
        {TierOff::Flag, "--tier=off"},
        {TierOff::Environment, "ECO_RUN_TIER=off"},
        {TierOff::Level, "level"},
        {TierOff::Eager, "eager"},
        {TierOff::Platform, "platform"},
        {TierOff::OneThread, "one compile thread"},
        {TierOff::CoreSync, "membarrier"},
        {TierOff::Timer, "timer"},
        {TierOff::Census, "census"},
        {TierOff::Debugger, "debugger"},
    };
    for (const auto &[why, name] : names)
        TEST_ASSERT(std::string(eco::jit::tierOffName(why)) == name);
}

// The probes a resolution asked, and their scripted answers.
int gReserveCalls = 0, gTimerCalls = 0, gTracerCalls = 0;
bool gReserveAnswer = true, gTimerAnswer = true;
long gTracerAnswer = 0;

TierProbes scriptedProbes(const char *environment) {
    gReserveCalls = gTimerCalls = gTracerCalls = 0;
    gReserveAnswer = gTimerAnswer = true;
    gTracerAnswer = 0;
    TierProbes p;
    p.environment = environment;
    p.platform = true;
    p.reserveSignal = [] {
        ++gReserveCalls;
        return gReserveAnswer;
    };
    p.timer = [] {
        ++gTimerCalls;
        return gTimerAnswer;
    };
    p.tracerPid = [] {
        ++gTracerCalls;
        return gTracerAnswer;
    };
    return p;
}

void testResolvePolicy() {
    using eco::jit::resolveTierPolicyWith;
    std::string error;
    TierOff why = TierOff::None;

    // Nothing decides: off, reason default, and no probe ran.
    TierProbes p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::Default, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Default && error.empty());
    TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);

    // The flag.
    p = scriptedProbes("on");
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::Off, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Flag && error.empty());
    TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);
    p = scriptedProbes("off");
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::On);
    TEST_ASSERT(why == TierOff::None && error.empty());

    // The environment, when the flag is not given.
    p = scriptedProbes("off");
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::Default, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Environment && error.empty());
    p = scriptedProbes("on");
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::Default, true, 0, 8, p, error, why) == TierPolicy::On);
    TEST_ASSERT(why == TierOff::None && error.empty());
    TEST_ASSERT(gReserveCalls == 1 && gTimerCalls == 1 && gTracerCalls == 1);
    p = scriptedProbes("maybe");
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::Default, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(error == "ECO_RUN_TIER: expected off or on, got 'maybe'");
    error.clear();
    // A flag makes a bad variable irrelevant.
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::On);
    TEST_ASSERT(error.empty());

    // Asked for, and turned off.
    p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, false, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Eager);
    TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);
    p = scriptedProbes(nullptr);
    p.platform = false;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, false, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Platform);   // wins over eager: off Linux x86-64 every run is eager
    p = scriptedProbes(nullptr);
    gReserveAnswer = false;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Timer);
    p = scriptedProbes(nullptr);
    gTimerAnswer = false;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Timer);
    // 06: nothing to tier up to at or above the tier-up level; one compile thread; the call
    // census. None of them runs a probe, and they are tried in this order after eager.
    for (unsigned level : {2u, 3u}) {
        p = scriptedProbes(nullptr);
        TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, level, 8, p, error, why) == TierPolicy::Off);
        TEST_ASSERT(why == TierOff::Level);
        TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);
    }
    p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 1, 8, p, error, why) == TierPolicy::On);
    p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 1, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::OneThread);
    TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);
    p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 2, p, error, why) == TierPolicy::On);
    p = scriptedProbes(nullptr);
    p.census = true;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Census);
    TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);
    p = scriptedProbes(nullptr);
    p.census = true;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 2, 1, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Level);   // level, then one thread, then the census
    p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, false, 2, 1, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Eager);
    // D16: a tracer.
    p = scriptedProbes(nullptr);
    gTracerAnswer = 1;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Debugger);
    p = scriptedProbes(nullptr);
    gTracerAnswer = 0;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::On);
    TEST_ASSERT(why == TierOff::None && error.empty());
    // The default detector counts (CGEN_108, user ruling U6): it asks none of the sampler's
    // probes, so no signal, no timer and no tracer turns tiering off. The other conditions stand.
    using eco::jit::TierDetect;
    using eco::jit::tierProbesFor;
    TEST_ASSERT(eco::jit::kDefaultTierDetect == TierDetect::CountLoops);
    for (TierDetect d : {TierDetect::CountLoops, TierDetect::Count}) {
        p = scriptedProbes(nullptr);
        gReserveAnswer = gTimerAnswer = false;
        gTracerAnswer = 1;
        TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, tierProbesFor(d, p), error, why) ==
                    TierPolicy::On);
        TEST_ASSERT(why == TierOff::None && gReserveCalls == 0 && gTimerCalls == 0 && gTracerCalls == 0);
        TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 2, 8, tierProbesFor(d, p), error, why) ==
                    TierPolicy::Off);
        TEST_ASSERT(why == TierOff::Level);
        p.census = true;
        TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, tierProbesFor(d, p), error, why) ==
                    TierPolicy::Off);
        TEST_ASSERT(why == TierOff::Census);
    }
    // The sampler asks all three; the either detector asks for the signal and the tracer, not
    // the timer (its sampler may fail to start and leave the run counting).
    p = scriptedProbes(nullptr);
    gTimerAnswer = false;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, tierProbesFor(TierDetect::Sample, p), error,
                                      why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Timer && gReserveCalls == 1 && gTimerCalls == 1);
    for (TierDetect d : {TierDetect::Both, TierDetect::BothLoops}) {
        p = scriptedProbes(nullptr);
        gTimerAnswer = false;
        TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, tierProbesFor(d, p), error, why) ==
                    TierPolicy::On);
        TEST_ASSERT(gReserveCalls == 1 && gTimerCalls == 0 && gTracerCalls == 1);
        p = scriptedProbes(nullptr);
        gTracerAnswer = 1;
        TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, tierProbesFor(d, p), error, why) ==
                    TierPolicy::Off);
        TEST_ASSERT(why == TierOff::Debugger);
    }
}

void testHotMs() {
    uint64_t ms = 7;
    TEST_ASSERT(eco::jit::parseTierHotMs("0", ms) && ms == 0);
    TEST_ASSERT(eco::jit::parseTierHotMs("10", ms) && ms == 10);
    TEST_ASSERT(eco::jit::parseTierHotMs("3600000", ms) && ms == 3600000);
    for (const char *bad : {"", "x", "-1", "1.5", "3600001", "1000000000", " 5", "5 ", "+5"})
        TEST_ASSERT(!eco::jit::parseTierHotMs(bad, ms));
    TEST_ASSERT(ms == 3600000);
    // A value the caller gives is theta, whatever the environment says.
    std::string error;
    TEST_ASSERT(eco::jit::resolveTierHotNs(uint64_t(123), error) == 123 && error.empty());
}

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// ---------------------------------------------------------------------------------------------
// The ring and the index (Step 2)
// ---------------------------------------------------------------------------------------------

void testRing() {
    SampleRing ring(8);
    TEST_ASSERT(ring.capacity() == 8);
    SampleRing::Entry out[16];
    TEST_ASSERT(ring.pop(out, 16) == 0);
    // Order, across many wrap-arounds, in batches smaller and larger than what is there.
    uint64_t next = 1, expect = 1;
    for (int round = 0; round < 100; ++round) {
        const int n = 1 + round % 8;
        for (int k = 0; k < n; ++k)
            TEST_ASSERT(ring.push({next++, (uint32_t)n, 9}));
        const size_t max = (round % 3 == 0) ? 3 : 16;
        for (;;) {
            const size_t got = ring.pop(out, max);
            if (got == 0) break;
            TEST_ASSERT(got <= max);
            for (size_t k = 0; k < got; ++k) {
                TEST_ASSERT(out[k].pc == expect++);
                TEST_ASSERT(out[k].weight == (uint32_t)n && out[k].generation == 9);
            }
        }
    }
    TEST_ASSERT(expect == next);
    TEST_ASSERT(ring.dropped() == 0);
    // Full: the newest are dropped and counted, the oldest stay.
    for (uint64_t k = 0; k < 8; ++k) TEST_ASSERT(ring.push({100 + k, 1, 1}));
    TEST_ASSERT(!ring.push({200, 1, 1}));
    TEST_ASSERT(!ring.push({201, 1, 1}));
    TEST_ASSERT(ring.dropped() == 2);
    TEST_ASSERT(ring.pop(out, 16) == 8);
    for (uint64_t k = 0; k < 8; ++k) TEST_ASSERT(out[k].pc == 100 + k);
    // Room again.
    TEST_ASSERT(ring.push({300, 1, 1}));
    TEST_ASSERT(ring.push({301, 1, 1}));
    ring.clear();
    TEST_ASSERT(ring.pop(out, 16) == 0);
    TEST_ASSERT(ring.push({302, 1, 1}));
    TEST_ASSERT(ring.pop(out, 16) == 1 && out[0].pc == 302);
}

void testIndex() {
    UnitCodeIndex index;
    TEST_ASSERT(index.find(0x1000).unit == kHostUnit);   // an empty index
    index.add(0x5000, 0x5100, kEngineUnit, 0);            // the stub block
    index.add(0x10000, 0x10040, 3, 0);                    // ends inside a page
    index.add(0x10040, 0x12000, 4, 0);                    // begins where the last ended
    index.add(0x20000, 0x21000, 3, 1);                    // unit 3 again, tier 1, on pages of its own
    index.add(0x30000, 0x30000, 9, 0);                    // empty: ignored
    TEST_ASSERT(index.size() == 4);

    auto is = [&](uint64_t pc, uint32_t unit, int tier) {
        const UnitCodeIndex::Hit h = index.find(pc);
        return h.unit == unit && h.tier == tier;
    };
    TEST_ASSERT(is(0, kHostUnit, 0));
    TEST_ASSERT(is(0x4fff, kHostUnit, 0));                // below every record
    TEST_ASSERT(is(0x5000, kEngineUnit, 0));
    TEST_ASSERT(is(0x50ff, kEngineUnit, 0));
    TEST_ASSERT(is(0x5100, kHostUnit, 0));                // the end is exclusive
    TEST_ASSERT(is(0xffff, kHostUnit, 0));                // between records
    TEST_ASSERT(is(0x10000, 3, 0));
    TEST_ASSERT(is(0x1003f, 3, 0));
    TEST_ASSERT(is(0x10040, 4, 0));                       // the object boundary
    TEST_ASSERT(is(0x11fff, 4, 0));
    TEST_ASSERT(is(0x12000, kHostUnit, 0));
    TEST_ASSERT(is(0x20000, 3, 1));
    TEST_ASSERT(is(0x20fff, 3, 1));
    TEST_ASSERT(is(0x21000, kHostUnit, 0));               // above every record
    TEST_ASSERT(is(UINT64_MAX, kHostUnit, 0));
    TEST_ASSERT(index.overlaps() == 0 && index.full() == 0);

    // Overlaps are refused when the reader takes them, and counted: the first record keeps its
    // range.
    index.add(0x11000, 0x13000, 7, 0);    // overlaps the end of unit 4
    index.add(0xf000, 0x10001, 7, 0);     // overlaps the start of unit 3
    index.add(0x10010, 0x10020, 7, 0);    // inside unit 3
    index.add(0x4000, 0x30000, 7, 0);     // covers everything
    index.add(0x12000, 0x12800, 8, 0);    // touches unit 4's end: no overlap
    TEST_ASSERT(is(0x11800, 4, 0));
    TEST_ASSERT(index.overlaps() == 4);
    TEST_ASSERT(is(0x10000, 3, 0));
    TEST_ASSERT(is(0x10015, 3, 0));
    TEST_ASSERT(is(0x12000, 8, 0));
    TEST_ASSERT(is(0x12800, kHostUnit, 0));
    TEST_ASSERT(index.overlaps() == 4);

    // A full log drops further records and counts them; their addresses are host.
    UnitCodeIndex small(3);
    small.add(0x1000, 0x2000, 0, 0);
    small.add(0x2000, 0x3000, 1, 0);
    small.add(0x3000, 0x4000, 2, 0);
    small.add(0x4000, 0x5000, 3, 0);
    small.add(0x5000, 0x6000, 4, 0);
    TEST_ASSERT(small.size() == 3 && small.full() == 2);
    TEST_ASSERT(small.find(0x3800).unit == 2);
    TEST_ASSERT(small.find(0x4800).unit == kHostUnit);

    // More records than one chunk holds, read in two goes.
    UnitCodeIndex big;
    const uint32_t n = UnitCodeIndex::kChunkRecords * 2 + 17;
    for (uint32_t k = 0; k < n / 2; ++k) big.add(0x100000 + 64ull * k, 0x100000 + 64ull * k + 48, k, 0);
    TEST_ASSERT(big.find(0x100000 + 64ull * 5 + 47).unit == 5);
    for (uint32_t k = n / 2; k < n; ++k) big.add(0x100000 + 64ull * k, 0x100000 + 64ull * k + 48, k, 0);
    for (uint32_t k = 0; k < n; k += 97) {
        TEST_ASSERT(big.find(0x100000 + 64ull * k).unit == k);
        TEST_ASSERT(big.find(0x100000 + 64ull * k + 48).unit == kHostUnit);   // the gap after it
    }
    TEST_ASSERT(big.find(0x100000 + 64ull * (n - 1) + 47).unit == n - 1);
    TEST_ASSERT(big.size() == n && big.overlaps() == 0 && big.full() == 0);
}

// ---------------------------------------------------------------------------------------------
// The monitor on a scripted source, and hot.csv's text
// ---------------------------------------------------------------------------------------------

/**
 * A hot source that reports what the test queued, and records what was called and where.
 */
struct ScriptedSource : HotSource {
    std::mutex mutex;
    std::vector<HotVerdict> queued;      // reported by the next poll
    std::vector<std::string> calls;      // "start", "stop", "poll"
    std::atomic<int> polls{0};
    std::atomic<int> pollsAfterStop{0};
    std::atomic<bool> stopped{false};
    bool startAnswer = true;
    std::thread::id startThread, pollThread;
    bool pollBlocksUsr1 = false, pollBlocksSample = false, pollBlocksSegv = true, pollBlocksAbrt = true;

    bool start(std::string &why) override {
        std::lock_guard<std::mutex> lock(mutex);
        calls.push_back("start");
        startThread = std::this_thread::get_id();
        if (!startAnswer) why = "scripted refusal";
        return startAnswer;
    }
    void stop() override {
        std::lock_guard<std::mutex> lock(mutex);
        calls.push_back("stop");
        stopped = true;
    }
    void poll(int64_t, std::vector<HotVerdict> &over) override {
        std::lock_guard<std::mutex> lock(mutex);
        if (calls.empty() || calls.back() != "poll") calls.push_back("poll");
        pollThread = std::this_thread::get_id();
#if !defined(_WIN32)
        sigset_t mask;
        pthread_sigmask(SIG_SETMASK, nullptr, &mask);
        pollBlocksUsr1 = sigismember(&mask, SIGUSR1) == 1;
        pollBlocksSample = sigismember(&mask, eco::jit::kTierSampleSignal) == 1;
        pollBlocksSegv = sigismember(&mask, SIGSEGV) == 1;
        pollBlocksAbrt = sigismember(&mask, SIGABRT) == 1;
#endif
        for (const HotVerdict &v : queued) over.push_back(v);
        queued.clear();
        ++polls;
        if (stopped) ++pollsAfterStop;
    }
    const char *name() const override { return "scripted"; }
    void describe(HotLog &log) override {
        log.pairs = {{"a", "1"}, {"b", "two"}};
        log.columns = {"score"};
        log.rows = {{2, {"20"}}, {5, {"50"}}, {6, {"60"}}};
    }
    uint64_t score(uint32_t) const override { return 0; }
};

// Waits until `done` holds; false at the bound.
bool waitFor(const std::function<bool()> &done) {
    const auto bound = Clock::now() + 60s;
    while (!done()) {
        if (Clock::now() > bound) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

void testMonitorVerdicts() {
    ScriptedSource source;
    HotMonitor::Config c;
    c.units = 8;
    HotMonitor monitor(source, c);
    std::vector<std::pair<uint32_t, uint64_t>> told;
    monitor.setOverListener([&](uint32_t unit, uint64_t score) { told.push_back({unit, score}); });
    TEST_ASSERT(monitor.overAt(2) == 0 && monitor.unitsOver() == 0);
    monitor.pollNow(1000);
    TEST_ASSERT(told.empty());
    source.queued = {{2, 11}, {5, 12}};
    monitor.pollNow(2000);
    TEST_ASSERT(told.size() == 2 && told[0] == std::make_pair(2u, uint64_t(11)));
    TEST_ASSERT(told[1] == std::make_pair(5u, uint64_t(12)));
    TEST_ASSERT(monitor.overAt(2) == 2000 && monitor.overAt(5) == 2000 && monitor.overAt(3) == 0);
    // A unit is told once; one out of range is ignored.
    source.queued = {{2, 99}, {6, 13}, {8, 1}, {kHostUnit, 1}};
    monitor.pollNow(3000);
    TEST_ASSERT(told.size() == 3 && told[2] == std::make_pair(6u, uint64_t(13)));
    TEST_ASSERT(monitor.overAt(2) == 2000 && monitor.overAt(6) == 3000);
    TEST_ASSERT(monitor.unitsOver() == 3);
    TEST_ASSERT(monitor.overAt(8) == 0 && monitor.overAt(kHostUnit) == 0);

    // hot.csv from the source's description, the monitor's times and a state per unit.
    HotLog log;
    source.describe(log);
    const std::string text = eco::jit::formatHotCsv(log, monitor, 1000, [](uint32_t unit) {
        return unit == 5 ? "cold" : "over";
    });
    TEST_ASSERT(text == "# eco-run hot samples v1 a=1 b=two\n"
                        "unit,score,state,over_s\n"
                        "2,20,over,0.000001\n"
                        "5,50,cold,0.000001\n"
                        "6,60,over,0.000002\n");
    HotLog none;
    none.columns = {"samples", "cpu_s"};
    TEST_ASSERT(eco::jit::formatHotCsv(none, monitor, 0, nullptr) ==
                "# eco-run hot samples v1\nunit,samples,cpu_s,state,over_s\n");
}

void testMonitorThread() {
    // A source that cannot start: its reason comes back and no thread runs.
    {
        ScriptedSource source;
        source.startAnswer = false;
        HotMonitor::Config c;
        c.units = 4;
        HotMonitor monitor(source, c);
        std::string why;
        TEST_ASSERT(!monitor.start(why));
        TEST_ASSERT(why == "scripted refusal");
        TEST_ASSERT(!monitor.running() && monitor.startedNs() == 0);
        monitor.stop();
        TEST_ASSERT(source.polls == 0);
    }
    static std::atomic<int> started{0}, ending{0};
    started = 0;
    ending = 0;
    ScriptedSource source;
    HotMonitor::Config c;
    c.units = 4;
    c.period = 1ms;
    c.threadStarted = [] { ++started; };
    c.threadEnding = [] { ++ending; };
    std::atomic<int> told{0};
    std::thread::id toldOn;
    {
        HotMonitor monitor(source, c);
        monitor.setOverListener([&](uint32_t, uint64_t) {
            toldOn = std::this_thread::get_id();
            ++told;
        });
        std::string why;
        TEST_ASSERT(monitor.start(why));
        TEST_ASSERT(monitor.running() && monitor.startedNs() != 0);
        TEST_ASSERT(!monitor.start(why));   // already running
        // The thread polls by itself, and tells the listener of a verdict on its own thread.
        TEST_ASSERT(waitFor([&] { return source.polls.load() >= 3; }));
        {
            std::lock_guard<std::mutex> lock(source.mutex);
            source.queued = {{1, 5}};
        }
        TEST_ASSERT(waitFor([&] { return told.load() == 1; }));
        TEST_ASSERT(monitor.overAt(1) != 0 && monitor.unitsOver() == 1);
        monitor.stop();
        TEST_ASSERT(!monitor.running());
        // The source stopped first, and the thread polled once more afterwards.
        TEST_ASSERT(source.pollsAfterStop.load() >= 1);
        const int polls = source.polls.load();
        monitor.stop();   // idempotent
        TEST_ASSERT(source.polls.load() == polls);
    }
    TEST_ASSERT(started == 1 && ending == 1);
    TEST_ASSERT(source.calls.size() >= 4);
    TEST_ASSERT(source.calls[0] == "start" && source.calls[1] == "poll" && source.calls[2] == "stop");
    TEST_ASSERT(source.calls[3] == "poll");
    TEST_ASSERT(source.startThread == std::this_thread::get_id());
    TEST_ASSERT(source.pollThread != std::this_thread::get_id() && source.pollThread == toldOn);
#if !defined(_WIN32)
    // The monitor thread takes no asynchronous signal, and still takes a fault or an abort.
    TEST_ASSERT(source.pollBlocksUsr1 && source.pollBlocksSample);
    TEST_ASSERT(!source.pollBlocksSegv && !source.pollBlocksAbrt);
    // The thread that started it kept its own mask.
    sigset_t mask;
    pthread_sigmask(SIG_SETMASK, nullptr, &mask);
    TEST_ASSERT(sigismember(&mask, SIGUSR1) == 0);
#endif
}

#if defined(__linux__) && defined(__x86_64__)   // the sampler runs here only

// ---------------------------------------------------------------------------------------------
// The sampler (Step 3)
// ---------------------------------------------------------------------------------------------

constexpr auto kWaitBound = 60s;

// Runs `scenario` in a forked child and fails with its stderr when it does not exit 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
    if (!r.stderrText.empty()) std::cout << r.stderrText;
}

// The calling thread's CPU time in nanoseconds.
uint64_t threadCpuNs() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// An index in which every address but 0 belongs to unit 0.
void everythingIsUnitZero(UnitCodeIndex &index) { index.add(1, UINT64_MAX, 0, 0); }

// A sampler configuration whose timer never expires in a test: only forged signals arrive.
HotSampler::Config quietConfig(uint32_t units) {
    HotSampler::Config c;
    c.units = units;
    c.periodNs = 3600ull * 1000000000ull;
    return c;
}

// Calls the handler as the kernel would for a timer expiry of `generation` with `overrun`
// overruns, interrupted at `pc`.
void forgeSample(uint32_t generation, int overrun, uint64_t pc) {
    siginfo_t info;
    std::memset(&info, 0, sizeof info);
    info.si_signo = eco::jit::kTierSampleSignal;
    info.si_code = SI_TIMER;
    info.si_value.sival_int = (int)generation;
    info.si_overrun = overrun;
    ucontext_t uc;
    std::memset(&uc, 0, sizeof uc);
    uc.uc_mcontext.gregs[REG_RIP] = (greg_t)pc;
    HotSampler::onSample(eco::jit::kTierSampleSignal, &info, &uc);
}

// (a), (f): a thread that burns CPU is sampled, and the weights add up to its CPU time.
void testSamplerWeighsCpu() {
    inChild([] {
        UnitCodeIndex index;
        everythingIsUnitZero(index);
        HotSampler::Config c;
        c.units = 1;
        c.hotNs = 50'000'000;
        HotSampler sampler(index, c);
        std::string why;
        if (!sampler.start(why)) {
            std::fprintf(stderr, "start: %s\n", why.c_str());
            return 1;
        }
        CHILD_CHECK(sampler.running() && HotSampler::handlerInstalled());
        const uint64_t cpu0 = threadCpuNs();
        // Burn CPU until 300 ms of it were sampled, polling as the monitor would.
        const uint64_t want = 300'000'000;
        std::vector<HotVerdict> over;
        const auto bound = Clock::now() + kWaitBound;
        volatile uint64_t sink = 1;
        while (sampler.unitCpuNs(0) < want) {
            for (int k = 0; k < 20000; ++k) sink = sink * 6364136223846793005ull + 1442695040888963407ull;
            sampler.poll(0, over);
            if (Clock::now() > bound) {
                std::fprintf(stderr, "no 300 ms of samples within the bound: %llu ns in %llu signals\n",
                             (unsigned long long)sampler.unitCpuNs(0),
                             (unsigned long long)sampler.totals().samples);
                return 1;
            }
        }
        sampler.stop();
        const uint64_t cpu = threadCpuNs() - cpu0;
        sampler.poll(0, over);
        CHILD_CHECK(!sampler.running());
        const eco::jit::HotSourceTotals t = sampler.totals();
        const uint64_t sampled = sampler.unitCpuNs(0);
        std::fprintf(stderr,
                     "  sampler: %llu signals for %.1f ms of thread CPU, sampled %.1f ms, mean weight %.2f "
                     "(effective period %.2f ms at a %.0f ms period)\n",
                     (unsigned long long)t.samples, (double)cpu / 1e6, (double)sampled / 1e6,
                     (double)sampler.weight() / (double)t.samples,
                     (double)sampler.weight() / (double)t.samples * (double)c.periodNs / 1e6,
                     (double)c.periodNs / 1e6);
        // Every sample was this thread's, in unit 0; none was lost or stray.
        CHILD_CHECK(t.samples >= 1 && sampler.unitSamples(0) == t.samples);
        CHILD_CHECK(sampler.weight() >= t.samples);
        CHILD_CHECK(t.sampledNs == sampled && sampled == sampler.weight() * c.periodNs);
        CHILD_CHECK(t.dropped == 0 && sampler.strays() == 0);
        // The weights stand for the CPU the thread used: within 15 %. (Counting signals instead
        // would be wrong by the mean weight.)
        const double ratio = (double)sampled / (double)cpu;
        if (ratio < 0.85 || ratio > 1.15) {
            std::fprintf(stderr, "sampled CPU is %.3f of the thread's CPU time\n", ratio);
            return 1;
        }
        // The unit crossed theta, once.
        CHILD_CHECK(over.size() == 1 && over[0].unit == 0 && over[0].score >= c.hotNs);
        return 0;
    });
}

// (b): a thread that does not run is not sampled, however long it waits.
void testSamplerSkipsBlockedThread() {
    inChild([] {
        UnitCodeIndex index;
        everythingIsUnitZero(index);
        HotSampler::Config c;
        c.units = 1;
        HotSampler sampler(index, c);
        std::mutex m;
        std::condition_variable cv;
        bool blocked = false, release = false;
        uint64_t sampledNs = 0, cpuNs = 0;
        std::string why;
        bool startedOk = false;
        std::thread sleeper([&] {
            startedOk = sampler.start(why);
            const uint64_t cpu0 = threadCpuNs();
            {
                std::unique_lock<std::mutex> lock(m);
                blocked = true;
                cv.notify_all();
                cv.wait(lock, [&] { return release; });
            }
            sampler.stop();
            cpuNs = threadCpuNs() - cpu0;
            std::vector<HotVerdict> over;
            sampler.poll(0, over);
            sampledNs = sampler.totals().sampledNs;
        });
        {
            std::unique_lock<std::mutex> lock(m);
            cv.wait(lock, [&] { return blocked; });
        }
        // While it is blocked this thread uses 100 ms of CPU, so at least that much time passes:
        // a timer on wall time, or on the process's CPU, would have sampled the sleeper.
        const uint64_t mine = threadCpuNs();
        volatile uint64_t sink = 1;
        while (threadCpuNs() - mine < 100'000'000)
            for (int k = 0; k < 20000; ++k) sink = sink * 6364136223846793005ull + 1442695040888963407ull;
        {
            std::lock_guard<std::mutex> lock(m);
            release = true;
        }
        cv.notify_all();
        sleeper.join();
        if (!startedOk) {
            std::fprintf(stderr, "start: %s\n", why.c_str());
            return 1;
        }
        // It is sampled for no more than the CPU it used itself (next to nothing), plus one period.
        if (sampledNs > cpuNs + c.periodNs) {
            std::fprintf(stderr, "a blocked thread was sampled for %llu ns; it used %llu ns of CPU\n",
                         (unsigned long long)sampledNs, (unsigned long long)cpuNs);
            return 1;
        }
        CHILD_CHECK(cpuNs < 50'000'000);   // the sleeper did not spin
        return 0;
    });
}

// R-B4: the weight of a sample is 1 + its overrun count, and theta is met in sampled CPU, not in
// signals (forged signals: the kernel's own are not in a test's hands).
void testSamplerWeights() {
    inChild([] {
        UnitCodeIndex index;
        index.add(0x5000, 0x6000, kEngineUnit, 0);
        index.add(0x10000, 0x11000, 0, 0);
        index.add(0x20000, 0x21000, 1, 0);
        index.add(0x30000, 0x31000, 1, 1);   // unit 1's tier-1 code
        HotSampler::Config c = quietConfig(3);
        c.hotNs = 10ull * c.periodNs;          // theta: ten periods
        HotSampler sampler(index, c);
        std::string why;
        if (!sampler.start(why)) {
            std::fprintf(stderr, "start: %s\n", why.c_str());
            return 1;
        }
        const uint32_t g = sampler.generation();
        std::vector<HotVerdict> over;
        // Unit 0: three signals with three overruns each are twelve periods: over at the third.
        forgeSample(g, 3, 0x10010);
        forgeSample(g, 3, 0x10020);
        sampler.poll(0, over);
        CHILD_CHECK(over.empty() && sampler.unitCpuNs(0) == 8 * c.periodNs);
        forgeSample(g, 3, 0x10030);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 1 && over[0].unit == 0 && over[0].score == 12 * c.periodNs);
        // Unit 1: nine signals without overrun are nine periods: not over, though it got three
        // times the signals. Both tiers' code counts for the unit.
        for (int k = 0; k < 9; ++k) forgeSample(g, 0, k % 2 ? 0x20040 : 0x30040);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 1 && sampler.unitCpuNs(1) == 9 * c.periodNs);
        CHILD_CHECK(sampler.unitSamples(1) == 9 && sampler.unitSamples(0) == 3);
        forgeSample(g, 0, 0x20040);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 2 && over[1].unit == 1 && over[1].score == 10 * c.periodNs);
        // A unit is reported once.
        forgeSample(g, 100, 0x10010);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 2);
        // Engine and host, and a negative overrun count read as none.
        forgeSample(g, 1, 0x5010);
        forgeSample(g, 4, 0x7777);
        forgeSample(g, -1, 0x7777);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 2 && sampler.unitCpuNs(2) == 0);
        const eco::jit::HotSourceTotals t = sampler.totals();
        CHILD_CHECK(t.samples == 17 && sampler.weight() == 12 + 10 + 101 + 2 + 5 + 1);
        CHILD_CHECK(t.sampledNs == sampler.weight() * c.periodNs && t.dropped == 0);
        CHILD_CHECK(sampler.strays() == 0);
        sampler.stop();
        // What hot.csv shows of it.
        HotLog log;
        sampler.describe(log);
        auto pair = [&](const char *key) {
            for (const auto &[k, v] : log.pairs)
                if (k == key) return v;
            return std::string("<missing>");
        };
        CHILD_CHECK(log.pairs.size() == 11 && log.pairs[0].first == "period_ns");
        CHILD_CHECK(pair("period_ns") == std::to_string(c.periodNs));
        CHILD_CHECK(pair("samples") == "17" && pair("weight") == "131");
        CHILD_CHECK(pair("dropped") == "0" && pair("stray") == "0");
        CHILD_CHECK(pair("overlaps") == "0" && pair("log_full") == "0");
        CHILD_CHECK(pair("engine_s") == "7200.000000" && pair("host_s") == "21600.000000");
        CHILD_CHECK(log.pairs[9].first == "theta_ms" && pair("theta_ms") == "3.6e+07");
        // five of unit 1's ten signals were in its tier-1 object
        CHILD_CHECK(log.pairs[10].first == "tier1_s" && pair("tier1_s") == "18000.000000");
        CHILD_CHECK(log.columns.size() == 2 && log.columns[0] == "samples" && log.columns[1] == "cpu_s");
        CHILD_CHECK(log.rows.size() == 2);   // unit 2 has no sample and no row
        CHILD_CHECK(log.rows[0].unit == 0 && log.rows[0].cells[0] == "4");
        CHILD_CHECK(log.rows[1].unit == 1 && log.rows[1].cells[0] == "10" &&
                    log.rows[1].cells[1] == "36000.000000");
        return 0;
    });
}

// Theta 0: every sampled unit is over at its first sample.
void testSamplerThetaZero() {
    inChild([] {
        UnitCodeIndex index;
        index.add(0x10000, 0x11000, 0, 0);
        index.add(0x20000, 0x21000, 1, 0);
        HotSampler::Config c = quietConfig(2);
        c.hotNs = 0;
        HotSampler sampler(index, c);
        std::string why;
        CHILD_CHECK(sampler.start(why));
        std::vector<HotVerdict> over;
        sampler.poll(0, over);
        CHILD_CHECK(over.empty());   // a unit never sampled is not over
        forgeSample(sampler.generation(), 0, 0x20000);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 1 && over[0].unit == 1);
        return 0;
    });
}

// (c), (d), (g), (h): what is not a sample of this run is a stray and is stored nowhere.
void testSamplerStrays() {
    inChild([] {
        UnitCodeIndex index;
        everythingIsUnitZero(index);
        HotSampler first(index, quietConfig(1));
        std::string why;
        if (!first.start(why)) {
            std::fprintf(stderr, "start: %s\n", why.c_str());
            return 1;
        }
        std::vector<HotVerdict> over;
        // (c) Signals from outside: kill, and sigqueue with a value. One thread, so each is
        // taken before its call returns.
        CHILD_CHECK(kill(getpid(), eco::jit::kTierSampleSignal) == 0);
        sigval v;
        v.sival_int = (int)first.generation();
        CHILD_CHECK(sigqueue(getpid(), eco::jit::kTierSampleSignal, v) == 0);
        first.poll(0, over);
        CHILD_CHECK(first.strays() == 2 && first.totals().samples == 0);
        // (h) A timer instance that reaches a thread other than the one sampled.
        std::thread other([&] { forgeSample(first.generation(), 0, 0x1234); });
        other.join();
        first.poll(0, over);
        CHILD_CHECK(first.strays() == 3 && first.totals().samples == 0);
        // The same instance on the sampled thread is a sample.
        forgeSample(first.generation(), 0, 0x1234);
        first.poll(0, over);
        CHILD_CHECK(first.strays() == 3 && first.totals().samples == 1);
        // A second sampler cannot start beside it.
        HotSampler second(index, quietConfig(1));
        CHILD_CHECK(!second.start(why) && why.find("another sampler") != std::string::npos);
        // What the first run leaves in the ring is not the second run's.
        forgeSample(first.generation(), 0, 0x1234);
        first.stop();
        first.stop();   // idempotent
        CHILD_CHECK(!first.running());
        // (d) Stop, then a new start with a new generation.
        if (!second.start(why)) {
            std::fprintf(stderr, "second start: %s\n", why.c_str());
            return 1;
        }
        CHILD_CHECK(second.generation() == first.generation() + 1);
        second.poll(0, over);
        CHILD_CHECK(second.totals().samples == 0 && second.strays() == 0);   // the ring was emptied
        // An instance of the first run's timer that arrives late.
        forgeSample(first.generation(), 0, 0x1234);
        second.poll(0, over);
        CHILD_CHECK(second.strays() == 1 && second.totals().samples == 0);
        // (g) An entry of the earlier generation in the ring itself.
        CHILD_CHECK(HotSampler::ring().push({0x1234, 1, first.generation()}));
        CHILD_CHECK(HotSampler::ring().push({0x1234, 2, second.generation()}));
        second.poll(0, over);
        CHILD_CHECK(second.strays() == 2 && second.totals().samples == 1 && second.weight() == 2);
        CHILD_CHECK(over.empty() || over[0].unit == 0);
        // The first sampler's counts did not move.
        CHILD_CHECK(first.totals().samples == 1);
        second.stop();
        // The handler stays installed after a stop: a late signal is dropped, not fatal.
        CHILD_CHECK(HotSampler::handlerInstalled());
        CHILD_CHECK(kill(getpid(), eco::jit::kTierSampleSignal) == 0);
        return 0;
    });
}

void foreignHandler(int) {}

// (e): somebody else's handler is left alone, and the sampler says why it did not start. A
// process that starts with the signal ignored (SYS_013) is not "somebody else".
void testSamplerForeignHandler() {
    inChild([] {
        UnitCodeIndex index;
        everythingIsUnitZero(index);
        struct sigaction foreign;
        std::memset(&foreign, 0, sizeof foreign);
        foreign.sa_handler = &foreignHandler;
        sigemptyset(&foreign.sa_mask);
        CHILD_CHECK(sigaction(eco::jit::kTierSampleSignal, &foreign, nullptr) == 0);
        HotSampler sampler(index, quietConfig(1));
        std::string why;
        CHILD_CHECK(!sampler.start(why));
        CHILD_CHECK(why == "signal 61 has another handler");
        CHILD_CHECK(!sampler.running() && !HotSampler::handlerInstalled());
        struct sigaction cur;
        CHILD_CHECK(sigaction(eco::jit::kTierSampleSignal, nullptr, &cur) == 0);
        CHILD_CHECK(cur.sa_handler == &foreignHandler);
        std::vector<HotVerdict> over;
        sampler.poll(0, over);   // harmless on a sampler that never started
        CHILD_CHECK(sampler.totals().samples == 0 && sampler.strays() == 0);
        // Ignored, as after the exec of `eco run`: the sampler installs its handler.
        CHILD_CHECK(signal(eco::jit::kTierSampleSignal, SIG_IGN) != SIG_ERR);
        if (!sampler.start(why)) {
            std::fprintf(stderr, "start over SIG_IGN: %s\n", why.c_str());
            return 1;
        }
        CHILD_CHECK(HotSampler::handlerInstalled());
        struct sigaction mine;
        CHILD_CHECK(sigaction(eco::jit::kTierSampleSignal, nullptr, &mine) == 0);
        CHILD_CHECK((mine.sa_flags & (SA_SIGINFO | SA_RESTART | SA_ONSTACK)) ==
                    (SA_SIGINFO | SA_RESTART | SA_ONSTACK));
        sampler.stop();
        CHILD_CHECK(eco::jit::probeSampleTimer());
        return 0;
    });
}

// ---------------------------------------------------------------------------------------------
// The engine (Step 4) and the loader's flags (Step 5)
// ---------------------------------------------------------------------------------------------

// main calls @spin until @stop is set; @spin runs a loop of its own, so the time goes into
// @spin's unit (a unit of its own with ECO_JIT_UNIT_MAX_OPS=0). main returns the number of calls.
const char *kSpinProgram = R"mlir(
module {
  llvm.mlir.global external @stop(0 : i64) : i64
  llvm.func @spin(%x: i64) -> i64 {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %three = llvm.mlir.constant(3 : i64) : i64
    %n = llvm.mlir.constant(200000 : i64) : i64
    llvm.br ^head(%zero, %x : i64, i64)
  ^head(%i: i64, %acc: i64):
    %more = llvm.icmp "slt" %i, %n : i64
    llvm.cond_br %more, ^body, ^done(%acc : i64)
  ^body:
    %m = llvm.mul %acc, %three : i64
    %a = llvm.add %m, %i : i64
    %i1 = llvm.add %i, %one : i64
    llvm.br ^head(%i1, %a : i64, i64)
  ^done(%r: i64):
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %p = llvm.mlir.addressof @stop : !llvm.ptr
    llvm.br ^head(%zero, %zero : i64, i64)
  ^head(%calls: i64, %acc: i64):
    %s = llvm.load volatile %p : !llvm.ptr -> i64
    %go = llvm.icmp "eq" %s, %zero : i64
    llvm.cond_br %go, ^body, ^done(%calls : i64)
  ^body:
    %a = llvm.call @spin(%acc) : (i64) -> i64
    %c1 = llvm.add %calls, %one : i64
    llvm.br ^head(%c1, %a : i64, i64)
  ^done(%r: i64):
    llvm.return %r : i64
  }
}
)mlir";

// A fresh directory for a child's unit log, and the log prefix inside it.
std::string unitLogPrefix() {
    std::string dir = "/tmp/eco-jit-tiering-XXXXXX";
    if (!mkdtemp(dir.data())) return {};
    return dir + "/log";
}

std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool fileExists(const std::string &path) { return access(path.c_str(), F_OK) == 0; }

std::string firstLine(const std::string &text) { return text.substr(0, text.find('\n')); }

std::vector<std::string> splitOn(const std::string &text, char sep) {
    std::vector<std::string> parts;
    std::stringstream ss(text);
    std::string part;
    while (std::getline(ss, part, sep)) parts.push_back(part);
    return parts;
}

// The value of ` key=` in a unit log's first line, or "<missing>".
std::string pairOf(const std::string &line, const std::string &key) {
    const size_t at = line.find(" " + key + "=");
    if (at == std::string::npos) return "<missing>";
    const size_t from = at + key.size() + 2;
    return line.substr(from, line.find(' ', from) - from);
}

eco::jit::LoadOptions spinLoadOptions(TierPolicy tier) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    unsetenv("ECO_RUN_TIER");
    unsetenv("ECO_RUN_TIER_HOT_MS");
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitTiering: ";
    o.tier = tier;
    // These cases are the sampler's (SYS_014). The default detector counts (CGEN_108, user
    // ruling U6), so the sampler is named: it stays covered while it is a test-host choice.
    o.tierDetect = eco::jit::TierDetect::Sample;
    return o;
}

uint32_t unitOf(const eco::jit::LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

// Runs the spin program's main on this thread until `enough` holds (checked on another thread),
// then lets it return. Returns main's value, or -1 when the bound was reached first.
int64_t runSpinUntil(eco::jit::LinkedProgram &p, const std::function<bool()> &enough) {
    auto stopAt = p.engine->jit().lookupAll({"stop"});
    if (!stopAt) {
        std::fprintf(stderr, "lookup: %s\n", llvm::toString(stopAt.takeError()).c_str());
        return -1;
    }
    volatile int64_t *stop = reinterpret_cast<volatile int64_t *>((*stopAt)[0]);
    std::atomic<bool> bounded{false};
    std::thread watcher([&] {
        const auto bound = Clock::now() + kWaitBound;
        while (!enough()) {
            if (Clock::now() > bound) {
                bounded = true;
                break;
            }
            std::this_thread::sleep_for(1ms);
        }
        *stop = 1;
    });
    const int64_t calls = p.entry();
    watcher.join();
    return bounded ? -1 : calls;
}

// With tiering on, a run samples its mutator, finds the unit the time goes into, and writes
// hot.csv; the unit log says tier=on.
void testEngineHotCsv() {
    inChild([] {
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o = spinLoadOptions(TierPolicy::On);
        static std::atomic<int> hooks{0};
        o.publishHooks.push_back([](uint32_t, int, uint64_t, uint64_t) { ++hooks; });
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kSpinProgram, "spin"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        eco::jit::LazyEngine &e = *p->engine;
        if (p->tier != TierPolicy::On) {
            std::fprintf(stderr, "tiering resolved off (%s)\n", eco::jit::tierOffName(p->tierOff));
            return 1;
        }
        CHILD_CHECK(p->tierOff == TierOff::None && e.tierPolicy() == TierPolicy::On);
        CHILD_CHECK(e.hotSource() && e.hotMonitor());
        CHILD_CHECK(std::string(e.hotSource()->name()) == "sample");
        CHILD_CHECK(e.tierHotNs() == 10'000'000);
        CHILD_CHECK(eco_signal_reserved(eco::jit::kTierSampleSignal) == 1);   // the load reserved it
        // Nothing is armed before main: no handler, no monitor thread, no sample.
        CHILD_CHECK(!HotSampler::handlerInstalled() && !e.hotMonitor()->running());
        CHILD_CHECK(p->lazyTotals().tierSamples == 0);
        const uint32_t spin = unitOf(e, "spin"), main = unitOf(e, "eco_main");
        CHILD_CHECK(spin != main);
        e.markMainStarted();
        CHILD_CHECK(HotSampler::handlerInstalled() && e.hotMonitor()->running());
        CHILD_CHECK(e.tierPolicy() == TierPolicy::On && e.tierOffDetail().empty());
        // Run until the monitor found @spin's unit hot and three thetas of it were sampled.
        const int64_t calls = runSpinUntil(*p, [&] {
            return e.hotMonitor()->overAt(spin) != 0 && e.hotSource()->score(spin) >= 30'000'000;
        });
        if (calls < 0) {
            std::fprintf(stderr, "@spin's unit was not found hot within the bound (%llu ns sampled)\n",
                         (unsigned long long)e.hotSource()->score(spin));
            return 1;
        }
        CHILD_CHECK(calls >= 1);
        CHILD_CHECK(!fileExists(prefix + ".hot.csv"));   // written at the exit report only
        p->finishForExit();
        CHILD_CHECK(!e.hotMonitor()->running());
        CHILD_CHECK(HotSampler::handlerInstalled());     // never uninstalled
        const eco::jit::LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierSamples > 0 && t.tierSampledNs >= 30'000'000 && t.tierSamplesDropped == 0);
        CHILD_CHECK(e.tierUnitsOver() >= 1);
        CHILD_CHECK(hooks.load() >= 2);   // a caller's hooks still see every publication

        // events.csv's first line.
        const std::string events = firstLine(readFile(prefix + ".events.csv"));
        CHILD_CHECK(pairOf(events, "tier") == "on" && pairOf(events, "tier_hot_ms") == "10");
        CHILD_CHECK(events.find(" spec_threads=") < events.find(" tier=on tier_hot_ms=10 tier_level=2"));
        // 06's keys come last: the level, k and the eligible units.
        CHILD_CHECK(pairOf(events, "tier_level") == "2");
        CHILD_CHECK(pairOf(events, "tier_threads") == std::to_string(e.tierThreads()));
        CHILD_CHECK(pairOf(events, "tier_eligible") == std::to_string(e.tierEligibleUnits()));
        CHILD_CHECK(events.find(" tier_level=") < events.find(" tier_threads=") &&
                    events.find(" tier_threads=") < events.find(" tier_eligible="));

        // hot.csv.
        const std::vector<std::string> lines = splitOn(readFile(prefix + ".hot.csv"), '\n');
        CHILD_CHECK(lines.size() >= 3);
        const std::string &head = lines[0];
        CHILD_CHECK(head.rfind("# eco-run hot samples v1 period_ns=1000000 samples=", 0) == 0);
        for (const char *key : {"period_ns", "samples", "weight", "dropped", "stray", "overlaps",
                                "log_full", "host_s", "engine_s", "theta_ms", "tier1_s"})
            CHILD_CHECK(pairOf(head, key) != "<missing>");
        CHILD_CHECK(pairOf(head, "samples") == std::to_string(t.tierSamples));
        CHILD_CHECK(pairOf(head, "dropped") == "0" && pairOf(head, "stray") == "0");
        CHILD_CHECK(pairOf(head, "overlaps") == "0" && pairOf(head, "log_full") == "0");
        CHILD_CHECK(pairOf(head, "theta_ms") == "10");
        CHILD_CHECK(std::stoull(pairOf(head, "weight")) * 1'000'000ull == t.tierSampledNs);
        CHILD_CHECK(lines[1] == "unit,samples,cpu_s,state,over_s");
        // One row per sampled unit, in unit order; @spin's has the most CPU and is over.
        double best = -1, spinCpu = -1;
        long last = -1;
        std::string spinState, spinOver;
        for (size_t k = 2; k < lines.size(); ++k) {
            const std::vector<std::string> cells = splitOn(lines[k] + ",", ',');
            CHILD_CHECK(cells.size() >= 4);
            const long unit = std::stol(cells[0]);
            CHILD_CHECK(unit > last && std::stoull(cells[1]) >= 1);
            last = unit;
            const double cpu = std::stod(cells[2]);
            best = std::max(best, cpu);
            // The state is the unit's tier state as the run ended (06); a unit has an over time
            // exactly when it was sampled for theta, and a unit found hot is never left cold.
            const bool over = cells.size() > 4 && !cells[4].empty();
            bool known = false;
            for (const char *s : {"ineligible", "cold", "queued", "lowering", "linking", "hot",
                                  "abandoned", "cancelled"})
                known = known || cells[3] == s;
            CHILD_CHECK(known);
            CHILD_CHECK(over == (cpu >= 0.010));
            CHILD_CHECK(!(over && cells[3] == "cold"));
            if ((uint32_t)unit == spin) {
                spinCpu = cpu;
                spinState = cells[3];
                spinOver = cells.size() > 4 ? cells[4] : "";
            }
        }
        CHILD_CHECK(spinCpu >= 0.030 && spinCpu == best);
        CHILD_CHECK(spinState != "cold" && !spinOver.empty() && std::stod(spinOver) >= 0);
        std::fprintf(stderr, "  engine: %llu signals, %.1f ms sampled, @spin %.1f ms, over after %s s\n",
                     (unsigned long long)t.tierSamples, (double)t.tierSampledNs / 1e6, spinCpu * 1e3,
                     spinOver.c_str());
        // A second finishForExit changes nothing.
        const std::string before = readFile(prefix + ".hot.csv");
        p->finishForExit();
        CHILD_CHECK(readFile(prefix + ".hot.csv") == before);
        return 0;
    });
}

// With tiering off, nothing of it exists: no hot.csv (a stale one is removed), no handler, no
// thread, zero totals; the unit log says tier=off.
void testEngineOff() {
    inChild([] {
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        { std::ofstream(prefix + ".hot.csv") << "stale\n"; }
        for (TierPolicy requested : {TierPolicy::Off, TierPolicy::Default}) {
            { std::ofstream(prefix + ".hot.csv") << "stale\n"; }
            eco::jit::LoadOptions o = spinLoadOptions(requested);
            auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kSpinProgram, "spin"), o);
            if (!p) {
                std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
                return 1;
            }
            eco::jit::LazyEngine &e = *p->engine;
            CHILD_CHECK(p->tier == TierPolicy::Off && e.tierPolicy() == TierPolicy::Off);
            CHILD_CHECK(p->tierOff == (requested == TierPolicy::Off ? TierOff::Flag : TierOff::Default));
            CHILD_CHECK(e.tierOff() == p->tierOff);
            CHILD_CHECK(!e.hotSource() && !e.hotMonitor() && e.tierUnitsOver() == 0);
            CHILD_CHECK(!fileExists(prefix + ".hot.csv"));
            e.markMainStarted();
            std::atomic<int> rounds{0};
            CHILD_CHECK(runSpinUntil(*p, [&] { return ++rounds > 20; }) >= 0);
            p->finishForExit();
            CHILD_CHECK(!HotSampler::handlerInstalled());
            const eco::jit::LazyTotals t = p->lazyTotals();
            CHILD_CHECK(t.tierSamples == 0 && t.tierSampledNs == 0 && t.tierSamplesDropped == 0);
            CHILD_CHECK(!fileExists(prefix + ".hot.csv"));
            const std::string events = firstLine(readFile(prefix + ".events.csv"));
            CHILD_CHECK(events.find(" tier=off tier_hot_ms=10 tier_level=2 tier_threads=0 tier_eligible=") !=
                        std::string::npos);
        }
        return 0;
    });
}

// An engine destroyed while it samples, without finishForExit: the destructor deletes the timer
// and joins the monitor before the index is freed.
void testEngineDestroyWithoutFinish() {
    inChild([] {
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        static std::atomic<int> started{0}, ending{0};
        eco::jit::LoadOptions o = spinLoadOptions(TierPolicy::On);
        o.jitThreads = 2;
        o.compileThreadHooks.threadStarted = [] { ++started; };
        o.compileThreadHooks.threadEnding = [] { ++ending; };
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kSpinProgram, "spin"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        CHILD_CHECK(p->tier == TierPolicy::On);
        const uint32_t spin = unitOf(*p->engine, "spin");
        p->engine->markMainStarted();
        HotMonitor *monitor = p->engine->hotMonitor();
        CHILD_CHECK(monitor->running());
        CHILD_CHECK(runSpinUntil(*p, [&] { return monitor->overAt(spin) != 0; }) >= 0);
        // The monitor registered with the host like a compile thread: two of those, and it; and
        // the external-name check job (tiering 12, B4), which started and ended before main.
        CHILD_CHECK(started.load() == 4);
        p->engine.reset();
        CHILD_CHECK(ending.load() == 4);
        CHILD_CHECK(!fileExists(prefix + ".hot.csv"));   // the file is the exit report's
        // The timer is gone and the sampler's slot is free: another sampler starts.
        UnitCodeIndex index;
        everythingIsUnitZero(index);
        HotSampler next(index, quietConfig(1));
        std::string why;
        if (!next.start(why)) {
            std::fprintf(stderr, "the destroyed engine left its sampler running: %s\n", why.c_str());
            return 1;
        }
        // And nothing of the old run reaches it.
        volatile uint64_t sink = 1;
        const uint64_t cpu0 = threadCpuNs();
        while (threadCpuNs() - cpu0 < 30'000'000)
            for (int k = 0; k < 20000; ++k) sink = sink * 6364136223846793005ull + 1442695040888963407ull;
        std::vector<HotVerdict> over;
        next.poll(0, over);
        CHILD_CHECK(next.totals().samples == 0 && next.strays() == 0);
        next.stop();
        return 0;
    });
}

// A hot source that cannot start at main turns tiering off with the reason `timer` and its own
// words; the run goes on.
void testEngineSourceFailsAtMain() {
    inChild([] {
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o = spinLoadOptions(TierPolicy::On);
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kSpinProgram, "spin"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        CHILD_CHECK(p->tier == TierPolicy::On);
        // Somebody takes the signal between the load and main (as the signal storm test hook does).
        struct sigaction foreign;
        std::memset(&foreign, 0, sizeof foreign);
        foreign.sa_handler = &foreignHandler;
        sigemptyset(&foreign.sa_mask);
        CHILD_CHECK(sigaction(eco::jit::kTierSampleSignal, &foreign, nullptr) == 0);
        eco::jit::LazyEngine &e = *p->engine;
        e.markMainStarted();
        CHILD_CHECK(e.tierPolicy() == TierPolicy::Off && e.tierOff() == TierOff::Timer);
        CHILD_CHECK(e.tierOffDetail() == "signal 61 has another handler");
        CHILD_CHECK(!e.hotMonitor()->running());
        std::atomic<int> rounds{0};
        CHILD_CHECK(runSpinUntil(*p, [&] { return ++rounds > 20; }) >= 0);
        p->finishForExit();
        const eco::jit::LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierSamples == 0 && t.tierSampledNs == 0);
        CHILD_CHECK(!fileExists(prefix + ".hot.csv"));
        struct sigaction cur;
        CHILD_CHECK(sigaction(eco::jit::kTierSampleSignal, nullptr, &cur) == 0);
        CHILD_CHECK(cur.sa_handler == &foreignHandler);
        return 0;
    });
}

// The loader reads ECO_RUN_TIER and ECO_RUN_TIER_HOT_MS, and refuses a bad value before any work.
void testLoadEnvironment() {
    inChild([] {
        auto load = [](eco::jit::LoadOptions o, std::string &error) -> std::unique_ptr<eco::jit::LinkedProgram> {
            auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kSpinProgram, "spin"), o);
            if (!p) {
                error = llvm::toString(p.takeError());
                return nullptr;
            }
            return std::make_unique<eco::jit::LinkedProgram>(std::move(*p));
        };
        std::string error;
        // A bad ECO_RUN_TIER fails the load; a flag makes it irrelevant.
        eco::jit::LoadOptions o = spinLoadOptions(TierPolicy::Default);
        setenv("ECO_RUN_TIER", "maybe", 1);
        CHILD_CHECK(!load(o, error));
        CHILD_CHECK(error.find("ECO_RUN_TIER: expected off or on, got 'maybe'") != std::string::npos);
        o.tier = TierPolicy::Off;
        error.clear();
        {
            auto p = load(o, error);
            CHILD_CHECK(p && p->tierOff == TierOff::Flag);
        }
        // A bad ECO_RUN_TIER_HOT_MS fails it too, whatever the policy.
        setenv("ECO_RUN_TIER", "off", 1);
        setenv("ECO_RUN_TIER_HOT_MS", "soon", 1);
        o.tier = TierPolicy::Default;
        CHILD_CHECK(!load(o, error));
        CHILD_CHECK(error.find("ECO_RUN_TIER_HOT_MS: expected a whole number of milliseconds, got 'soon'") !=
                    std::string::npos);
        setenv("ECO_RUN_TIER_HOT_MS", "3600001", 1);
        CHILD_CHECK(!load(o, error));
        // Good values: the variable decides when no flag does, and theta follows.
        setenv("ECO_RUN_TIER_HOT_MS", "25", 1);
        error.clear();
        {
            auto p = load(o, error);
            CHILD_CHECK(p && p->tier == TierPolicy::Off && p->tierOff == TierOff::Environment);
            CHILD_CHECK(p->engine->tierHotNs() == 25'000'000);
        }
        setenv("ECO_RUN_TIER", "on", 1);
        {
            auto p = load(o, error);
            CHILD_CHECK(p && p->tier == TierPolicy::On && p->engine->tierHotNs() == 25'000'000);
        }
        // An eager run does not tier.
        o.eager = true;
        {
            auto p = load(o, error);
            CHILD_CHECK(p && p->tier == TierPolicy::Off && p->tierOff == TierOff::Eager);
            CHILD_CHECK(!p->engine->hotMonitor());
        }
        // A caller's theta wins over the variable.
        o.eager = false;
        o.tierHotNs = 7'000'000;
        {
            auto p = load(o, error);
            CHILD_CHECK(p && p->engine->tierHotNs() == 7'000'000);
        }
        return 0;
    });
}

#endif // Linux x86-64

void testLoadFlags() {
    eco::jit::LoadOptions o;
    std::string error;
    TEST_ASSERT(o.tier == TierPolicy::Default);
    TEST_ASSERT(eco::jit::applyLoadFlags("--tier=on", o, error) && o.tier == TierPolicy::On);
    TEST_ASSERT(eco::jit::applyLoadFlags("-O1 --tier=off --eager", o, error));
    TEST_ASSERT(o.tier == TierPolicy::Off && o.optLevel == 1 && o.eager);
    TEST_ASSERT(eco::jit::applyLoadFlags("--tier=off --tier=on", o, error) && o.tier == TierPolicy::On);
    TEST_ASSERT(!eco::jit::applyLoadFlags("--tier=maybe", o, error));
    TEST_ASSERT(error == "--tier expects off or on");
    TEST_ASSERT(o.tier == TierPolicy::On);
    TEST_ASSERT(!eco::jit::applyLoadFlags("--tier", o, error));
    TEST_ASSERT(error.find("unknown flag '--tier'") != std::string::npos);
    TEST_ASSERT(error.find("--speculate=off|plan|refs, --tier=off|on)") != std::string::npos);
}

} // namespace

void registerJitTieringTests(Testing::TestSuite &suite) {
    suite.add(Testing::TestCase("JitTiering/PolicyNames", testPolicyNames));
    suite.add(Testing::TestCase("JitTiering/ResolvePolicy", testResolvePolicy));
    suite.add(Testing::TestCase("JitTiering/HotMs", testHotMs));
    suite.add(Testing::TestCase("JitTiering/Ring", testRing));
    suite.add(Testing::TestCase("JitTiering/Index", testIndex));
    suite.add(Testing::TestCase("JitTiering/MonitorVerdicts", testMonitorVerdicts));
    suite.add(Testing::TestCase("JitTiering/MonitorThread", testMonitorThread));
    suite.add(Testing::TestCase("JitTiering/LoadFlags", testLoadFlags));
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitTiering/SamplerWeighsCpu", testSamplerWeighsCpu));
    suite.add(Testing::TestCase("JitTiering/SamplerSkipsBlockedThread", testSamplerSkipsBlockedThread));
    suite.add(Testing::TestCase("JitTiering/SamplerWeights", testSamplerWeights));
    suite.add(Testing::TestCase("JitTiering/SamplerThetaZero", testSamplerThetaZero));
    suite.add(Testing::TestCase("JitTiering/SamplerStrays", testSamplerStrays));
    suite.add(Testing::TestCase("JitTiering/SamplerForeignHandler", testSamplerForeignHandler));
    suite.add(Testing::TestCase("JitTiering/EngineHotCsv", testEngineHotCsv));
    suite.add(Testing::TestCase("JitTiering/EngineOff", testEngineOff));
    suite.add(Testing::TestCase("JitTiering/EngineDestroyWithoutFinish", testEngineDestroyWithoutFinish));
    suite.add(Testing::TestCase("JitTiering/EngineSourceFailsAtMain", testEngineSourceFailsAtMain));
    suite.add(Testing::TestCase("JitTiering/LoadEnvironment", testLoadEnvironment));
#endif
}
