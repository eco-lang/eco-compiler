// Tiering starts a program at a low optimisation level and lowers its busy parts again at a higher one. If its switch
// resolved wrongly, or its detector charged time to the wrong part, programs would normally still give the right
// answers and only run at the wrong speed. These tests look at the switch and at the detector that samples.
//
// The parts are units, the pieces that the JIT compiles separately. `EcoHotSampler.h` describes the detector: a timer
// on the CPU time of the program's thread sends it a signal, the handler puts a sample in a ring, and a monitor thread
// takes the samples out, looks up their units in an address index, and reports a unit as hot, or over, when its sampled
// CPU time reaches the threshold, theta. The default detector counts calls and loop iterations instead, so the cases
// that load a program and tier choose the sampler by name.
//
// The fixtures are scripted answers to the questions the switch asks (`scriptedProbes`), a hot source that reports what
// the test queues (`ScriptedSource`), signals forged by calling the handler directly (`forgeSample`), and a program
// that runs until it is told to stop (`kSpinProgram`).
//
// A sample stands for one timer period and for each further period that passed before it was delivered, so the number
// of signals from a real timer says little. The cases with a real timer therefore look at sampled CPU time, which is
// the sum of the samples' weights times the period. The cases that wait for samples give up after 60 s, so that a build
// that takes none fails instead of hanging. Two cases compare sampled CPU time with the thread's own CPU clock:
// `SamplerWeighsCpu` and `SamplerSkipsBlockedThread`.
//
// The cases of the sampler and the engine exist only on Linux x86-64. Each runs in a forked child, because the sample
// handler stays installed for the life of a process, and because some of them change the environment. The unit
// logs of the engine cases stay behind in directories named `/tmp/eco-jit-tiering-XXXXXX`.
//
// What the cases establish, by the name they are registered under after `JitTiering/`:
// - `PolicyNames`, `HotMs` and `LoadFlags`: which texts the parsers of the switch, of theta and of the load flags take
//   and refuse, and the names of the policies and of the reasons for tiering being off.
// - `ResolvePolicy`: what decides whether a run tiers, in most cases the reason given when it does not, and which
//   questions each detector asks, except whether the sampling one asks about a tracer.
// - `Ring` and `Index`: the order, the limits and the counts of refusals of `SampleRing` and `UnitCodeIndex`, on
//   one thread.
// - `MonitorVerdicts` and `MonitorThread`: that a unit is told once, the text of `hot.csv`, and the start, the stop and
//   the signal mask of the monitor's thread.
// - `SamplerWeighsCpu` and `SamplerSkipsBlockedThread`: that sampled time follows the thread's own CPU time.
// - `SamplerWeights` and `SamplerThetaZero`: on forged signals, the arithmetic of weights and theta.
// - `SamplerStrays` and `SamplerForeignHandler`: which signals and ring entries are refused, and what a start does if
//   the signal already has a handler or is ignored.
// - `EngineHotCsv`, `EngineOff`, `EngineDestroyWithoutFinish` and `EngineSourceFailsAtMain`: an engine with tiering on,
//   off, destroyed early, and unable to start its sampler.
// - `LoadEnvironment`: the variables `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS`.
//
// Among what is not tested: a ring or an index used by two threads at once, beyond what an engine's run does with them,
// a ring that fills up while a program is sampled, `HotMonitor::Config::afterPoll`, a timer that the system refuses, an
// engine with a detector that counts, and the command line of `eco-run`.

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
/// The clock of the bounds on waiting. It never goes back.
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
// The switch
// ---------------------------------------------------------------------------------------------

