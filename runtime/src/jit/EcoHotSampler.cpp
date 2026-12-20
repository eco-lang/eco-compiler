//===- EcoHotSampler.cpp - Finding hot units while a program runs ---------===//
//
// See EcoHotSampler.h. The sample timer, its signal handler and the ring live
// in this file only (SYS_014): nothing else in the engine calls `sigaction` or
// `timer_create` for the sample signal.
//
//===----------------------------------------------------------------------===//

#include "EcoHotSampler.h"

#include "platform/SignalReserve.hpp"

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <iterator>

#if defined(_WIN32)
#include <chrono>
#else
#include <csignal>
#include <ctime>
#include <pthread.h>
#endif

#if defined(__linux__)
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
// The thread a SIGEV_THREAD_ID timer signals. glibc names the field only from
// 2.36 on (and never under some feature-test settings); musl always does.
#ifndef sigev_notify_thread_id
#define sigev_notify_thread_id _sigev_un._tid
#endif
#endif

// Where the sampler can run: the handler reads the pc from an x86-64 context.
#if defined(__linux__) && defined(__x86_64__)
#define ECO_HOT_SAMPLER_SUPPORTED 1
#else
#define ECO_HOT_SAMPLER_SUPPORTED 0
#endif

namespace eco::jit {

static_assert(std::atomic<uint32_t>::is_always_lock_free && std::atomic<uint64_t>::is_always_lock_free,
              "the sample handler uses these atomics");
static_assert((kTierSampleRing & (kTierSampleRing - 1)) == 0, "the ring's size is a power of two");

int64_t hotMonotonicNs() {
#if defined(_WIN32)
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
#else
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

//===----------------------------------------------------------------------===//
// SampleRing
//===----------------------------------------------------------------------===//

SampleRing::SampleRing(uint32_t capacity)
    : slots_(new Entry[capacity ? capacity : 1]), mask_((capacity ? capacity : 1) - 1) {}

bool SampleRing::push(const Entry &e) noexcept {
    const uint32_t tail = tail_.load(std::memory_order_relaxed);
    const uint32_t head = head_.load(std::memory_order_acquire);
    if (tail - head > mask_) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    slots_[tail & mask_] = e;
    tail_.store(tail + 1, std::memory_order_release);
    return true;
}

size_t SampleRing::pop(Entry *out, size_t max) noexcept {
    const uint32_t head = head_.load(std::memory_order_relaxed);
    const uint32_t tail = tail_.load(std::memory_order_acquire);
    size_t n = 0;
    while (n < max && head + (uint32_t)n != tail) {
        out[n] = slots_[(head + (uint32_t)n) & mask_];
        ++n;
    }
    head_.store(head + (uint32_t)n, std::memory_order_release);
    return n;
}

void SampleRing::clear() noexcept {
    head_.store(tail_.load(std::memory_order_acquire), std::memory_order_release);
}

//===----------------------------------------------------------------------===//
// UnitCodeIndex
//===----------------------------------------------------------------------===//

UnitCodeIndex::UnitCodeIndex(uint32_t maxRecords)
    : maxRecords_(maxRecords < kChunks * kChunkRecords ? maxRecords : kChunks * kChunkRecords) {
    for (auto &c : chunks_)
        c.store(nullptr, std::memory_order_relaxed);
}

UnitCodeIndex::~UnitCodeIndex() {
    for (auto &c : chunks_)
        delete[] c.load(std::memory_order_relaxed);
}

void UnitCodeIndex::add(uint64_t lo, uint64_t hi, uint32_t unit, int tier) {
    if (lo >= hi)
        return;
    const uint32_t n = count_.load(std::memory_order_relaxed);
    if (n >= maxRecords_) {
        full_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    Record *chunk = chunks_[n / kChunkRecords].load(std::memory_order_relaxed);
    if (!chunk) {
        chunk = new Record[kChunkRecords];
        chunks_[n / kChunkRecords].store(chunk, std::memory_order_release);
    }
    chunk[n % kChunkRecords] = Record{lo, hi, unit, (int32_t)tier};
    // The record is whole before a reader can see it.
    count_.store(n + 1, std::memory_order_release);
}

UnitCodeIndex::Hit UnitCodeIndex::find(uint64_t pc) {
    const uint32_t n = count_.load(std::memory_order_acquire);
    for (; taken_ < n; ++taken_) {
        const Record r =
            chunks_[taken_ / kChunkRecords].load(std::memory_order_acquire)[taken_ % kChunkRecords];
        // The first range that starts at or above r.lo, and the one before it.
        auto next = byStart_.lower_bound(r.lo);
        bool overlap = next != byStart_.end() && next->first < r.hi;
        if (!overlap && next != byStart_.begin())
            overlap = std::prev(next)->second.hi > r.lo;
        if (overlap) {
            overlaps_.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        byStart_.emplace_hint(next, r.lo, Range{r.hi, r.unit, r.tier});
    }
    auto it = byStart_.upper_bound(pc);
    if (it == byStart_.begin())
        return {};
    --it;
    if (pc >= it->second.hi)
        return {};
    return {it->second.unit, (int)it->second.tier};
}

//===----------------------------------------------------------------------===//
// The sample signal's handler and its process-lifetime state
//===----------------------------------------------------------------------===//

namespace {

// Never freed and never reset: the handler stays installed after a sampler
// stops, and an instance of an earlier timer may still arrive.
std::atomic<SampleRing *> gRing{nullptr};
std::atomic<uint32_t> gGeneration{0};   // of the latest `start`
std::atomic<long> gMutatorTid{0};       // the thread the current timer signals
std::atomic<uint64_t> gStray{0};        // instances the handler dropped
std::atomic<bool> gActive{false};       // a sampler is between `start` and `stop`

#if ECO_HOT_SAMPLER_SUPPORTED
timer_t gTimer;                         // valid while gActive

void sampleHandler(int signo, siginfo_t *info, void *context) {
    HotSampler::onSample(signo, info, context);
}
#endif

std::string errnoText(const char *what, int err) {
    return std::string(what) + ": " + std::strerror(err);
}

} // namespace

SampleRing &HotSampler::ring() {
    SampleRing *r = gRing.load(std::memory_order_acquire);
    if (!r) {
        SampleRing *made = new SampleRing(kTierSampleRing);
        if (gRing.compare_exchange_strong(r, made, std::memory_order_acq_rel))
            r = made;
        else
            delete made;
    }
    return *r;
}

void HotSampler::onSample(int, void *infoV, void *contextV) {
#if ECO_HOT_SAMPLER_SUPPORTED
    // Async-signal-safe: atomics, one raw system call, plain stores. No
    // unwinder, no allocation, no lock, no thread-local but errno.
    const int savedErrno = errno;
    const siginfo_t *info = static_cast<const siginfo_t *>(infoV);
    const uint32_t generation = gGeneration.load(std::memory_order_relaxed);
    SampleRing *r = gRing.load(std::memory_order_relaxed);
    if (!r || info->si_code != SI_TIMER || (uint32_t)info->si_value.sival_int != generation ||
        syscall(SYS_gettid) != gMutatorTid.load(std::memory_order_relaxed)) {
        // Sent by kill or sigqueue, left over from an earlier timer, or
        // delivered to a thread that is not the mutator.
        gStray.fetch_add(1, std::memory_order_relaxed);
        errno = savedErrno;
        return;
    }
    const ucontext_t *uc = static_cast<const ucontext_t *>(contextV);
    SampleRing::Entry e;
    e.pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
    // One signal per kernel tick whatever the period: the periods that passed
    // meanwhile are the overrun count, and the sample stands for all of them.
    e.weight = 1u + (info->si_overrun > 0 ? (uint32_t)info->si_overrun : 0u);
    e.generation = generation;
    r->push(e);
    errno = savedErrno;
#else
    (void)infoV;
    (void)contextV;
#endif
}

bool HotSampler::handlerInstalled() {
#if ECO_HOT_SAMPLER_SUPPORTED
    struct sigaction cur;
    if (sigaction(kTierSampleSignal, nullptr, &cur) != 0)
        return false;
    return (cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == &sampleHandler;
#else
    return false;
#endif
}

bool probeSampleTimer() {
#if ECO_HOT_SAMPLER_SUPPORTED
    clockid_t clock;
    if (pthread_getcpuclockid(pthread_self(), &clock) != 0)
        return false;
    struct sigevent sev;
    std::memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_THREAD_ID;
    sev.sigev_signo = kTierSampleSignal;
    sev.sigev_notify_thread_id = (pid_t)syscall(SYS_gettid);
    timer_t t;
    if (timer_create(clock, &sev, &t) != 0)
        return false;
    timer_delete(t);
    return true;
#else
    return false;
#endif
}

//===----------------------------------------------------------------------===//
// HotSampler
//===----------------------------------------------------------------------===//

HotSampler::HotSampler(UnitCodeIndex &index, Config config)
    : index_(index), config_(config),
      unitNs_(new std::atomic<uint64_t>[config.units ? config.units : 1]),
      unitSamples_(new std::atomic<uint64_t>[config.units ? config.units : 1]),
      over_(new bool[config.units ? config.units : 1]) {
    for (uint32_t u = 0; u < (config.units ? config.units : 1); ++u) {
        unitNs_[u].store(0, std::memory_order_relaxed);
        unitSamples_[u].store(0, std::memory_order_relaxed);
        over_[u] = false;
    }
}

HotSampler::~HotSampler() { stop(); }

bool HotSampler::start(std::string &why) {
#if ECO_HOT_SAMPLER_SUPPORTED
    if (running_.load()) {
        why = "the sampler is already running";
        return false;
    }
    if (config_.periodNs == 0) {
        why = "the sample period is zero";
        return false;
    }
    if (gActive.exchange(true)) {
        why = "another sampler is running in this process";
        return false;
    }
    auto fail = [&](std::string text) {
        gMutatorTid.store(0);
        gActive.store(false);
        why = std::move(text);
        return false;
    };
    // The handler: ours already, or nobody's. A process may start with the
    // signal ignored (SYS_013: the image `eco run` execs does). Somebody
    // else's handler is left alone.
    struct sigaction cur;
    if (sigaction(kTierSampleSignal, nullptr, &cur) != 0)
        return fail(errnoText("sigaction", errno));
    const bool ours = (cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == &sampleHandler;
    const bool nobody = !(cur.sa_flags & SA_SIGINFO) &&
                        (cur.sa_handler == SIG_DFL || cur.sa_handler == SIG_IGN);
    if (!ours && !nobody)
        return fail("signal " + std::to_string(kTierSampleSignal) + " has another handler");

    // A new generation, then an empty ring: an instance of an earlier timer
    // that still arrives carries the old generation and is a stray, and what
    // an earlier run left in the ring is forgotten (an entry that slips in
    // beside the clear carries the old generation, which `poll` drops).
    SampleRing &r = ring();
    generation_ = gGeneration.fetch_add(1) + 1;
    gMutatorTid.store((long)syscall(SYS_gettid));
    r.clear();
    droppedAtStart_ = r.dropped();
    strayAtStart_ = gStray.load();
    ringStray_.store(0);

    if (!ours) {
        struct sigaction mine;
        std::memset(&mine, 0, sizeof mine);
        mine.sa_sigaction = &sampleHandler;
        mine.sa_flags = eco::platform::kSampleSignalFlags;
        sigemptyset(&mine.sa_mask);
        if (sigaction(kTierSampleSignal, &mine, nullptr) != 0)
            return fail(errnoText("sigaction", errno));
    }
    // The mutator must take the signal, whatever mask it inherited.
    sigset_t sample;
    sigemptyset(&sample);
    sigaddset(&sample, kTierSampleSignal);
    pthread_sigmask(SIG_UNBLOCK, &sample, nullptr);

    clockid_t clock;
    if (int rc = pthread_getcpuclockid(pthread_self(), &clock))
        return fail(errnoText("pthread_getcpuclockid", rc));
    struct sigevent sev;
    std::memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_THREAD_ID;
    sev.sigev_signo = kTierSampleSignal;
    sev.sigev_notify_thread_id = (pid_t)gMutatorTid.load();
    sev.sigev_value.sival_int = (int)generation_;
    if (timer_create(clock, &sev, &gTimer) != 0)
        return fail(errnoText("timer_create", errno));
    struct itimerspec its;
    its.it_interval.tv_sec = (time_t)(config_.periodNs / 1000000000ull);
    its.it_interval.tv_nsec = (long)(config_.periodNs % 1000000000ull);
    its.it_value = its.it_interval;
    if (timer_settime(gTimer, 0, &its, nullptr) != 0) {
        const int err = errno;
        timer_delete(gTimer);
        return fail(errnoText("timer_settime", err));
    }
    started_ = true;
    running_.store(true);
    return true;
#else
    why = "sampling needs Linux x86-64";
    return false;
#endif
}

void HotSampler::stop() {
#if ECO_HOT_SAMPLER_SUPPORTED
    if (!running_.exchange(false))
        return;
    // No expiry is generated after this; one already queued may still run the
    // handler, which stores it (the last poll takes it) or finds a newer
    // generation and drops it.
    timer_delete(gTimer);
    gActive.store(false);
#endif
}

void HotSampler::poll(int64_t, std::vector<HotVerdict> &over) {
    if (!started_)
        return;
    SampleRing &r = ring();
    SampleRing::Entry batch[256];
    for (;;) {
        // Drain first, look up afterwards: the record of every pc in the
        // batch was published before the sample was taken.
        const size_t n = r.pop(batch, 256);
        if (n == 0)
            break;
        for (size_t k = 0; k < n; ++k) {
            const SampleRing::Entry &e = batch[k];
            if (e.generation != generation_) {
                ringStray_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            const uint64_t ns = (uint64_t)e.weight * config_.periodNs;
            samples_.fetch_add(1, std::memory_order_relaxed);
            weight_.fetch_add(e.weight, std::memory_order_relaxed);
            const UnitCodeIndex::Hit hit = index_.find(e.pc);
            if (hit.unit == kEngineUnit) {
                engineNs_.fetch_add(ns, std::memory_order_relaxed);
            } else if (hit.unit >= config_.units) {
                hostNs_.fetch_add(ns, std::memory_order_relaxed);
            } else {
                const uint64_t total = unitNs_[hit.unit].fetch_add(ns, std::memory_order_relaxed) + ns;
                unitSamples_[hit.unit].fetch_add(1, std::memory_order_relaxed);
                if (hit.tier > 0)
                    tier1Ns_.fetch_add(ns, std::memory_order_relaxed);
                if (!over_[hit.unit] && total >= config_.hotNs) {
                    over_[hit.unit] = true;
                    over.push_back({hit.unit, total});
                }
            }
        }
    }
}

uint64_t HotSampler::unitCpuNs(uint32_t unit) const {
    return unit < config_.units ? unitNs_[unit].load(std::memory_order_relaxed) : 0;
}

uint64_t HotSampler::unitSamples(uint32_t unit) const {
    return unit < config_.units ? unitSamples_[unit].load(std::memory_order_relaxed) : 0;
}

uint64_t HotSampler::strays() const {
    if (!started_)
        return 0;
    return gStray.load(std::memory_order_relaxed) - strayAtStart_ +
           ringStray_.load(std::memory_order_relaxed);
}

HotSourceTotals HotSampler::totals() const {
    HotSourceTotals t;
    t.samples = samples_.load(std::memory_order_relaxed);
    t.sampledNs = weight_.load(std::memory_order_relaxed) * config_.periodNs;
    if (started_)
        if (SampleRing *r = gRing.load(std::memory_order_acquire))
            t.dropped = r->dropped() - droppedAtStart_;
    return t;
}

namespace {

std::string number(uint64_t v) { return std::to_string(v); }

std::string seconds(uint64_t ns) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.6f", (double)ns / 1e9);
    return buf;
}

} // namespace

void HotSampler::describe(HotLog &log) {
    const HotSourceTotals t = totals();
    char theta[40];
    std::snprintf(theta, sizeof theta, "%.6g", (double)config_.hotNs / 1e6);
    log.pairs = {
        {"period_ns", number(config_.periodNs)},
        {"samples", number(t.samples)},
        {"weight", number(weight_.load(std::memory_order_relaxed))},
        {"dropped", number(t.dropped)},
        {"stray", number(strays())},
        {"overlaps", number(index_.overlaps())},
        {"log_full", number(index_.full())},
        {"host_s", seconds(hostNs_.load(std::memory_order_relaxed))},
        {"engine_s", seconds(engineNs_.load(std::memory_order_relaxed))},
        {"theta_ms", theta},
        // The part of the units' sampled CPU spent in tier-1 bodies (step 06).
        {"tier1_s", seconds(tier1Ns_.load(std::memory_order_relaxed))},
    };
    log.columns = {"samples", "cpu_s"};
    log.rows.clear();
    for (uint32_t u = 0; u < config_.units; ++u) {
        const uint64_t n = unitSamples_[u].load(std::memory_order_relaxed);
        if (n == 0)
            continue;
        log.rows.push_back({u, {number(n), seconds(unitNs_[u].load(std::memory_order_relaxed))}});
    }
}

//===----------------------------------------------------------------------===//
// HotMonitor
//===----------------------------------------------------------------------===//

HotMonitor::HotMonitor(HotSource &source, Config config)
    : source_(source), config_(config),
      overAt_(new std::atomic<int64_t>[config.units ? config.units : 1]) {
    for (uint32_t u = 0; u < (config.units ? config.units : 1); ++u)
        overAt_[u].store(0, std::memory_order_relaxed);
}

HotMonitor::~HotMonitor() { stop(); }

int64_t HotMonitor::overAt(uint32_t unit) const {
    return unit < config_.units ? overAt_[unit].load(std::memory_order_relaxed) : 0;
}

void HotMonitor::pollNow(int64_t nowNs) {
    verdicts_.clear();
    source_.poll(nowNs, verdicts_);
    for (const HotVerdict &v : verdicts_) {
        if (v.unit >= config_.units)
            continue;
        int64_t never = 0;
        // Once per unit, whatever the source reports.
        if (!overAt_[v.unit].compare_exchange_strong(never, nowNs ? nowNs : 1,
                                                     std::memory_order_relaxed))
            continue;
        unitsOver_.fetch_add(1, std::memory_order_relaxed);
        if (listener_)
            listener_(v.unit, v.score);
    }
}

void HotMonitor::threadMain() {
    if (config_.threadStarted)
        config_.threadStarted();
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        cv_.wait_for(lock, config_.period, [this] { return stopping_; });
        // A round that begins after `stop` stopped the source is the last:
        // it collects what was still on its way.
        const bool last = stopping_;
        lock.unlock();
        const int64_t now = hotMonotonicNs();
        pollNow(now);
        if (config_.afterPoll)
            config_.afterPoll(now, last);
        lock.lock();
        if (last)
            break;
    }
    lock.unlock();
    if (config_.threadEnding)
        config_.threadEnding();
}

bool HotMonitor::start(std::string &why) {
    std::lock_guard<std::mutex> serial(stopMutex_);
    if (running_.load()) {
        why = "the monitor is already running";
        return false;
    }
    if (!source_.start(why))
        return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = false;
    }
#if !defined(_WIN32)
    // The new thread inherits the mask: every signal blocked except the
    // synchronous ones, so a fault or an abort on it still reaches the crash
    // reporter and no asynchronous signal of the program ever runs on it.
    sigset_t all, old;
    sigfillset(&all);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGSYS})
        sigdelset(&all, sig);
    pthread_sigmask(SIG_BLOCK, &all, &old);
#endif
    thread_ = std::thread([this] { threadMain(); });
#if !defined(_WIN32)
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
#endif
    startedNs_.store(hotMonotonicNs());
    running_.store(true);
    return true;
}

void HotMonitor::stop() {
    std::lock_guard<std::mutex> serial(stopMutex_);
    // The source first: nothing new is measured while the thread makes its
    // last round.
    source_.stop();
    if (!running_.load())
        return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
    running_.store(false);
}

std::string formatHotCsv(const HotLog &log, const HotMonitor &monitor, int64_t mainNs,
                         const std::function<const char *(uint32_t unit)> &state) {
    std::string text = "# eco-run hot samples v1";
    for (const auto &[key, value] : log.pairs)
        text += " " + key + "=" + value;
    text += "\nunit";
    for (const std::string &c : log.columns)
        text += "," + c;
    text += ",state,over_s";
    for (const std::string &c : log.tailColumns)
        text += "," + c;
    text += "\n";
    for (const HotLog::Row &row : log.rows) {
        text += std::to_string(row.unit);
        for (const std::string &cell : row.cells)
            text += "," + cell;
        text += ",";
        text += state ? state(row.unit) : "";
        text += ",";
        if (const int64_t at = monitor.overAt(row.unit)) {
            char buf[40];
            std::snprintf(buf, sizeof buf, "%.6f", (double)(at - mainNs) / 1e9);
            text += buf;
        }
        for (const std::string &cell : row.tail)
            text += "," + cell;
        text += "\n";
    }
    return text;
}

} // namespace eco::jit
