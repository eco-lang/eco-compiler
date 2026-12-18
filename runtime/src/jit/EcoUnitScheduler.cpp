//===- EcoUnitScheduler.cpp - Compile threads and unit states of the lazy JIT -===//

#include "EcoUnitScheduler.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <thread>

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace eco::jit {

/**
 * A compile thread with an explicit stack size (std::thread cannot set one),
 * and its current job.
 */
struct UnitScheduler::Thread {
#if defined(_WIN32)
    HANDLE handle = nullptr;
#else
    pthread_t handle{};
#endif
    // Set by finishForExit when the thread runs a speculative job no first
    // call waits for (the job's cancellation flag).
    std::atomic<bool> cancel{false};
    // Under mutex_: the unit of the job it runs (UINT32_MAX: none), whether
    // that job is speculative, and whether the thread is parked for ever.
    uint32_t unit = UINT32_MAX;
    bool speculative = false;
    bool parked = false;
    // Whether the thread entered its speculative role (enterSpeculativeRole ran).
    bool roleEntered = false;
};

namespace {

#if defined(_WIN32)
unsigned __stdcall threadEntry(void *arg) {
    static_cast<std::function<void()> *>(arg)->operator()();
    delete static_cast<std::function<void()> *>(arg);
    return 0;
}
#else
void *threadEntry(void *arg) {
    static_cast<std::function<void()> *>(arg)->operator()();
    delete static_cast<std::function<void()> *>(arg);
    return nullptr;
}
#endif

} // namespace

unsigned effectiveJitThreads(unsigned requested, unsigned cpus) {
    if (requested > 0)
        return std::min(requested, kMaxJitThreads);
    if (cpus == 0)
        cpus = std::thread::hardware_concurrency();
    return std::max(1u, std::min(cpus == 0 ? 1u : cpus, kDefaultJitThreadsCap));
}

UnitScheduler::UnitScheduler(uint32_t units, unsigned threads, size_t stackBytes,
                             const CompileThreadHooks &hooks, Lower lower, Publish publish,
                             SpeculationOptions speculation)
    : states_(units, UnitState::NotStarted), hooks_(hooks), lower_(std::move(lower)),
      publish_(std::move(publish)), speculation_(std::move(speculation)),
      speculative_(units, 0), demanded_(units, 0), specFailed_(units, 0), joined_(units, 0),
      specLowered_(units, 0), requester_(units, kNoRequester), heldBytesOf_(units, 0),
      specNsOf_(units, 0), anchorOf_(units, 0), depthOf_(units, 0) {
    threads = std::max(1u, threads);
    if (speculation_.policy == SpeculatePolicy::Default)
        speculation_.policy = SpeculatePolicy::Off;
    if (speculation_.policy == SpeculatePolicy::Off)
        speculation_.speculativeThreads = 0;
    speculation_.speculativeThreads = std::min(speculation_.speculativeThreads, threads - 1);
    if (speculation_.speculativeThreads == 0)
        speculation_.policy = SpeculatePolicy::Off;
    totals_.policy = speculation_.policy == SpeculatePolicy::Plan   ? 1
                     : speculation_.policy == SpeculatePolicy::Refs ? 2
                                                                    : 0;
    totals_.specThreads = (uint16_t)speculation_.speculativeThreads;
    for (unsigned i = 0; i < threads; ++i) {
        auto t = std::make_unique<Thread>();
        auto *body = new std::function<void()>([this, i] { threadMain((int)i); });
#if defined(_WIN32)
        t->handle = reinterpret_cast<HANDLE>(
            _beginthreadex(nullptr, static_cast<unsigned>(stackBytes), &threadEntry, body, 0, nullptr));
        if (!t->handle) {
            delete body;
            std::fprintf(stderr, "eco JIT: cannot start a compile thread\n");
            std::abort();
        }
#else
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, stackBytes);
        int rc = pthread_create(&t->handle, &attr, &threadEntry, body);
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            delete body;
            std::fprintf(stderr, "eco JIT: cannot start a compile thread (error %d)\n", rc);
            std::abort();
        }
#endif
        threads_.push_back(std::move(t));
    }
}