/// Checks the texts that `parseTierPolicy` takes and six that it refuses, and the name of every `TierPolicy` and
/// `TierOff`. A refusal must leave the output alone. Also checks that `kDefaultTierPolicy` is `Off`.
void testPolicyNames() {
    TierPolicy p = TierPolicy::Default;
    TEST_ASSERT(eco::jit::parseTierPolicy("on", p) && p == TierPolicy::On);
    TEST_ASSERT(eco::jit::parseTierPolicy("off", p) && p == TierPolicy::Off);
    p = TierPolicy::On;
    for (const char *bad : {"yes", "", "ON", "1", "default", "on "})
        TEST_ASSERT(!eco::jit::parseTierPolicy(bad, p));
    TEST_ASSERT(p == TierPolicy::On);
    TEST_ASSERT(std::string(eco::jit::tierPolicyName(TierPolicy::Default)) == "default");
    TEST_ASSERT(std::string(eco::jit::tierPolicyName(TierPolicy::Off)) == "off");
    TEST_ASSERT(std::string(eco::jit::tierPolicyName(TierPolicy::On)) == "on");
    TEST_ASSERT(eco::jit::kDefaultTierPolicy == TierPolicy::Off);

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

/// How often each question of `scriptedProbes` has been asked since its last call.
int gReserveCalls = 0, gTimerCalls = 0, gTracerCalls = 0;
/// Whether the sample signal can be reserved, and whether a sample timer can be made, as `scriptedProbes` answers.
bool gReserveAnswer = true, gTimerAnswer = true;
/// The process id of the tracer that `scriptedProbes` answers with, or 0 for none.
long gTracerAnswer = 0;

/// Returns probes that count each question in `gReserveCalls`, `gTimerCalls` and `gTracerCalls` and answer it from
/// `gReserveAnswer`, `gTimerAnswer` and `gTracerAnswer`.
///
/// `environment` stands for the value of `ECO_RUN_TIER`, or is null for a variable that is not set. It is not copied.
/// The platform is given as supported. The call sets the counts to 0 and the answers to those that allow tiering, so a
/// test changes an answer after it.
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

/// Checks `resolveTierPolicyWith` on scripted probes: the result, and in most cases the reason, the error text or which
/// questions were asked. The reason given for a bad `ECO_RUN_TIER` is not checked.
///
/// The host's choice comes before `ECO_RUN_TIER`, and without either tiering is off. When it is asked for, each
/// condition that rules it out is tried and must give the right reason, apart from `CoreSync`, which does not come from
/// here. Where several conditions hold at once, only these orders are checked: the platform before eager, eager before
/// the level, and the level before one thread and the census.
///
/// The questions that `tierProbesFor` leaves to each detector are checked too, except whether `Sample` asks about a
/// tracer.
void testResolvePolicy() {
    using eco::jit::resolveTierPolicyWith;
    std::string error;
    TierOff why = TierOff::None;

    // Neither the host nor the environment decides.
    TierProbes p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::Default, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Default && error.empty());
    TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);

    // The host decides, against the environment.
    p = scriptedProbes("on");
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::Off, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Flag && error.empty());
    TEST_ASSERT(gReserveCalls + gTimerCalls + gTracerCalls == 0);
    p = scriptedProbes("off");
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::On);
    TEST_ASSERT(why == TierOff::None && error.empty());

    // The environment decides.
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
    // The host's choice makes a bad variable irrelevant.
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
    TEST_ASSERT(why == TierOff::Platform);   // and not `Eager`, which holds too
    p = scriptedProbes(nullptr);
    gReserveAnswer = false;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Timer);
    p = scriptedProbes(nullptr);
    gTimerAnswer = false;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Timer);
    // Three more conditions that need no question to be asked: a base level that is not below the tier-up level, one
    // compile thread, and the call census.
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
    TEST_ASSERT(why == TierOff::Level);   // and not `OneThread` or `Census`, which hold too
    p = scriptedProbes(nullptr);
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, false, 2, 1, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Eager);
    // A process that traces this one, such as a debugger.
    p = scriptedProbes(nullptr);
    gTracerAnswer = 1;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Debugger);
    p = scriptedProbes(nullptr);
    gTracerAnswer = 0;
    TEST_ASSERT(resolveTierPolicyWith(TierPolicy::On, true, 0, 8, p, error, why) == TierPolicy::On);
    TEST_ASSERT(why == TierOff::None && error.empty());
    // A detector that only counts, as the default one does, asks none of the three questions. A signal or timer that
    // cannot be had, or a tracer, does not turn tiering off then. The level and the census still do.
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
    // The sampling detector asks about the timer. One that samples and counts does not, because it can go on counting
    // if its sampler cannot start. It does ask about the signal and the tracer.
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

/// Checks three texts that `parseTierHotMs` takes, the limit of one hour among them, and nine that it refuses, and that
/// a refusal leaves the output alone. Also checks that `resolveTierHotNs` returns the value a caller gives it. The test
/// does not set the variable `ECO_RUN_TIER_HOT_MS`.
void testHotMs() {
    uint64_t ms = 7;
    TEST_ASSERT(eco::jit::parseTierHotMs("0", ms) && ms == 0);
    TEST_ASSERT(eco::jit::parseTierHotMs("10", ms) && ms == 10);
    TEST_ASSERT(eco::jit::parseTierHotMs("3600000", ms) && ms == 3600000);
    for (const char *bad : {"", "x", "-1", "1.5", "3600001", "1000000000", " 5", "5 ", "+5"})
        TEST_ASSERT(!eco::jit::parseTierHotMs(bad, ms));
    TEST_ASSERT(ms == 3600000);
    std::string error;
    TEST_ASSERT(eco::jit::resolveTierHotNs(uint64_t(123), error) == 123 && error.empty());
}

/// Checks `cond` inside a function that returns an `int`, such as a scenario for `inChild`. If it is false, writes
/// the condition and the line to stderr and makes the enclosing function return 1.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// ---------------------------------------------------------------------------------------------
// The ring and the index
// ---------------------------------------------------------------------------------------------

