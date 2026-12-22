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
#include <signal.h>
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
    // Under mutex_: the job it runs lowers `unit` for a tier-up; it links
    // `unit`'s tier-1 object (compile thread 0); it entered the tier role
    // (enterTierRole ran, or was not owed).
    bool tier = false;
    bool tierLinking = false;
    bool tierEntered = false;
    // Under mutex_: with `tier`, the site whose entry object the job lowers
    // (HEAP_108); UINT32_MAX for a unit's tier job.
    uint32_t entrySite = UINT32_MAX;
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

// Tier jobs, facts builds and tier links in flight, over every scheduler of
// the process (tierWorkInFlightForTest).
std::atomic<unsigned> gTierWorkInFlight{0};

// Blocks every signal on the calling thread except the synchronous ones a
// crash report needs (HEAP_106): a compile thread runs no handler of the
// program's, whatever mask its creator had.
void blockAsynchronousSignals() {
#if !defined(_WIN32)
    sigset_t set;
    sigfillset(&set);
    for (int signo : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGSYS})
        sigdelset(&set, signo);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
#endif
}

} // namespace

const char *tierStateName(TierState s) {
    switch (s) {
    case TierState::Ineligible: return "ineligible";
    case TierState::Cold: return "cold";
    case TierState::Queued: return "queued";
    case TierState::Lowering: return "lowering";
    case TierState::Linking: return "linking";
    case TierState::Hot: return "hot";
    case TierState::Abandoned: return "abandoned";
    case TierState::Cancelled: return "cancelled";
    }
    return "cold";
}

const char *entryStateName(EntryState s) {
    switch (s) {
    case EntryState::None: return "none";
    case EntryState::Queued: return "queued";
    case EntryState::Lowering: return "lowering";
    case EntryState::Linking: return "linking";
    case EntryState::Armed: return "armed";
    case EntryState::Refused: return "refused";
    case EntryState::Failed: return "failed";
    case EntryState::Cancelled: return "cancelled";
    case EntryState::Abandoned: return "abandoned";
    }
    return "none";
}

unsigned UnitScheduler::tierWorkInFlightForTest() {
    return gTierWorkInFlight.load(std::memory_order_relaxed);
}

unsigned effectiveJitThreads(unsigned requested, unsigned cpus) {
    if (requested > 0)
        return std::min(requested, kMaxJitThreads);
    if (cpus == 0)
        cpus = std::thread::hardware_concurrency();
    return std::max(1u, std::min(cpus == 0 ? 1u : cpus, kDefaultJitThreadsCap));
}