UnitScheduler::~UnitScheduler() {
    finishForExit();
    std::vector<bool> parked;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        for (auto &t : threads_)
            parked.push_back(t->parked);
    }
    queueCv_.notify_all();
    for (size_t k = 0; k < threads_.size(); ++k) {
        auto &t = threads_[k];
#if defined(_WIN32)
        if (parked[k]) {
            CloseHandle(t->handle);
            continue;
        }
        WaitForSingleObject(t->handle, INFINITE);
        CloseHandle(t->handle);
#else
        // A parked thread never returns: it is left inside LLVM's fatal-error
        // handler with its stack and context (Design 8).
        if (parked[k]) {
            pthread_detach(t->handle);
            continue;
        }
        pthread_join(t->handle, nullptr);
#endif
    }
}

namespace {
thread_local int tlThreadNumber = -1;
thread_local UnitScheduler *tlScheduler = nullptr;
} // namespace

int UnitScheduler::currentThreadNumber() { return tlThreadNumber; }

bool UnitScheduler::speculativeRole(int number) const {
    return mainStarted_ && speculation_.policy != SpeculatePolicy::Off && number >= 1;
}

bool UnitScheduler::takeItem(int number, Item &out) {
    auto takeFrom = [&](std::deque<Item> &q, bool continuationsOnly) {
        for (auto it = q.begin(); it != q.end(); ++it) {
            if (continuationsOnly && !it->continuation)
                continue;
            out = *it;
            q.erase(it);
            return true;
        }
        return false;
    };
    // While speculating after main only thread 0 publishes and serves first
    // calls (Design 3); before main, or without speculation, every thread
    // does (05).
    if (speculativeRole(number))
        return false;
    // After finishForExit only continuations (already in flight) are taken.
    return takeFrom(publishQueue_, closing_) || takeFrom(demandQueue_, closing_);
}

bool UnitScheduler::takeSpeculative(uint32_t &unit, bool &budgetBound) {
    budgetBound = false;
    if (closing_ || speculation_.policy == SpeculatePolicy::Off)
        return false;
    auto available = [&](uint32_t u) {
        return u < states_.size() && states_[u] == UnitState::NotStarted && !specFailed_[u];
    };
    while (!seeds_.empty() && !available(seeds_.front()))
        seeds_.pop_front();
    const bool fromSeeds = !seeds_.empty();
    const bool refs = speculation_.policy == SpeculatePolicy::Refs;
    if (!fromSeeds) {
        if (refs) {
            while (!heap_.empty() && !available(heap_.front().unit)) {
                std::pop_heap(heap_.begin(), heap_.end());
                heap_.pop_back();
            }
            if (heap_.empty())
                return false;
        } else {
            while (next_ < states_.size() && !available(next_))
                ++next_;
            if (next_ >= states_.size())
                return false;
        }
    }
    // Quiet (bounded speculation): no new job once the quiet window has passed
    // since the latest first call after main; the next first call notifies the
    // threads. Armed until the first one.
    if (firstCallSeen_) {
        const auto window = speculationQuietWindow(lastFirstCall_ - mainStartedAt_,
                                                   speculation_.quiet, speculation_.quietPercent);
        if (!speculationArmed(std::chrono::steady_clock::now() - lastFirstCall_, window))
            return false;
    }
    // The budgets (Design 7): held bytes, then memory admission.
    budgetBound = true;
    if (speculation_.heldBytes != 0 && heldBytes_ >= speculation_.heldBytes)
        return false;
    if (speculation_.admit && !speculation_.admit(speculativeRunning_))
        return false;
    budgetBound = false;
    if (fromSeeds) {
        unit = seeds_.front();
        seeds_.pop_front();
        anchorOf_[unit] = UINT32_MAX;   // seeds sit above every anchor
        depthOf_[unit] = 0;
    } else if (refs) {
        std::pop_heap(heap_.begin(), heap_.end());
        const Offer o = heap_.back();
        heap_.pop_back();
        unit = o.unit;
        anchorOf_[unit] = o.anchor;
        depthOf_[unit] = o.depth;
    } else {
        unit = next_++;
    }
    return true;
}

void UnitScheduler::noteReferences(uint32_t anchor, uint32_t depth, uint32_t unit,
                                   std::span<const uint32_t> refs) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        noteReferencesLocked(anchor, depth, unit, refs);
    }
    queueCv_.notify_all();
}