/// Checks a `SampleRing` of eight entries on one thread: that entries come out whole and in order while the ring
/// wraps around many times, that a full ring keeps its entries and counts the new ones it drops, and that it takes
/// entries again after `pop` and after `clear`.
void testRing() {
    SampleRing ring(8);
    TEST_ASSERT(ring.capacity() == 8);
    SampleRing::Entry out[16];
    TEST_ASSERT(ring.pop(out, 16) == 0);
    // `max` is sometimes less than what is in the ring and sometimes more.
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
    for (uint64_t k = 0; k < 8; ++k) TEST_ASSERT(ring.push({100 + k, 1, 1}));
    TEST_ASSERT(!ring.push({200, 1, 1}));
    TEST_ASSERT(!ring.push({201, 1, 1}));
    TEST_ASSERT(ring.dropped() == 2);
    TEST_ASSERT(ring.pop(out, 16) == 8);
    for (uint64_t k = 0; k < 8; ++k) TEST_ASSERT(out[k].pc == 100 + k);
    TEST_ASSERT(ring.push({300, 1, 1}));
    TEST_ASSERT(ring.push({301, 1, 1}));
    ring.clear();
    TEST_ASSERT(ring.pop(out, 16) == 0);
    TEST_ASSERT(ring.push({302, 1, 1}));
    TEST_ASSERT(ring.pop(out, 16) == 1 && out[0].pc == 302);
}