UnitScheduler::UnitScheduler(uint32_t units, unsigned threads, size_t stackBytes,
                             const CompileThreadHooks &hooks, Lower lower, Publish publish,
                             SpeculationOptions speculation, TierOptions tier)
    : states_(units, UnitState::NotStarted), hooks_(hooks), lower_(std::move(lower)),
      publish_(std::move(publish)), speculation_(std::move(speculation)),
      speculative_(units, 0), demanded_(units, 0), specFailed_(units, 0), joined_(units, 0),
      specLowered_(units, 0), requester_(units, kNoRequester), heldBytesOf_(units, 0),
      specNsOf_(units, 0), anchorOf_(units, 0), depthOf_(units, 0), tier_(std::move(tier)),
      tierStates_(units, TierState::Ineligible), tierQueuedAt_(units), tierLowBar_(units, 0) {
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
    // Tiering: k is at most the threads above the speculative ones; with none
    // of those a speculative thread lowers tier jobs (the fallback), and
    // without one of either nothing could.
    if (tier_.policy != TierPolicy::On || !tier_.lower || !tier_.publish)
        tier_.policy = TierPolicy::Off;
    tier_.threads = std::min(tier_.threads, threads - 1 - speculation_.speculativeThreads);
    if (tier_.threads > 0)
        tier_.fallback = false;
    else if (speculation_.speculativeThreads == 0)
        tier_.policy = TierPolicy::Off;
    else
        tier_.fallback = true;
    if (tier_.sync)
        tier_.forced = true;
    tier_.eligible.resize(units, 0);
    if (!tier_.select.empty())
        tier_.select.resize(units, 0);
    for (uint32_t u = 0; u < units; ++u)
        if (tier_.eligible[u])
            tierStates_[u] = TierState::Cold;
    tierPrepared_ = !tier_.prepare;
    if (tier_.policy == TierPolicy::On && tier_.lowerEntry && tier_.publishEntry)
        entryStates_.assign(tier_.entrySites, EntryState::None);
    totals_.tierThreads =
        tier_.policy != TierPolicy::On ? 0 : (uint16_t)(tier_.fallback ? 1u : tier_.threads);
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
    // Tier jobs and the facts build count too (HEAP_106): with tiering off
    // this is the speculative jobs alone.
    if (speculation_.admit && !speculation_.admit(backgroundRunning()))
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
    blockAsynchronousSignals();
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
        // Parts of a start-up job (runPartsBeforeMain), before main only.
        if (!mainStarted_ && runOnePart(lock))
            continue;
        // Compile thread 0 alone links tier objects, one at a time and only
        // when no demand or publish item is queued, at its normal priority
        // (HEAP_106): a first call waits for at most one tier link.
        // An entry object first (HEAP_108): an activation runs tier-0 code
        // until it is armed.
        if (number == 0 && !entryLinkQueue_.empty() && !closing_) {
            runEntryLink(lock);
            continue;
        }
        if (number == 0 && !tierLinkQueue_.empty() && !closing_) {
            runTierLink(lock);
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
            // The fallback (no tier thread exists): when speculation has no
            // job this thread may take now (none left, quiet, or held back by
            // a budget, which can last for the rest of the run), it lowers
            // tier jobs, one at a time.
            if (tier_.fallback && tierTurn(lock, number, /*limit=*/1, /*enterRole=*/false))
                continue;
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
        } else if (tierRole(number)) {
            // A tier thread lowers its priority only when it never serves a
            // first call: with speculative threads (then only thread 0 does).
            if (tierTurn(lock, number, tier_.threads,
                         /*enterRole=*/speculation_.speculativeThreads > 0))
                continue;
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
    // Sync mode: the unit's tier-1 object is lowered and linked here, before
    // the unit is Published and its first call released.
    if (ok && tier_.sync && mainStarted_ && tierOn() && !closing_ && tierCandidate(u))
        runTierSync(lock, u);
    self.unit = UINT32_MAX;
    states_[u] = ok ? UnitState::Published : UnitState::Failed;
    // Forced mode: hot at its publication.
    if (ok && tier_.forced && !tier_.sync && mainStarted_ && tierOn() && !closing_ &&
        tierCandidate(u))
        queueTierLocked(u);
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

bool UnitScheduler::runOnePart(std::unique_lock<std::mutex> &lock) {
    if (!parts_ || parts_->next >= parts_->count)
        return false;
    Parts &job = *parts_;
    const uint32_t k = job.next++;
    lock.unlock();
    (*job.part)(k);
    lock.lock();
    ++job.done;
    stateCv_.notify_all();
    return true;
}

bool UnitScheduler::runPartsBeforeMain(uint32_t count, const std::function<void(uint32_t)> &part) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (mainStarted_ || closing_ || parts_)
        return false;
    Parts job;
    job.part = &part;
    job.count = count;
    parts_ = &job;
    queueCv_.notify_all();
    while (runOnePart(lock)) {
    }
    stateCv_.wait(lock, [&] { return job.done == job.count; });
    parts_ = nullptr;
    return true;
}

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
    std::unique_lock<std::mutex> lock(mutex_);
    mainStarted_ = true;
    mainStartedAt_ = std::chrono::steady_clock::now();
    totals_.tierPolicy = tierOn() ? 1 : 0;
    // Forced mode: the units published before main are hot now, in id order.
    std::vector<uint32_t> queued;
    if (tierOn() && tier_.forced && !closing_)
        for (uint32_t u = 0; u < states_.size(); ++u)
            if (states_[u] == UnitState::Published && tierCandidate(u)) {
                queueTierLocked(u);
                queued.push_back(u);
            }
    queueCv_.notify_all();
    // Sync mode: main starts only once each of them is at tier 1 or will
    // never be.
    if (tier_.sync && !queued.empty())
        stateCv_.wait(lock, [&] {
            if (closing_)
                return true;
            for (uint32_t u : queued) {
                const TierState s = tierStates_[u];
                if (s != TierState::Hot && s != TierState::Abandoned && s != TierState::Cancelled)
                    return false;
            }
            return true;
        });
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
        // Tier work (HEAP_106): queued units stay Queued and never run;
        // lowered objects thread 0 has not taken are dropped; jobs that are
        // lowering and the facts build stop at their next cancellation point;
        // a tier link in progress finishes.
        w.tierJobsWaited = tierRunning_ + tierLinking_ + (tierPreparing_ ? 1u : 0u);
        closingAt_ = t0;
        tierExitPending_ = tierBusy();
        tierQueue_.clear();
        tierLowQueue_.clear();
        unparkLocked(Unpark::Drop);   // U21: parked units stay Queued, as queued ones do
        prepareEarly_ = false;
        for (uint32_t u : tierLinkQueue_) {
            tierStates_[u] = TierState::Cancelled;
            totals_.tierCancelled += 1;
            if (tier_.dropped)
                tier_.dropped(u, TierState::Cancelled);
        }
        tierLinkQueue_.clear();
        // Entry jobs (HEAP_108): queued and lowered-not-linked ones end
        // Cancelled; running ones get their cancel flag below.
        for (const EntryJob &job : entryQueue_)
            dropEntryLocked(job, EntryState::Cancelled);
        for (const EntryJob &job : entryLinkQueue_)
            dropEntryLocked(job, EntryState::Cancelled);
        entryQueue_.clear();
        entryLinkQueue_.clear();
        for (auto &t : threads_)
            if (t->tier && t->unit != UINT32_MAX)
                t->cancel.store(true, std::memory_order_relaxed);
        tierPrepareCancel_.store(true, std::memory_order_relaxed);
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
        // Only a job that lowers and holds no link lock: a speculative job or
        // a tier job. Never thread 0's tier link, nor a demand item.
        if ((!self.speculative && !self.tier) || self.unit == UINT32_MAX)
            return;
        // Before anything is published: whoever sees specFatal or the unit's failure sees the
        // thread noted (the crash report lists it as parked). Under the lock, so beforePark must
        // not take it (noteCrashReporterParked only writes this thread's slot).
        if (beforePark)
            beforePark(reason);
        const uint32_t u = self.unit;
        self.unit = UINT32_MAX;
        self.parked = true;
        if (self.tier && self.entrySite != UINT32_MAX) {
            // An entry job (HEAP_108): the entry fails; the unit stays Hot.
            const uint32_t site = self.entrySite;
            self.entrySite = UINT32_MAX;
            self.tier = false;
            --tierRunning_;
            --inFlight_;
            gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
            entryStates_[site] = EntryState::Failed;
            totals_.tierLoopFailed += 1;
            if (tier_.droppedEntry)
                tier_.droppedEntry(u, site, EntryState::Failed);
            tierWorkEndedLocked();
        } else if (self.tier) {
            // The unit stays at tier 0; another tier thread takes this one's
            // place (tierRole counts unparked threads).
            self.tier = false;
            --tierRunning_;
            --inFlight_;
            gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
            tierStates_[u] = TierState::Abandoned;
            totals_.tierAbandoned += 1;
            tierWorkEndedLocked();
        } else {
            self.speculative = false;
            --speculativeRunning_;
            speculative_[u] = 0;
            totals_.specFatal += 1;
            speculationFailedLocked(u);
        }
        stateCv_.notify_all();
        queueCv_.notify_all();
    }
    // Parked for ever: LLVM's fatal-error handler must not return, and this
    // thread's stack may hold LLVM state that cannot be unwound.
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(24));
}