void UnitScheduler::noteReferencesLocked(uint32_t anchor, uint32_t depth, uint32_t unit,
                                         std::span<const uint32_t> refs) {
    // Bounded speculation: nothing beyond the reach of the units first calls published.
    if (speculation_.policy != SpeculatePolicy::Refs || !withinSpeculationReach(depth, speculation_.reach))
        return;
    for (uint32_t r : refs)
        if (r < states_.size() && r != unit && states_[r] == UnitState::NotStarted && !specFailed_[r]) {
            heap_.push_back({anchor, depth, r});
            std::push_heap(heap_.begin(), heap_.end());
        }
}

void UnitScheduler::offerRefsLocked(uint32_t unit, uint32_t anchor, uint32_t depth) {
    if (speculation_.policy != SpeculatePolicy::Refs)
        return;
    if (!refsReady_) {
        if (depth == 1)
            publishedBeforeRefs_.push_back({unit, anchor});
        return;
    }
    // Depth 1 (a published unit or a seed): the first graph; deeper (a held
    // unit's references): the deep graph, when there is one.
    const auto &graph = depth > 1 && deepRefsBuilt_ ? deepRefs_ : refs_;
    if (unit < graph.size())
        noteReferencesLocked(anchor, depth, unit, graph[unit]);
}

void UnitScheduler::threadMain(int number) {
    tlThreadNumber = number;
    tlScheduler = this;
    if (hooks_.threadStarted)
        hooks_.threadStarted();
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        if (stopping_)
            break;
        Item item{};
        if (takeItem(number, item)) {
            runItem(lock, item);
            continue;
        }
        if (speculativeRole(number) && number <= (int)speculation_.speculativeThreads) {
            // Once, before any speculative work on this thread (the engine lowers
            // its priority there), without the mutex.
            Thread &self = *threads_[(size_t)number];
            if (!self.roleEntered) {
                self.roleEntered = true;
                if (speculation_.enterSpeculativeRole) {
                    lock.unlock();
                    speculation_.enterSpeculativeRole();
                    lock.lock();
                }
                continue;
            }
            // Policy Refs: speculative thread 1 builds the reference graph once,
            // after main, without the mutex (Design 5).
            if (speculation_.policy == SpeculatePolicy::Refs && number == 1 && !refsReady_ &&
                !refsBuilding_ && !closing_) {
                // The build is work in flight: finishForExit cancels it and
                // waits for it, so no compile thread works after it returns.
                refsBuilding_ = true;
                ++inFlight_;
                lock.unlock();
                std::vector<std::vector<uint32_t>> graph, deep;
                try {
                    if (speculation_.buildRefs)
                        graph = speculation_.buildRefs(refsCancel_);
                    if (speculation_.buildDeepRefs)
                        deep = speculation_.buildDeepRefs(refsCancel_);
                } catch (const std::bad_alloc &) {
                    graph.clear();   // no graph: Refs speculates nothing (HEAP_103)
                    deep.clear();
                }
                lock.lock();
                if (!closing_) {
                    refs_ = std::move(graph);
                    deepRefs_ = std::move(deep);
                    deepRefsBuilt_ = (bool)speculation_.buildDeepRefs;
                }
                refsReady_ = true;
                for (auto [u, anchor] : publishedBeforeRefs_)
                    offerRefsLocked(u, anchor, 1);
                publishedBeforeRefs_.clear();
                --inFlight_;
                stateCv_.notify_all();
                queueCv_.notify_all();
                continue;
            }
            uint32_t unit;
            bool budgetBound = false;
            if (takeSpeculative(unit, budgetBound)) {
                runSpeculative(lock, number, unit);
                continue;
            }
            // Blocked only by a budget: look again after 50 ms (memory and
            // held bytes change without a notification); otherwise wait.
            if (budgetBound && !closing_) {
                if (speculation_.refreshAdmission) {
                    lock.unlock();
                    speculation_.refreshAdmission();
                    lock.lock();
                }
                queueCv_.wait_for(lock, std::chrono::milliseconds(50));
                continue;
            }
        }
        queueCv_.wait(lock);
    }
    lock.unlock();
    if (hooks_.threadEnding)
        hooks_.threadEnding();
}