/// Checks which unit and tier a `UnitCodeIndex` gives for addresses at the edges of its ranges, inside them and between
/// them.
///
/// Also checks that an empty range is ignored, that a range overlapping an accepted one is refused and counted, that a
/// full index drops and counts further records, and that an index can hold more records than one chunk and be read
/// before all of them are added.
void testIndex() {
    UnitCodeIndex index;
    TEST_ASSERT(index.find(0x1000).unit == kHostUnit);   // an empty index
    index.add(0x5000, 0x5100, kEngineUnit, 0);            // stands for the stubs
    index.add(0x10000, 0x10040, 3, 0);                    // ends inside a 4 KiB page
    index.add(0x10040, 0x12000, 4, 0);                    // begins where the last ended
    index.add(0x20000, 0x21000, 3, 1);                    // unit 3 again, at tier 1
    index.add(0x30000, 0x30000, 9, 0);                    // empty
    TEST_ASSERT(index.size() == 4);

    auto is = [&](uint64_t pc, uint32_t unit, int tier) {
        const UnitCodeIndex::Hit h = index.find(pc);
        return h.unit == unit && h.tier == tier;
    };
    TEST_ASSERT(is(0, kHostUnit, 0));
    TEST_ASSERT(is(0x4fff, kHostUnit, 0));                // below every range
    TEST_ASSERT(is(0x5000, kEngineUnit, 0));
    TEST_ASSERT(is(0x50ff, kEngineUnit, 0));
    TEST_ASSERT(is(0x5100, kHostUnit, 0));                // the end is exclusive
    TEST_ASSERT(is(0xffff, kHostUnit, 0));                // between two ranges
    TEST_ASSERT(is(0x10000, 3, 0));
    TEST_ASSERT(is(0x1003f, 3, 0));
    TEST_ASSERT(is(0x10040, 4, 0));                       // where two ranges meet
    TEST_ASSERT(is(0x11fff, 4, 0));
    TEST_ASSERT(is(0x12000, kHostUnit, 0));
    TEST_ASSERT(is(0x20000, 3, 1));
    TEST_ASSERT(is(0x20fff, 3, 1));
    TEST_ASSERT(is(0x21000, kHostUnit, 0));               // above every range
    TEST_ASSERT(is(UINT64_MAX, kHostUnit, 0));
    TEST_ASSERT(index.overlaps() == 0 && index.full() == 0);

    // A range is refused only when `find` takes it in, so the count is read after a `find`.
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

    UnitCodeIndex small(3);
    small.add(0x1000, 0x2000, 0, 0);
    small.add(0x2000, 0x3000, 1, 0);
    small.add(0x3000, 0x4000, 2, 0);
    small.add(0x4000, 0x5000, 3, 0);
    small.add(0x5000, 0x6000, 4, 0);
    TEST_ASSERT(small.size() == 3 && small.full() == 2);
    TEST_ASSERT(small.find(0x3800).unit == 2);
    TEST_ASSERT(small.find(0x4800).unit == kHostUnit);

    // Three chunks of records. The first half is read before the second is added.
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
// The monitor on a scripted source, and the text of `hot.csv`
// ---------------------------------------------------------------------------------------------

/// A hot source that reports the verdicts a test queues, and records how a monitor drives it.
///
/// It measures nothing: `score` is always 0, and `describe` gives fixed text. The test may read the members that are
/// not atomic only under `mutex`, or while no monitor thread runs.
struct ScriptedSource : HotSource {
    std::mutex mutex;
    std::vector<HotVerdict> queued;      ///< What the next `poll` reports, and then forgets.
    std::vector<std::string> calls;      ///< "start", "stop" and "poll", in order. Polls in a row are one entry.
    std::atomic<int> polls{0};
    std::atomic<int> pollsAfterStop{0};
    std::atomic<bool> stopped{false};
    bool startAnswer = true;             ///< What `start` returns.
    std::thread::id startThread, pollThread;   ///< The threads of the latest `start` and `poll`.
    /// Whether the thread of the latest `poll` blocks SIGUSR1, the sample signal, SIGSEGV and SIGABRT. Until a `poll`
    /// sets them, they hold the opposite of what `testMonitorThread` expects. On Windows they are not set.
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

/// Calls `done` about once a millisecond until it returns true. Returns false if that takes more than 60 s.
bool waitFor(const std::function<bool()> &done) {
    const auto bound = Clock::now() + 60s;
    while (!done()) {
        if (Clock::now() > bound) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

/// Checks what a `HotMonitor` without its thread does with verdicts, and the text of `hot.csv`.
///
/// Each unit is told to the listener once, with the score of its first verdict, and keeps the time of that poll. A
/// verdict on a number that is not a unit's is ignored. `formatHotCsv` is compared with a whole expected text, once
/// with rows and once for an empty log.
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
    // Unit 2 was told before, and 8 and `kHostUnit` are not numbers of units.
    source.queued = {{2, 99}, {6, 13}, {8, 1}, {kHostUnit, 1}};
    monitor.pollNow(3000);
    TEST_ASSERT(told.size() == 3 && told[2] == std::make_pair(6u, uint64_t(13)));
    TEST_ASSERT(monitor.overAt(2) == 2000 && monitor.overAt(6) == 3000);
    TEST_ASSERT(monitor.unitsOver() == 3);
    TEST_ASSERT(monitor.overAt(8) == 0 && monitor.overAt(kHostUnit) == 0);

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

/// Checks a `HotMonitor` with its thread.
///
/// If the source refuses to start, `start` fails with the source's reason and the source is never polled. Otherwise the
/// source starts on the calling thread, and is polled on another one, where the listener is told as well. `stop` stops
/// the source before a last poll, and a second `stop` polls no more. The hooks for the thread's start and end are each
/// called once.
///
/// Except on Windows, it also checks that the monitor's thread blocks SIGUSR1 and the sample signal but not SIGSEGV or
/// SIGABRT, and that the calling thread does not block SIGUSR1 afterwards.
void testMonitorThread() {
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
        TEST_ASSERT(waitFor([&] { return source.polls.load() >= 3; }));
        {
            std::lock_guard<std::mutex> lock(source.mutex);
            source.queued = {{1, 5}};
        }
        TEST_ASSERT(waitFor([&] { return told.load() == 1; }));
        TEST_ASSERT(monitor.overAt(1) != 0 && monitor.unitsOver() == 1);
        monitor.stop();
        TEST_ASSERT(!monitor.running());
        TEST_ASSERT(source.pollsAfterStop.load() >= 1);
        const int polls = source.polls.load();
        monitor.stop();
        TEST_ASSERT(source.polls.load() == polls);
    }
    TEST_ASSERT(started == 1 && ending == 1);
    TEST_ASSERT(source.calls.size() >= 4);
    TEST_ASSERT(source.calls[0] == "start" && source.calls[1] == "poll" && source.calls[2] == "stop");
    TEST_ASSERT(source.calls[3] == "poll");
    TEST_ASSERT(source.startThread == std::this_thread::get_id());
    TEST_ASSERT(source.pollThread != std::this_thread::get_id() && source.pollThread == toldOn);
#if !defined(_WIN32)
    TEST_ASSERT(source.pollBlocksUsr1 && source.pollBlocksSample);
    TEST_ASSERT(!source.pollBlocksSegv && !source.pollBlocksAbrt);
    // `start` blocks signals on the calling thread while it creates the other one.
    sigset_t mask;
    pthread_sigmask(SIG_SETMASK, nullptr, &mask);
    TEST_ASSERT(sigismember(&mask, SIGUSR1) == 0);
#endif
}

#if defined(__linux__) && defined(__x86_64__)   // the sampler runs here only

// ---------------------------------------------------------------------------------------------
// The sampler
// ---------------------------------------------------------------------------------------------

/// How long `testSamplerWeighsCpu` and the watcher thread of `runSpinUntil` wait before they give up, which makes the
/// case fail.
constexpr auto kWaitBound = 60s;

/// Runs `scenario` in a forked child, where it may leave signal handlers and environment variables changed.
///
/// The test fails, with the child's stderr in the message, unless `scenario` returns 0. If it does, what the child
/// wrote to stderr is printed.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
    if (!r.stderrText.empty()) std::cout << r.stderrText;
}

/// Returns the CPU time that the calling thread has used, in nanoseconds.
uint64_t threadCpuNs() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/// Adds a range to `index`, which should be empty, that gives every address except 0 and `UINT64_MAX` to unit 0.
void everythingIsUnitZero(UnitCodeIndex &index) { index.add(1, UINT64_MAX, 0, 0); }

/// Returns the settings of a sampler for `units` units whose timer has a period of one hour of CPU time. It is not
/// expected to expire in a test, so the only samples are forged ones.
HotSampler::Config quietConfig(uint32_t units) {
    HotSampler::Config c;
    c.units = units;
    c.periodNs = 3600ull * 1000000000ull;
    return c;
}

/// Calls the sampler's handler on this thread, with the arguments of a signal from the timer of `generation` that
/// interrupted the instruction at `pc`. `overrun` is the timer's overrun count.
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

/// Checks that a real timer samples a busy thread for the CPU time it uses.
///
/// The thread computes until 300 ms of it have been sampled. The sampled time must be within 15 % of the thread's
/// own CPU clock, all of it in unit 0, with no sample dropped or stray. The unit must be reported once, with a score of
/// at least theta.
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
        CHILD_CHECK(t.samples >= 1 && sampler.unitSamples(0) == t.samples);
        CHILD_CHECK(sampler.weight() >= t.samples);
        CHILD_CHECK(t.sampledNs == sampled && sampled == sampler.weight() * c.periodNs);
        CHILD_CHECK(t.dropped == 0 && sampler.strays() == 0);
        // A count of signals would be too low by a factor of the mean weight.
        const double ratio = (double)sampled / (double)cpu;
        if (ratio < 0.85 || ratio > 1.15) {
            std::fprintf(stderr, "sampled CPU is %.3f of the thread's CPU time\n", ratio);
            return 1;
        }
        CHILD_CHECK(over.size() == 1 && over[0].unit == 0 && over[0].score >= c.hotNs);
        return 0;
    });
}