// --- Tiering (HEAP_106) ---

TierState UnitScheduler::tierState(uint32_t unit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unit < tierStates_.size() ? tierStates_[unit] : TierState::Ineligible;
}

bool UnitScheduler::tieringRunning() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tierOn();
}

bool UnitScheduler::tierRole(int number) const {
    if (!mainStarted_ || !tierOn() || tier_.threads == 0)
        return false;
    const int first = (int)speculation_.speculativeThreads + 1;
    if (number < first || threads_[(size_t)number]->parked)
        return false;
    // The first k unparked threads above the speculative ones: a thread parked
    // after an absorbed fatal error is replaced by the next one.
    unsigned before = 0;
    for (int n = first; n < number; ++n)
        before += threads_[(size_t)n]->parked ? 0 : 1;
    return before < tier_.threads;
}

bool UnitScheduler::tierCandidate(uint32_t unit) const {
    return unit < tierStates_.size() && tierStates_[unit] == TierState::Cold &&
           (tier_.select.empty() || tier_.select[unit]);
}

void UnitScheduler::queueTierLocked(uint32_t unit, bool lowBar) {
    tierStates_[unit] = TierState::Queued;
    tierQueuedAt_[unit] = std::chrono::steady_clock::now();
    tierLowBar_[unit] = lowBar ? 1 : 0;
    if (lowBar) {
        tierLowQueue_.push_back(unit);
        totals_.tierLowBarQueued += 1;
    } else {
        tierQueue_.push_back(unit);
    }
    totals_.tierQueued += 1;
}