void UnitScheduler::runItem(std::unique_lock<std::mutex> &lock, const Item &item) {
    const uint32_t u = item.unit;
    Thread &self = *threads_[(size_t)tlThreadNumber];
    if (!item.continuation)
        ++inFlight_;
    self.unit = u;
    self.speculative = false;
    lock.unlock();
    bool ok;
    if (item.kind == WorkKind::Publish) {
        ok = publish_(u, item.requester);
    } else {
        LowerOutcome lowered = lower_(u, item.requester, LowerReason::Demand, nullptr);
        ok = lowered.result == LowerResult::Lowered && publish_(u, item.requester);
    }
    lock.lock();
    self.unit = UINT32_MAX;
    states_[u] = ok ? UnitState::Published : UnitState::Failed;
    if (ok) {
        // Policy Refs: what a published unit refers to is offered, anchored at
        // this first call's ordinal (start-up units: 0).
        const uint32_t anchor = mainStarted_ && item.requester != kNoRequester ? ++demandOrdinal_ : 0;
        offerRefsLocked(u, anchor, 1);
    }
    if (ok && specLowered_[u]) {
        totals_.specUsed += 1;
        heldBytes_ -= heldBytesOf_[u];
        heldNs_ -= specNsOf_[u];
        heldBytesOf_[u] = 0;
    }
    demanded_[u] = 0;
    --inFlight_;
    stateCv_.notify_all();
    queueCv_.notify_all();   // the held budget may have room again
}

void UnitScheduler::runSpeculative(std::unique_lock<std::mutex> &lock, int number, uint32_t u) {
    Thread &self = *threads_[(size_t)number];
    states_[u] = UnitState::InProgress;
    speculative_[u] = 1;
    ++inFlight_;
    ++speculativeRunning_;
    self.unit = u;
    self.speculative = true;
    self.cancel.store(false, std::memory_order_relaxed);
    lock.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    LowerOutcome outcome;
    try {
        outcome = lower_(u, kNoRequester, LowerReason::Speculative, &self.cancel);
    } catch (const std::bad_alloc &) {
        // Out of memory in a speculative job is a failed speculative lowering
        // (HEAP_103): the unit is lowered again on its first call.
        outcome = LowerOutcome{LowerResult::Failed, 0};
    }
    // Memory admission reads files: refresh it here, without the mutex.
    if (speculation_.refreshAdmission)
        speculation_.refreshAdmission();
    const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    lock.lock();
    self.unit = UINT32_MAX;
    self.speculative = false;
    --speculativeRunning_;
    speculative_[u] = 0;
    totals_.specNs += ns;
    switch (outcome.result) {
    case LowerResult::Lowered:
        totals_.specLowered += 1;
        specLowered_[u] = 1;
        heldBytesOf_[u] = outcome.heldBytes;
        specNsOf_[u] = ns;
        heldBytes_ += outcome.heldBytes;
        heldNs_ += ns;
        totals_.heldPeakBytes = std::max(totals_.heldPeakBytes, heldBytes_);
        // Policy Refs: a held unit's references come next, one level deeper
        // (from the deep graph, when there is one).
        offerRefsLocked(u, anchorOf_[u], depthOf_[u] + 1);
        if (demanded_[u]) {
            // Joined: thread 0 publishes it; the job stays in flight.
            states_[u] = UnitState::InProgress;
            publishQueue_.push_front({u, requester_[u], WorkKind::Publish, true});
        } else {
            states_[u] = UnitState::Held;
            --inFlight_;
        }
        break;
    case LowerResult::Failed:
        totals_.specFailed += 1;
        speculationFailedLocked(u);
        break;
    case LowerResult::Cancelled:
        // Only finishForExit cancels; a first call that joined after it is
        // left waiting, as a first call after finishForExit is.
        totals_.specCancelled += 1;
        states_[u] = UnitState::NotStarted;
        demanded_[u] = 0;
        --inFlight_;
        break;
    }
    stateCv_.notify_all();
    queueCv_.notify_all();
}

void UnitScheduler::speculationFailedLocked(uint32_t u) {
    specFailed_[u] = 1;
    if (demanded_[u]) {
        // Lowered again for the first call that waits, on thread 0.
        states_[u] = UnitState::InProgress;
        demandQueue_.push_front({u, requester_[u], WorkKind::Demand, true});
    } else {
        states_[u] = UnitState::NotStarted;
        --inFlight_;
    }
}

