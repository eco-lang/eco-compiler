//===- EcoTiering.cpp - eco-run's tiering policy --------------------------===//
//
// The switch of eco-run's tiering (plans/eco-run-tiering-05-hot-sampler.md,
// Design 7): its names, and how a run's request, ECO_RUN_TIER and what the
// process can do resolve to on or off with a reason. ECO_RUN_TIER_HOT_MS is
// read here and nowhere else.
//
//===----------------------------------------------------------------------===//

#include "EcoTiering.h"

#include "EcoCoreSync.h"
#include "EcoHotSampler.h"
#include "EcoSpeculation.h"
#include "platform/SignalReserve.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace eco {
bool callCensusEnabled();   // EcoBackend.h, which this LLVM-free file does not include
}

namespace eco::jit {

static_assert(kTierJobBytes == kSpeculativeJobBytes,
              "a tier job is admitted like a speculative one");

static_assert(kTierSampleSignal == eco::platform::kSampleSignal,
              "the sampler's signal is the one SignalReserve.hpp names");

const char *tierPolicyName(TierPolicy p) {
    switch (p) {
    case TierPolicy::Default: return "default";
    case TierPolicy::Off: return "off";
    case TierPolicy::On: return "on";
    }
    return "off";
}

bool parseTierPolicy(const std::string &text, TierPolicy &out) {
    if (text == "off") {
        out = TierPolicy::Off;
        return true;
    }
    if (text == "on") {
        out = TierPolicy::On;
        return true;
    }
    return false;
}

const char *tierOffName(TierOff why) {
    switch (why) {
    case TierOff::None: return "";
    case TierOff::Default: return "default";
    case TierOff::Flag: return "--tier=off";
    case TierOff::Environment: return "ECO_RUN_TIER=off";
    case TierOff::Level: return "level";
    case TierOff::Eager: return "eager";
    case TierOff::Platform: return "platform";
    case TierOff::OneThread: return "one compile thread";
    case TierOff::CoreSync: return "membarrier";
    case TierOff::Timer: return "timer";
    case TierOff::Census: return "census";
    case TierOff::Debugger: return "debugger";
    }
    return "";
}

namespace {

bool reserveSampleSignal() { return eco_signal_reserve(kTierSampleSignal) == 0; }

// The TracerPid line of /proc/self/status: the pid of a debugger or strace
// attached to this process, 0 for none and where the file cannot be read.
long processTracerPid() {
#if defined(__linux__)
    long pid = 0;
    if (std::FILE *f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f)) {
            if (std::strncmp(line, "TracerPid:", 10) == 0) {
                pid = std::strtol(line + 10, nullptr, 10);
                break;
            }
        }
        std::fclose(f);
    }
    return pid;
#else
    return 0;
#endif
}

} // namespace

TierProbes processTierProbes() {
    TierProbes p;
    p.environment = std::getenv("ECO_RUN_TIER");
#if defined(__linux__) && defined(__x86_64__)
    p.platform = CoreSync::publicUnwinderLocked();
#else
    p.platform = false;
#endif
    p.census = eco::callCensusEnabled();
    p.reserveSignal = &reserveSampleSignal;
    p.timer = &probeSampleTimer;
    p.tracerPid = &processTracerPid;
    return p;
}

TierPolicy resolveTierPolicyWith(TierPolicy requested, bool lazy, unsigned baseLevel,
                                 unsigned threads, const TierProbes &probes, std::string &error,
                                 TierOff &why) {
    TierPolicy p = requested;
    TierOff off = TierOff::Flag;
    if (p == TierPolicy::Default) {
        if (probes.environment) {
            if (!parseTierPolicy(probes.environment, p)) {
                error = std::string("ECO_RUN_TIER: expected off or on, got '") +
                        probes.environment + "'";
                why = TierOff::Environment;
                return TierPolicy::Off;
            }
            off = TierOff::Environment;
        } else {
            p = TierPolicy::Off;
            off = TierOff::Default;
        }
    }
    if (p == TierPolicy::Off) {
        why = off;
        return TierPolicy::Off;
    }
    // Platform first: off Linux x86-64 every run is eager, and the reason to
    // show is the platform.
    if (!probes.platform)
        why = TierOff::Platform;
    else if (!lazy)
        why = TierOff::Eager;
    else if (baseLevel >= kTierUpLevel)
        why = TierOff::Level;
    else if (threads < 2)
        why = TierOff::OneThread;
    else if (probes.census)
        why = TierOff::Census;
    else if ((probes.reserveSignal && !probes.reserveSignal()) || (probes.timer && !probes.timer()))
        why = TierOff::Timer;
    else if (probes.tracerPid && probes.tracerPid() != 0)
        why = TierOff::Debugger;
    else {
        why = TierOff::None;
        return TierPolicy::On;
    }
    return TierPolicy::Off;
}