void UnitScheduler::profileJoined(bool prepareEarly) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!tierOn() || closing_)
            return;
        prepareEarly_ = prepareEarly;
    }
    queueCv_.notify_all();
}

bool UnitScheduler::requestTierUp(uint32_t unit, bool lowBar) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (unit >= states_.size() || !tierOn() || closing_ || !mainStarted_ || tier_.sync ||
            !tier_.select.empty())
            return false;
        if (states_[unit] != UnitState::Published || tierStates_[unit] != TierState::Cold)
            return false;
        queueTierLocked(unit, lowBar);
    }
    queueCv_.notify_all();
    return true;
}

bool UnitScheduler::abandonTier(uint32_t unit) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (unit >= tierStates_.size() || tierStates_[unit] != TierState::Cold)
        return false;
    tierStates_[unit] = TierState::Abandoned;
    totals_.tierAbandoned += 1;
    return true;
}

void UnitScheduler::stopTieringLocked() {
    if (tierStopped_)
        return;
    tierStopped_ = true;
    for (const EntryJob &job : entryQueue_)
        dropEntryLocked(job, EntryState::Abandoned);
    for (const EntryJob &job : entryLinkQueue_)
        dropEntryLocked(job, EntryState::Abandoned);
    entryQueue_.clear();
    entryLinkQueue_.clear();
    for (const std::deque<uint32_t> *q : {&tierQueue_, &tierLowQueue_})
        for (uint32_t u : *q) {
            tierStates_[u] = TierState::Abandoned;
            totals_.tierAbandoned += 1;
        }
    tierQueue_.clear();
    tierLowQueue_.clear();
    unparkLocked(Unpark::Abandon);
    prepareEarly_ = false;
    for (uint32_t u : tierLinkQueue_) {
        tierStates_[u] = TierState::Abandoned;
        totals_.tierAbandoned += 1;
        if (tier_.dropped)
            tier_.dropped(u, TierState::Abandoned);
    }
    tierLinkQueue_.clear();
}

void UnitScheduler::stopTiering() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopTieringLocked();
    }
    stateCv_.notify_all();
    queueCv_.notify_all();
}

bool UnitScheduler::waitTierIdle(std::chrono::steady_clock::duration limit) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (tier_.policy != TierPolicy::On)
        return true;
    return stateCv_.wait_for(lock, limit, [&] {
        return !tierBusy() && (tierStopped_ || closing_ ||
                               (tierQueue_.empty() && tierLowQueue_.empty() && tierLinkQueue_.empty() &&
                                entryQueue_.empty() && entryLinkQueue_.empty() && tierParked_.empty()));
    });
}

void UnitScheduler::tierWorkEndedLocked() {
    if (closing_ && tierExitPending_ && !tierBusy()) {
        tierExitPending_ = false;
        totals_.tierExitWaitNs = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - closingAt_)
                                     .count();
    }
}

bool UnitScheduler::wantTierPrepare(bool &budgetBound) const {
    budgetBound = false;
    // An entry job needs the split facts too (HEAP_108).
    // The run profile's early facts (Design 7): wanted from the join on, with empty queues.
    if (tierPrepared_ || tierPreparing_ || (!tierWorkQueuedLocked() && !prepareEarly_))
        return false;
    // U21: the facts need the module, and their build would wait for it holding this thread.
    if (!const_cast<UnitScheduler *>(this)->moduleThereLocked())
        return false;
    if (tier_.admit && !tier_.admit(backgroundRunning(), kTierFactsBytes)) {
        budgetBound = true;
        return false;
    }
    return true;
}