void UnitScheduler::setAfterExitHandler(std::function<void(const char *)> handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    afterExit_ = std::move(handler);
}

namespace {
[[noreturn]] void defaultAfterExit(const char *what) {
    std::fflush(nullptr);
    std::fprintf(stderr, "eco JIT: %s after the JIT stopped for exit\n", what);
    std::fflush(nullptr);
    std::_Exit(125);
}
} // namespace

bool UnitScheduler::runAll(std::span<const uint32_t> units) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (closing_) {
        auto handler = afterExit_;
        lock.unlock();
        if (handler)
            handler("units were asked for");
        defaultAfterExit("units were asked for");
    }
    for (uint32_t u : units)
        if (states_[u] == UnitState::NotStarted && !closing_) {
            states_[u] = UnitState::InProgress;
            demandQueue_.push_back({u, kNoRequester, WorkKind::Demand});
        }
    queueCv_.notify_all();
    stateCv_.wait(lock, [&] {
        for (uint32_t u : units)
            if (states_[u] == UnitState::InProgress || states_[u] == UnitState::NotStarted)
                return false;
        return true;
    });
    for (uint32_t u : units)
        if (states_[u] != UnitState::Published)
            return false;
    return true;
}

void UnitScheduler::demand(uint32_t unit, uint32_t requester) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (states_[unit] == UnitState::Published)
        return;
    if (!closing_) {
        // A first call re-arms speculation (bounded speculation's quiet window),
        // and speculative threads waiting in a quiet spell look again.
        if (mainStarted_) {
            firstCallSeen_ = true;
            lastFirstCall_ = std::chrono::steady_clock::now();
            if (speculation_.policy != SpeculatePolicy::Off)
                queueCv_.notify_all();
        }
        switch (states_[unit]) {
        case UnitState::NotStarted:
            states_[unit] = UnitState::InProgress;
            demanded_[unit] = 1;
            requester_[unit] = requester;
            demandQueue_.push_back({unit, requester, WorkKind::Demand});
            queueCv_.notify_all();
            break;
        case UnitState::Held:
            states_[unit] = UnitState::InProgress;
            demanded_[unit] = 1;
            requester_[unit] = requester;
            publishQueue_.push_back({unit, requester, WorkKind::Publish});
            queueCv_.notify_all();
            break;
        case UnitState::InProgress:
            if (speculative_[unit] && !demanded_[unit]) {
                demanded_[unit] = 1;   // joined: the job's end hands it to thread 0
                joined_[unit] = 1;
                requester_[unit] = requester;
            }
            break;
        default:
            break;
        }
    }
    // After finishForExit began, a unit not in flight for a call is never made:
    // not started, held, or lowered by a speculative job no call joined (which
    // finishForExit cancelled, 06 review S2). JIT code runs after exit began.
    // A Failed unit was reported by its compile thread, which ends the process.
    auto notMadeForACall = [&] {
        const UnitState st = states_[unit];
        return closing_ && (st == UnitState::NotStarted || st == UnitState::Held ||
                            (st == UnitState::InProgress && speculative_[unit] && !demanded_[unit]));
    };
    stateCv_.wait(lock, [&] { return states_[unit] == UnitState::Published || notMadeForACall(); });
    if (states_[unit] != UnitState::Published) {
        auto handler = afterExit_;
        lock.unlock();
        if (handler)
            handler("a function was called");
        defaultAfterExit("a function was called");
    }
}

UnitState UnitScheduler::state(uint32_t unit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return states_[unit];
}

void UnitScheduler::markMainStarted() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mainStarted_ = true;
        mainStartedAt_ = std::chrono::steady_clock::now();
    }
    queueCv_.notify_all();
}

void UnitScheduler::seedSpeculation(std::span<const uint32_t> units) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closing_)
            return;
        for (uint32_t u : units)
            if (u < states_.size())
                seeds_.push_back(u);
    }
    queueCv_.notify_all();
}