/// Checks that a thread is not sampled for time in which it is blocked.
///
/// The sampled thread waits while another uses 100 ms of CPU. It may be sampled for at most the CPU time it used
/// itself, plus one period, and it must have used less than 50 ms.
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
        // At least 100 ms pass on the wall clock and on the process's CPU clock, so a timer on either would have
        // sampled the sleeper.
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
        if (sampledNs > cpuNs + c.periodNs) {
            std::fprintf(stderr, "a blocked thread was sampled for %llu ns; it used %llu ns of CPU\n",
                         (unsigned long long)sampledNs, (unsigned long long)cpuNs);
            return 1;
        }
        CHILD_CHECK(cpuNs < 50'000'000);   // else the limit above would show little
        return 0;
    });
}

/// Checks, on forged signals, that a sample weighs 1 plus its overrun count, and that a unit is reported once, when its
/// sampled CPU time reaches theta, however many signals that takes.
///
/// Also checks that both tiers' code counts for a unit, that time in the engine's and in host code counts for none,
/// that a negative overrun count is taken as 0, and the pairs, columns and rows that `describe` gives for `hot.csv`,
/// apart from unit 0's `cpu_s`. The pairs are looked up by key, and the places of three of them are checked.
void testSamplerWeights() {
    inChild([] {
        UnitCodeIndex index;
        index.add(0x5000, 0x6000, kEngineUnit, 0);
        index.add(0x10000, 0x11000, 0, 0);
        index.add(0x20000, 0x21000, 1, 0);
        index.add(0x30000, 0x31000, 1, 1);
        HotSampler::Config c = quietConfig(3);
        c.hotNs = 10ull * c.periodNs;
        HotSampler sampler(index, c);
        std::string why;
        if (!sampler.start(why)) {
            std::fprintf(stderr, "start: %s\n", why.c_str());
            return 1;
        }
        const uint32_t g = sampler.generation();
        std::vector<HotVerdict> over;
        // Each of these signals stands for four periods, so unit 0 passes the ten of theta at the third.
        forgeSample(g, 3, 0x10010);
        forgeSample(g, 3, 0x10020);
        sampler.poll(0, over);
        CHILD_CHECK(over.empty() && sampler.unitCpuNs(0) == 8 * c.periodNs);
        forgeSample(g, 3, 0x10030);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 1 && over[0].unit == 0 && over[0].score == 12 * c.periodNs);
        // Unit 1 gets three times as many signals as unit 0, and yet only nine periods.
        for (int k = 0; k < 9; ++k) forgeSample(g, 0, k % 2 ? 0x20040 : 0x30040);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 1 && sampler.unitCpuNs(1) == 9 * c.periodNs);
        CHILD_CHECK(sampler.unitSamples(1) == 9 && sampler.unitSamples(0) == 3);
        forgeSample(g, 0, 0x20040);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 2 && over[1].unit == 1 && over[1].score == 10 * c.periodNs);
        forgeSample(g, 100, 0x10010);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 2);
        // One signal in the engine's code and two in host code.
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
        // Five of unit 1's ten signals were in its tier-1 code.
        CHILD_CHECK(log.pairs[10].first == "tier1_s" && pair("tier1_s") == "18000.000000");
        CHILD_CHECK(log.columns.size() == 2 && log.columns[0] == "samples" && log.columns[1] == "cpu_s");
        CHILD_CHECK(log.rows.size() == 2);   // unit 2 has no sample and no row
        CHILD_CHECK(log.rows[0].unit == 0 && log.rows[0].cells[0] == "4");
        CHILD_CHECK(log.rows[1].unit == 1 && log.rows[1].cells[0] == "10" &&
                    log.rows[1].cells[1] == "36000.000000");
        return 0;
    });
}