void UnitScheduler::runTierPrepare(std::unique_lock<std::mutex> &lock) {
    // Work in flight: finishForExit cancels it and waits for it.
    tierPreparing_ = true;
    ++inFlight_;
    gTierWorkInFlight.fetch_add(1, std::memory_order_relaxed);
    lock.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    try {
        ok = tier_.prepare(tierPrepareCancel_);
    } catch (const std::bad_alloc &) {
        ok = false;
    }
    if (tier_.refreshAdmission)
        tier_.refreshAdmission();
    const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    lock.lock();
    tierPreparing_ = false;
    --inFlight_;
    gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
    totals_.tierFactsNs += ns;
    if (ok) {
        tierPrepared_ = true;
        unparkLocked(Unpark::Requeue);   // U21: the parked units are lowered now
    } else if (!closing_)
        stopTieringLocked();   // tier 0 for the rest of the run
    tierWorkEndedLocked();
    stateCv_.notify_all();
    queueCv_.notify_all();
}

bool UnitScheduler::takeTier(uint32_t &unit, bool &budgetBound, unsigned limit) {
    budgetBound = false;
    // Before the facts are prepared only a job `lookup` can serve is taken (U21).
    if ((!tierPrepared_ && !tier_.lookup) || (tierQueue_.empty() && tierLowQueue_.empty()) ||
        tierRunning_ >= limit)
        return false;
    if (tier_.admit && !tier_.admit(backgroundRunning(), kTierJobBytes)) {
        budgetBound = true;
        return false;
    }
    // Class A (full-bar verdicts) before class B (low-bar verdicts, JitRunProfile); each FIFO by
    // the time the unit became hot.
    std::deque<uint32_t> &q = !tierQueue_.empty() ? tierQueue_ : tierLowQueue_;
    unit = q.front();
    q.pop_front();
    return true;
}

bool UnitScheduler::tierTurn(std::unique_lock<std::mutex> &lock, int number, unsigned limit,
                             bool enterRole) {
    // With nothing queued a tier thread still builds the facts when the run profile asked for
    // them early (Design 7, "fix B" in profiled runs only).
    const bool early = prepareEarly_ && !tierPrepared_ && !tierPreparing_ && !tierStopped_;
    if (!mainStarted_ || !tierOn() || closing_ || (!tierWorkQueuedLocked() && !early))
        return false;
    Thread &self = *threads_[(size_t)number];
    if (!self.tierEntered) {
        self.tierEntered = true;
        if (enterRole && tier_.enterTierRole) {
            lock.unlock();
            tier_.enterTierRole();
            lock.lock();
            return true;
        }
    }
    bool budgetBound = false;
    if (wantTierPrepare(budgetBound)) {
        runTierPrepare(lock);
        return true;
    }
    // Entry jobs before unit jobs (HEAP_108).
    EntryJob job;
    if (!budgetBound && takeEntry(job, budgetBound, limit)) {
        runEntry(lock, number, job);
        return true;
    }
    uint32_t unit = 0;
    if (!budgetBound && takeTier(unit, budgetBound, limit)) {
        runTier(lock, number, unit);
        return true;
    }
    // Held back only by memory admission: look again after 50 ms, as
    // speculation does.
    if (budgetBound) {
        if (tier_.refreshAdmission) {
            lock.unlock();
            tier_.refreshAdmission();
            lock.lock();
        }
        queueCv_.wait_for(lock, std::chrono::milliseconds(50));
        return true;
    }
    // U21: tier work waits for the module, whose load sends no notification: look again soon.
    if (!tierPrepared_ && !tierPreparing_ && !moduleThereLocked()) {
        queueCv_.wait_for(lock, std::chrono::milliseconds(kTierModulePollMs));
        return true;
    }
    return false;
}

bool UnitScheduler::moduleThereLocked() {
    if (!moduleSeen_ && (!tier_.moduleReady || tier_.moduleReady()))
        moduleSeen_ = true;
    return moduleSeen_;
}