TierProbes tierProbesFor(TierDetect d, TierProbes probes) {
    if (d != TierDetect::Sample)
        probes.timer = nullptr;
    if (!tierDetectSamples(d)) {
        probes.reserveSignal = nullptr;
        probes.tracerPid = nullptr;
    }
    return probes;
}

TierPolicy resolveTierPolicy(TierPolicy requested, bool lazy, unsigned baseLevel, unsigned threads,
                             std::string &error, TierOff &why, TierDetect detect) {
    return resolveTierPolicyWith(requested, lazy, baseLevel, threads,
                                 tierProbesFor(detect, processTierProbes()), error, why);
}

TierOff tierPreflight() {
    return CoreSync::registerProcess() ? TierOff::None : TierOff::CoreSync;
}

const char *tierSwapName(TierSwap s) {
    switch (s) {   // no default: a new enumerator must be named here
    case TierSwap::Off: return "off";
    case TierSwap::Check: return "check";
    case TierSwap::On: return "on";
    case TierSwap::Only: return "only";
    case TierSwap::Lazy: return "lazy";
    case TierSwap::LazyCheck: return "lazy-check";
    case TierSwap::LazyOnly: return "lazy-only";
    }
    return "off";
}

bool parseTierSwap(const std::string &text, TierSwap &out) {
    for (TierSwap s : {TierSwap::Off, TierSwap::Check, TierSwap::On, TierSwap::Only, TierSwap::Lazy,
                       TierSwap::LazyCheck, TierSwap::LazyOnly})
        if (text == tierSwapName(s)) {
            out = s;
            return true;
        }
    return false;
}

bool resolveProductTierSwap(TierSwap &out, std::string &error) {
    const char *v = std::getenv("ECO_RUN_TIER_SWAP");
    if (!v) {
        out = kDefaultTierSwap;
        return true;
    }
    const std::string text(v);
    if (text == "off" || text == "lazy") {
        out = text == "off" ? TierSwap::Off : TierSwap::Lazy;
        return true;
    }
    error = "ECO_RUN_TIER_SWAP: expected off or lazy, got '" + text + "'";
    return false;
}

bool resolveProductTierProfile(bool &on, std::string &error) {
    const char *v = std::getenv("ECO_RUN_TIER_PROFILE");
    if (!v) {
        on = kDefaultTierProfileOn;
        return true;
    }
    const std::string text(v);
    if (text == "off" || text == "on") {
        on = text == "on";
        return true;
    }
    error = "ECO_RUN_TIER_PROFILE: expected off or on, got '" + text + "'";
    return false;
}

const char *tierDetectName(TierDetect d) {
    switch (d) {   // no default: a new enumerator must be named here
    case TierDetect::Sample: return "sample";
    case TierDetect::Count: return "count";
    case TierDetect::CountLoops: return "count-loops";
    case TierDetect::Both: return "both";
    case TierDetect::BothLoops: return "both-loops";
    }
    return "?";
}

bool parseTierDetect(const std::string &text, TierDetect &out) {
    if (text == "sample")
        out = TierDetect::Sample;
    else if (text == "count")
        out = TierDetect::Count;
    else if (text == "count-loops")
        out = TierDetect::CountLoops;
    else if (text == "both")
        out = TierDetect::Both;
    else if (text == "both-loops")
        out = TierDetect::BothLoops;
    else
        return false;
    return true;
}

namespace {
std::mutex gSnapshotMutex;
TierTestSnapshot gSnapshot;
} // namespace

TierTestSnapshot tierTestSnapshot() {
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    return gSnapshot;
}

void setTierTestSnapshot(const TierTestSnapshot &snapshot) {
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    gSnapshot = snapshot;
}

bool parseTierHotMs(const std::string &text, uint64_t &ms) {
    if (text.empty() || text.size() > 7)
        return false;
    uint64_t v = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (uint64_t)(c - '0');
    }
    if (v > kTierHotMsMax)
        return false;
    ms = v;
    return true;
}

uint64_t resolveTierHotNs(std::optional<uint64_t> requested, std::string &error) {
    if (requested)
        return *requested;
    if (const char *v = std::getenv("ECO_RUN_TIER_HOT_MS")) {
        uint64_t ms = 0;
        if (!parseTierHotMs(v, ms)) {
            error = std::string("ECO_RUN_TIER_HOT_MS: expected a whole number of milliseconds, "
                                "got '") + v + "'";
            return (uint64_t)kTierHotCpu.count();
        }
        return ms * 1'000'000ull;
    }
    return (uint64_t)kTierHotCpu.count();
}

} // namespace eco::jit