SpeculationNote UnitScheduler::speculationNote(uint32_t unit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (joined_[unit])
        return specFailed_[unit] ? SpeculationNote::Failed : SpeculationNote::Joined;
    if (specFailed_[unit])
        return SpeculationNote::Failed;
    if (specLowered_[unit])
        return SpeculationNote::Held;
    return SpeculationNote::None;
}

bool UnitScheduler::mainStarted() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mainStarted_;
}

void UnitScheduler::setPlanTotals(uint64_t functions, uint64_t units, uint64_t ops) {
    std::lock_guard<std::mutex> lock(mutex_);
    totals_.functions = functions;
    totals_.units = units;
    totals_.opsPlanned = ops;
}

void UnitScheduler::recordUnit(uint64_t functions, uint64_t ops, LazyTotals::Duration time) {
    std::lock_guard<std::mutex> lock(mutex_);
    totals_.unitsLowered += 1;
    totals_.functionsLowered += functions;
    totals_.unitTime += time;
    if (mainStarted_) {
        totals_.opsLoweredAfterMain += ops;
    } else {
        totals_.opsLoweredBeforeMain += ops;
        totals_.unitsLoweredBeforeMain += 1;
        totals_.functionsLoweredBeforeMain += functions;
    }
}

void UnitScheduler::recordPause(LazyTotals::Duration pause) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closing_)
        return;
    totals_.pauses += 1;
    totals_.pauseTotal += pause;
    totals_.pauseMax = std::max(totals_.pauseMax, pause);
    if (!mainStarted_) {
        totals_.pausesBeforeMain += 1;
        totals_.pauseTotalBeforeMain += pause;
    }
}

LazyTotals UnitScheduler::totals() const {
    std::lock_guard<std::mutex> lock(mutex_);
    LazyTotals t = totals_;
    t.specUnusedNs = heldNs_;
    return t;
}

ExitWait UnitScheduler::finishForExit() {
    ExitWait w;
    const auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lock(mutex_);
    if (!closing_) {
        w.first = true;
        closing_ = true;
        w.jobsWaited = inFlight_;
        seeds_.clear();
        heap_.clear();
        next_ = (uint32_t)states_.size();
        // Running speculative jobs that no first call waits for stop at their
        // next cancellation point; a joined one finishes and is published.
        for (auto &t : threads_)
            if (t->speculative && t->unit != UINT32_MAX && !demanded_[t->unit])
                t->cancel.store(true, std::memory_order_relaxed);
        refsCancel_.store(true, std::memory_order_relaxed);
        queueCv_.notify_all();
    }
    // On one of this scheduler's compile threads inside its own item (a unit's
    // code exiting through the before-exit hook, 06 review S4) that item cannot
    // end while this waits: wait for every other.
    const unsigned own = tlScheduler == this && tlThreadNumber >= 0 &&
                                 threads_[(size_t)tlThreadNumber]->unit != UINT32_MAX
                             ? 1u
                             : 0u;
    stateCv_.wait(lock, [&] { return inFlight_ <= own; });
    if (w.first) {
        w.heldBytesDropped = heldBytes_;
        w.wait = std::chrono::steady_clock::now() - t0;
        totals_.exitWaitNs =
            (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(w.wait).count();
    }
    return w;
}

void UnitScheduler::absorbFatalOnThisThread(void (*beforePark)(const char *reason),
                                            const char *reason) {
    if (tlScheduler != this || tlThreadNumber < 0)
        return;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        Thread &self = *threads_[(size_t)tlThreadNumber];
        if (!self.speculative || self.unit == UINT32_MAX)
            return;
        // Before anything is published: whoever sees specFatal or the unit's failure sees the
        // thread noted (the crash report lists it as parked). Under the lock, so beforePark must
        // not take it (noteCrashReporterParked only writes this thread's slot).
        if (beforePark)
            beforePark(reason);
        const uint32_t u = self.unit;
        self.unit = UINT32_MAX;
        self.speculative = false;
        self.parked = true;
        --speculativeRunning_;
        speculative_[u] = 0;
        totals_.specFatal += 1;
        speculationFailedLocked(u);
        stateCv_.notify_all();
        queueCv_.notify_all();
    }
    // Parked for ever: LLVM's fatal-error handler must not return, and this
    // thread's stack may hold LLVM state that cannot be unwound.
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(24));
}

} // namespace eco::jit