void UnitScheduler::unparkLocked(Unpark how) {
    if (tierParked_.empty())
        return;
    const auto now = std::chrono::steady_clock::now();
    for (const auto &[u, at] : tierParked_) {
        const uint64_t ns =
            (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now - at).count();
        totals_.tierParkedNs += ns;
        totals_.tierParkedMaxNs = std::max(totals_.tierParkedMaxNs, ns);
        if (how == Unpark::Abandon) {
            tierStates_[u] = TierState::Abandoned;
            totals_.tierAbandoned += 1;
        }
    }
    if (how == Unpark::Requeue) {
        // Latest first to the front: the queues' fronts end in the order the units became hot.
        std::vector<uint32_t> units;
        for (const auto &p : tierParked_)
            units.push_back(p.first);
        std::sort(units.begin(), units.end(),
                  [&](uint32_t a, uint32_t b) { return tierQueuedAt_[a] > tierQueuedAt_[b]; });
        for (uint32_t u : units)
            (tierLowBar_[u] ? tierLowQueue_ : tierQueue_).push_front(u);
    }
    tierParked_.clear();
}

void UnitScheduler::runTier(std::unique_lock<std::mutex> &lock, int number, uint32_t u) {
    Thread &self = *threads_[(size_t)number];
    tierStates_[u] = TierState::Lowering;
    ++inFlight_;
    ++tierRunning_;
    gTierWorkInFlight.fetch_add(1, std::memory_order_relaxed);
    self.unit = u;
    self.tier = true;
    self.cancel.store(false, std::memory_order_relaxed);
    const auto queuedAt = tierQueuedAt_[u];
    // U21: taken before the facts are prepared, the job only looks its unit up.
    const bool lookupOnly = !tierPrepared_;
    lock.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    TierLowerResult r;
    try {
        r = lookupOnly ? tier_.lookup(u, queuedAt, &self.cancel) : tier_.lower(u, queuedAt, &self.cancel);
    } catch (const std::bad_alloc &) {
        r = TierLowerResult::Abandoned;   // no link was begun: tier 0 stays
    }
    if (r == TierLowerResult::Deferred && !lookupOnly)
        r = TierLowerResult::Abandoned;   // `lower` never defers
    if (tier_.refreshAdmission)
        tier_.refreshAdmission();
    const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    lock.lock();
    self.unit = UINT32_MAX;
    self.tier = false;
    --tierRunning_;
    --inFlight_;
    gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
    totals_.tierNs += ns;
    if (lookupOnly) {
        totals_.tierLookups += 1;
        totals_.tierLookupHits += r == TierLowerResult::Lowered ? 1 : 0;
    }
    switch (r) {
    case TierLowerResult::Deferred:
        // U21: the unit needs the facts. At the exit it stays Queued and never runs, after a stop
        // it is Abandoned, once the facts are prepared it goes back to its queue's front, and
        // before that it is parked, holding no thread.
        totals_.tierParked += 1;
        if (closing_) {
            tierStates_[u] = TierState::Queued;
        } else if (tierStopped_) {
            tierStates_[u] = TierState::Abandoned;
            totals_.tierAbandoned += 1;
        } else {
            tierStates_[u] = TierState::Queued;
            tierParked_.push_back({u, std::chrono::steady_clock::now()});
            if (tierPrepared_)
                unparkLocked(Unpark::Requeue);
        }
        break;
    case TierLowerResult::Lowered:
        totals_.tierLowered += 1;
        if (closing_ || tierStopped_) {
            // Nobody will link it: at exit Cancelled, after a stop Abandoned.
            const TierState s = closing_ ? TierState::Cancelled : TierState::Abandoned;
            tierStates_[u] = s;
            (closing_ ? totals_.tierCancelled : totals_.tierAbandoned) += 1;
            if (tier_.dropped)
                tier_.dropped(u, s);
        } else {
            tierStates_[u] = TierState::Linking;
            tierLinkQueue_.push_back(u);   // compile thread 0 links it
        }
        break;
    case TierLowerResult::Abandoned:
        tierStates_[u] = TierState::Abandoned;
        totals_.tierAbandoned += 1;
        break;
    case TierLowerResult::Cancelled:
        tierStates_[u] = TierState::Cancelled;
        totals_.tierCancelled += 1;
        break;
    }
    tierWorkEndedLocked();
    stateCv_.notify_all();
    queueCv_.notify_all();
}