/// Checks that with a theta of 0 a unit is reported at its first sample, and that a unit without a sample is not
/// reported.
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
        CHILD_CHECK(over.empty());
        forgeSample(sampler.generation(), 0, 0x20000);
        sampler.poll(0, over);
        CHILD_CHECK(over.size() == 1 && over[0].unit == 1);
        return 0;
    });
}

/// Checks which signals and ring entries a sampler refuses and counts as strays, and that two samplers do not mix.
///
/// Strays are a signal sent by `kill` or `sigqueue`, a timer's signal on a thread other than the sampled one, a signal
/// from the timer of an earlier sampler, and an entry of an earlier generation in the ring. A second sampler cannot
/// start while the first runs. When it does start, it gets a new generation, and what the first left in the ring is
/// gone without being counted.
///
/// After the last `stop` the handler must still be installed, and a signal must not end the process.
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
        // The second carries the right generation, but neither is from a timer. The process has one thread, so each
        // signal is handled before the call that sends it returns.
        CHILD_CHECK(kill(getpid(), eco::jit::kTierSampleSignal) == 0);
        sigval v;
        v.sival_int = (int)first.generation();
        CHILD_CHECK(sigqueue(getpid(), eco::jit::kTierSampleSignal, v) == 0);
        first.poll(0, over);
        CHILD_CHECK(first.strays() == 2 && first.totals().samples == 0);
        std::thread other([&] { forgeSample(first.generation(), 0, 0x1234); });
        other.join();
        first.poll(0, over);
        CHILD_CHECK(first.strays() == 3 && first.totals().samples == 0);
        // The same signal on the sampled thread is a sample.
        forgeSample(first.generation(), 0, 0x1234);
        first.poll(0, over);
        CHILD_CHECK(first.strays() == 3 && first.totals().samples == 1);
        HotSampler second(index, quietConfig(1));
        CHILD_CHECK(!second.start(why) && why.find("another sampler") != std::string::npos);
        // This sample stays in the ring, because `first` is not polled again.
        forgeSample(first.generation(), 0, 0x1234);
        first.stop();
        first.stop();   // does nothing
        CHILD_CHECK(!first.running());
        if (!second.start(why)) {
            std::fprintf(stderr, "second start: %s\n", why.c_str());
            return 1;
        }
        CHILD_CHECK(second.generation() == first.generation() + 1);
        second.poll(0, over);
        CHILD_CHECK(second.totals().samples == 0 && second.strays() == 0);   // the ring was emptied
        // A signal of the first sampler's timer that arrives late.
        forgeSample(first.generation(), 0, 0x1234);
        second.poll(0, over);
        CHILD_CHECK(second.strays() == 1 && second.totals().samples == 0);
        // An entry of the earlier generation that got into the ring in spite of the clearing.
        CHILD_CHECK(HotSampler::ring().push({0x1234, 1, first.generation()}));
        CHILD_CHECK(HotSampler::ring().push({0x1234, 2, second.generation()}));
        second.poll(0, over);
        CHILD_CHECK(second.strays() == 2 && second.totals().samples == 1 && second.weight() == 2);
        CHILD_CHECK(over.empty() || over[0].unit == 0);
        CHILD_CHECK(first.totals().samples == 1);
        second.stop();
        // The signal's default action would end the process.
        CHILD_CHECK(HotSampler::handlerInstalled());
        CHILD_CHECK(kill(getpid(), eco::jit::kTierSampleSignal) == 0);
        return 0;
    });
}

/// Does nothing. It is a signal handler that is not the sampler's.
void foreignHandler(int) {}

/// Checks that a sampler does not start when the signal has another handler, that it says so in `why` and leaves that
/// handler in place, and that polling it then is harmless.
///
/// An ignored signal does not count as having a handler: the sampler starts and installs its own, with the flags
/// `SA_SIGINFO`, `SA_RESTART` and `SA_ONSTACK`. At the end `probeSampleTimer` must find that a timer can be made.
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
        sampler.poll(0, over);
        CHILD_CHECK(sampler.totals().samples == 0 && sampler.strays() == 0);
        // A program image can start this way, because one started by `replaceProcess` inherits the signal ignored.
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
// The engine and the loader's flags
// ---------------------------------------------------------------------------------------------

/// An MLIR program whose `main` calls `@spin` until `@stop` is no longer 0, and returns the number of calls.
///
/// `@spin` runs a loop of 200000 passes, so nearly all the time goes into its unit. With `ECO_JIT_UNIT_MAX_OPS=0`,
/// which `spinLoadOptions` sets, that is another unit than `main`'s.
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

/// Creates a new directory for a unit log and returns the log's prefix in it, or an empty string if that fails. Nothing
/// removes the directory.
std::string unitLogPrefix() {
    std::string dir = "/tmp/eco-jit-tiering-XXXXXX";
    if (!mkdtemp(dir.data())) return {};
    return dir + "/log";
}