void UnitScheduler::runTierLink(std::unique_lock<std::mutex> &lock) {
    Thread &self = *threads_[(size_t)tlThreadNumber];
    const uint32_t u = tierLinkQueue_.front();
    tierLinkQueue_.pop_front();
    ++inFlight_;
    ++tierLinking_;
    gTierWorkInFlight.fetch_add(1, std::memory_order_relaxed);
    self.unit = u;
    self.tierLinking = true;
    lock.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = tier_.publish(u);
    const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    lock.lock();
    self.unit = UINT32_MAX;
    self.tierLinking = false;
    --tierLinking_;
    --inFlight_;
    gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
    totals_.tierNs += ns;
    tierStates_[u] = ok ? TierState::Hot : TierState::Abandoned;
    (ok ? totals_.tierPublished : totals_.tierAbandoned) += 1;
    tierWorkEndedLocked();
    stateCv_.notify_all();
    queueCv_.notify_all();
}

void UnitScheduler::runTierSync(std::unique_lock<std::mutex> &lock, uint32_t u) {
    // The demand item of `u` is in flight on this thread; this is part of it.
    tierStates_[u] = TierState::Lowering;
    tierQueuedAt_[u] = std::chrono::steady_clock::now();
    totals_.tierQueued += 1;
    const auto queuedAt = tierQueuedAt_[u];
    ++tierLinking_;
    gTierWorkInFlight.fetch_add(1, std::memory_order_relaxed);
    // What every tier job needs, once: built here, or awaited when another
    // thread builds it. No memory admission: the mutator waits for this.
    while (!tierPrepared_ && tierOn() && !closing_) {
        if (tierPreparing_) {
            stateCv_.wait(lock);
            continue;
        }
        runTierPrepare(lock);
    }
    TierLowerResult r = TierLowerResult::Abandoned;
    bool ok = false;
    uint64_t ns = 0;
    if (tierPrepared_ && tierOn() && !closing_) {
        lock.unlock();
        const auto t0 = std::chrono::steady_clock::now();
        try {
            r = tier_.lower(u, queuedAt, nullptr);
        } catch (const std::bad_alloc &) {
            r = TierLowerResult::Abandoned;
        }
        ok = r == TierLowerResult::Lowered && tier_.publish(u);
        ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                 std::chrono::steady_clock::now() - t0)
                 .count();
        lock.lock();
    }
    --tierLinking_;
    gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
    totals_.tierNs += ns;
    if (r == TierLowerResult::Lowered)
        totals_.tierLowered += 1;
    tierStates_[u] = ok ? TierState::Hot : TierState::Abandoned;
    (ok ? totals_.tierPublished : totals_.tierAbandoned) += 1;
    tierWorkEndedLocked();
}

// --- Lazy loop entries (HEAP_108) ---

EntryState UnitScheduler::entryState(uint32_t site) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return site < entryStates_.size() ? entryStates_[site] : EntryState::None;
}

bool UnitScheduler::requestLoopEntry(uint32_t unit, uint32_t site) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Not the unit's tier state: a want is stored inside the unit's
        // publication, before the unit is marked Hot here, and a request can
        // be seen before that; the engine checks the unit itself.
        if (site >= entryStates_.size() || unit >= tierStates_.size() ||
            entryStates_[site] != EntryState::None || !mainStarted_)
            return false;
        if (closing_ || !tierOn()) {
            // Seen after the exit began or tiering stopped: it ends here.
            dropEntryLocked({unit, site, {}}, closing_ ? EntryState::Cancelled : EntryState::Abandoned);
            return false;
        }
        entryStates_[site] = EntryState::Queued;
        entryQueue_.push_back({unit, site, std::chrono::steady_clock::now()});
        totals_.tierLoopQueued += 1;
    }
    queueCv_.notify_all();
    return true;
}

void UnitScheduler::dropEntryLocked(const EntryJob &job, EntryState state) {
    entryStates_[job.site] = state;
    (state == EntryState::Cancelled ? totals_.tierLoopCancelled : totals_.tierLoopAbandoned) += 1;
    if (tier_.droppedEntry)
        tier_.droppedEntry(job.unit, job.site, state);
}

bool UnitScheduler::takeEntry(EntryJob &job, bool &budgetBound, unsigned limit) {
    budgetBound = false;
    if (entryQueue_.empty() || !tierPrepared_ || tierRunning_ >= limit)
        return false;
    if (tier_.admit && !tier_.admit(backgroundRunning(), kTierJobBytes)) {
        budgetBound = true;
        return false;
    }
    job = entryQueue_.front();   // FIFO by the time the request was seen
    entryQueue_.pop_front();
    return true;
}

void UnitScheduler::runEntry(std::unique_lock<std::mutex> &lock, int number, const EntryJob &job) {
    Thread &self = *threads_[(size_t)number];
    entryStates_[job.site] = EntryState::Lowering;
    ++inFlight_;
    ++tierRunning_;
    gTierWorkInFlight.fetch_add(1, std::memory_order_relaxed);
    self.unit = job.unit;
    self.tier = true;
    self.entrySite = job.site;
    self.cancel.store(false, std::memory_order_relaxed);
    lock.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    TierLowerResult r;
    try {
        r = tier_.lowerEntry(job.unit, job.site, job.queuedAt, &self.cancel);
    } catch (const std::bad_alloc &) {
        r = TierLowerResult::Abandoned;   // no link was begun
    }
    if (tier_.refreshAdmission)
        tier_.refreshAdmission();
    const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    lock.lock();
    self.unit = UINT32_MAX;
    self.tier = false;
    self.entrySite = UINT32_MAX;
    --tierRunning_;
    --inFlight_;
    gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
    totals_.tierLoopNs += ns;
    switch (r) {
    case TierLowerResult::Lowered:
        totals_.tierLoopLowered += 1;
        if (closing_ || tierStopped_)
            dropEntryLocked(job, closing_ ? EntryState::Cancelled : EntryState::Abandoned);
        else {
            entryStates_[job.site] = EntryState::Linking;
            entryLinkQueue_.push_back(job);   // compile thread 0 links it
        }
        break;
    case TierLowerResult::Abandoned:
    case TierLowerResult::Deferred:   // `lowerEntry` never defers
        entryStates_[job.site] = EntryState::Failed;
        totals_.tierLoopFailed += 1;
        break;
    case TierLowerResult::Cancelled:
        entryStates_[job.site] = EntryState::Cancelled;
        totals_.tierLoopCancelled += 1;
        break;
    }
    tierWorkEndedLocked();
    stateCv_.notify_all();
    queueCv_.notify_all();
}

void UnitScheduler::runEntryLink(std::unique_lock<std::mutex> &lock) {
    Thread &self = *threads_[(size_t)tlThreadNumber];
    const EntryJob job = entryLinkQueue_.front();
    entryLinkQueue_.pop_front();
    ++inFlight_;
    ++tierLinking_;
    gTierWorkInFlight.fetch_add(1, std::memory_order_relaxed);
    self.unit = job.unit;
    self.tierLinking = true;
    lock.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    EntryState end = EntryState::Failed;
    try {
        end = tier_.publishEntry(job.unit, job.site);
    } catch (const std::bad_alloc &) {
        end = EntryState::Failed;   // before the link began (the engine ends the run after)
    }
    if (end != EntryState::Armed && end != EntryState::Refused)
        end = EntryState::Failed;
    const auto t1 = std::chrono::steady_clock::now();
    const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
    lock.lock();
    self.unit = UINT32_MAX;
    self.tierLinking = false;
    --tierLinking_;
    --inFlight_;
    gTierWorkInFlight.fetch_sub(1, std::memory_order_relaxed);
    totals_.tierLoopNs += ns;
    entryStates_[job.site] = end;
    if (end == EntryState::Armed) {
        totals_.tierLoopArmed += 1;
        const uint64_t latency =
            (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - job.queuedAt).count();
        totals_.tierLoopLatencyNsSum += latency;
        totals_.tierLoopLatencyNsMax = std::max(totals_.tierLoopLatencyNsMax, latency);
    } else {
        (end == EntryState::Refused ? totals_.tierLoopRefused : totals_.tierLoopFailed) += 1;
    }
    tierWorkEndedLocked();
    stateCv_.notify_all();
    queueCv_.notify_all();
}

} // namespace eco::jit