/// Returns the contents of the file at `path`, or an empty string if it cannot be read.
std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Returns whether there is a file at `path`.
bool fileExists(const std::string &path) { return access(path.c_str(), F_OK) == 0; }

/// Returns `text` up to its first line break, or all of it if it has none.
std::string firstLine(const std::string &text) { return text.substr(0, text.find('\n')); }

/// Returns the parts of `text` between the separators `sep`. An empty part at the end is left out, so "a," gives one
/// part.
std::vector<std::string> splitOn(const std::string &text, char sep) {
    std::vector<std::string> parts;
    std::stringstream ss(text);
    std::string part;
    while (std::getline(ss, part, sep)) parts.push_back(part);
    return parts;
}

/// Returns the value of `key` in `line`, which holds pairs such as ` key=value` with a space before each, or
/// "<missing>".
std::string pairOf(const std::string &line, const std::string &key) {
    const size_t at = line.find(" " + key + "=");
    if (at == std::string::npos) return "<missing>";
    const size_t from = at + key.size() + 2;
    return line.substr(from, line.find(' ', from) - from);
}

/// Returns the options for loading `kSpinProgram` at level 0 with the policy `tier`, the sampling detector and no
/// speculative lowering.
///
/// It also changes the environment: `ECO_JIT_UNIT_MAX_OPS` becomes 0, which gives `@spin` a unit of its own, and
/// `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS` are removed. So it is to be called in a child, before a test sets
/// either of those two.
eco::jit::LoadOptions spinLoadOptions(TierPolicy tier) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    unsetenv("ECO_RUN_TIER");
    unsetenv("ECO_RUN_TIER_HOT_MS");
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitTiering: ";
    o.tier = tier;
    // The default detector only counts.
    o.tierDetect = eco::jit::TierDetect::Sample;
    return o;
}

/// Returns the number of the unit that holds the function `name`, which must be in the plan of `e`.
uint32_t unitOf(const eco::jit::LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

/// Runs the `main` of `p`, which must be `kSpinProgram`, on this thread until `enough` returns true, and then lets it
/// return.
///
/// `enough` is called about once a millisecond on another thread. Returns the value of `main`, or -1 if `kWaitBound`
/// passed first or `@stop` was not found. `@stop` stays set, so a second run of the same program would end at once.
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

/// Checks a run with tiering on, from the load to its unit log.
///
/// The load reserves the sample signal, but installs no handler and starts no monitor before `markMainStarted`. The run
/// goes on until the unit of `@spin` was found hot and has 30 ms of sampled CPU time.
///
/// `finishForExit` stops the monitor and writes `hot.csv`, and a second call leaves that file as it is. In the file,
/// the number and the weight of the samples must agree with the engine's totals, the rows must be in unit order, and a
/// unit must have a time in `over_s` exactly if its CPU time reached theta. The unit of `@spin` must have the most. The
/// first line of `events.csv` must hold the tiering keys.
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
        CHILD_CHECK(eco_signal_reserved(eco::jit::kTierSampleSignal) == 1);
        CHILD_CHECK(!HotSampler::handlerInstalled() && !e.hotMonitor()->running());
        CHILD_CHECK(p->lazyTotals().tierSamples == 0);
        const uint32_t spin = unitOf(e, "spin"), main = unitOf(e, "eco_main");
        CHILD_CHECK(spin != main);
        e.markMainStarted();
        CHILD_CHECK(HotSampler::handlerInstalled() && e.hotMonitor()->running());
        CHILD_CHECK(e.tierPolicy() == TierPolicy::On && e.tierOffDetail().empty());
        // 30 ms is three times theta.
        const int64_t calls = runSpinUntil(*p, [&] {
            return e.hotMonitor()->overAt(spin) != 0 && e.hotSource()->score(spin) >= 30'000'000;
        });
        if (calls < 0) {
            std::fprintf(stderr, "@spin's unit was not found hot within the bound (%llu ns sampled)\n",
                         (unsigned long long)e.hotSource()->score(spin));
            return 1;
        }
        CHILD_CHECK(calls >= 1);
        CHILD_CHECK(!fileExists(prefix + ".hot.csv"));
        p->finishForExit();
        CHILD_CHECK(!e.hotMonitor()->running());
        CHILD_CHECK(HotSampler::handlerInstalled());
        const eco::jit::LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierSamples > 0 && t.tierSampledNs >= 30'000'000 && t.tierSamplesDropped == 0);
        CHILD_CHECK(e.tierUnitsOver() >= 1);
        CHILD_CHECK(hooks.load() >= 2);   // the caller's hook is called beside the engine's own

        const std::string events = firstLine(readFile(prefix + ".events.csv"));
        CHILD_CHECK(pairOf(events, "tier") == "on" && pairOf(events, "tier_hot_ms") == "10");
        CHILD_CHECK(events.find(" spec_threads=") < events.find(" tier=on tier_hot_ms=10 tier_level=2"));
        CHILD_CHECK(pairOf(events, "tier_level") == "2");
        CHILD_CHECK(pairOf(events, "tier_threads") == std::to_string(e.tierThreads()));
        CHILD_CHECK(pairOf(events, "tier_eligible") == std::to_string(e.tierEligibleUnits()));
        CHILD_CHECK(events.find(" tier_level=") < events.find(" tier_threads=") &&
                    events.find(" tier_threads=") < events.find(" tier_eligible="));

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
        double best = -1, spinCpu = -1;
        long last = -1;
        std::string spinState, spinOver;
        for (size_t k = 2; k < lines.size(); ++k) {
            // The added separator keeps the last cell if it is empty.
            const std::vector<std::string> cells = splitOn(lines[k] + ",", ',');
            CHILD_CHECK(cells.size() >= 4);
            const long unit = std::stol(cells[0]);
            CHILD_CHECK(unit > last && std::stoull(cells[1]) >= 1);
            last = unit;
            const double cpu = std::stod(cells[2]);
            best = std::max(best, cpu);
            // `cells[3]` is the unit's tier state when the file was written. A unit found hot is no longer cold.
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
        const std::string before = readFile(prefix + ".hot.csv");
        p->finishForExit();
        CHILD_CHECK(readFile(prefix + ".hot.csv") == before);
        return 0;
    });
}

/// Checks a run with tiering off, once by the host's choice and once because nobody asked for it.
///
/// The engine has no hot source and no monitor, the sample handler is not installed, and the sample totals are 0. A
/// `hot.csv` left from an earlier run is removed by the load, and none is written. The first line of `events.csv` says
/// `tier=off`.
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

/// Checks that an engine destroyed while it samples, without `finishForExit`, stops its monitor thread and its sampler.
///
/// The thread hooks must have been called for as many ends as starts, no `hot.csv` is written, and another sampler can
/// start. While that one runs, the thread uses 30 ms of CPU, and the new sampler must count no sample and no stray. The
/// order in which the destructor frees things is not checked.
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
        // Two compile threads, the monitor, and the thread that checks the program's external names during the load.
        CHILD_CHECK(started.load() == 4);
        p->engine.reset();
        CHILD_CHECK(ending.load() == 4);
        CHILD_CHECK(!fileExists(prefix + ".hot.csv"));
        // Only one sampler can run in a process at a time.
        UnitCodeIndex index;
        everythingIsUnitZero(index);
        HotSampler next(index, quietConfig(1));
        std::string why;
        if (!next.start(why)) {
            std::fprintf(stderr, "the destroyed engine left its sampler running: %s\n", why.c_str());
            return 1;
        }
        // A signal of the old timer would be counted as a stray.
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

/// Checks that tiering is turned off if the sampler cannot start when `main` does, and that the program still runs.
///
/// Another handler takes the sample signal between the load and `markMainStarted`. The reason must be `TierOff::Timer`,
/// with the sampler's own words as the detail. No `hot.csv` is written, and the other handler stays installed.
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

/// Checks how `loadProgram` takes `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS`.
///
/// A bad value of either makes the load fail, and for one of each the message is checked. A policy chosen by the host
/// makes a bad `ECO_RUN_TIER` irrelevant. Good values set the policy and theta. An eager load does not tier, even with
/// `ECO_RUN_TIER=on`, and a theta given by the host comes before the variable.
void testLoadEnvironment() {
    inChild([] {
        // Loads the program with `o`, or returns null and sets `error` to the message.
        auto load = [](eco::jit::LoadOptions o, std::string &error) -> std::unique_ptr<eco::jit::LinkedProgram> {
            auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kSpinProgram, "spin"), o);
            if (!p) {
                error = llvm::toString(p.takeError());
                return nullptr;
            }
            return std::make_unique<eco::jit::LinkedProgram>(std::move(*p));
        };
        std::string error;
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
        // Theta is checked even in a run that does not tier.
        setenv("ECO_RUN_TIER", "off", 1);
        setenv("ECO_RUN_TIER_HOT_MS", "soon", 1);
        o.tier = TierPolicy::Default;
        CHILD_CHECK(!load(o, error));
        CHILD_CHECK(error.find("ECO_RUN_TIER_HOT_MS: expected a whole number of milliseconds, got 'soon'") !=
                    std::string::npos);
        setenv("ECO_RUN_TIER_HOT_MS", "3600001", 1);
        CHILD_CHECK(!load(o, error));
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
        o.eager = true;
        {
            auto p = load(o, error);
            CHILD_CHECK(p && p->tier == TierPolicy::Off && p->tierOff == TierOff::Eager);
            CHILD_CHECK(!p->engine->hotMonitor());
        }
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

/// Checks that `applyLoadFlags` takes `--tier=on` alone and `--tier=off` beside other flags, and that the last `--tier`
/// counts. Also checks its messages for a bad value and for `--tier` without one. A bad value leaves the policy alone.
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
