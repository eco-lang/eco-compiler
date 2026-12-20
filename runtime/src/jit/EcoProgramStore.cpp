//===- EcoProgramStore.cpp - The program-item serialiser -------------------===//
//
// See EcoProgramStore.h.
//
//===----------------------------------------------------------------------===//

#include "EcoProgramStore.h"

#include "EcoLazyEngine.h"
#include "EcoProgramItems.h"
#include "EcoSpeculation.h"
#include "EcoSplit.h"
#include "EcoUnitPlan.h"

#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <csignal>

#if !defined(_WIN32)
#include <pthread.h>
#endif

namespace eco::jit {

namespace {

thread_local ProgramStore *tlStore = nullptr;

// As a compile thread (HEAP_106): no handler of the program's runs here.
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

/**
 * The module item's output: the cache's sink (the temporary file, R-B36), with the test holds
 * inside the write.
 */
class ProgramStore::HoldStream final : public llvm::raw_ostream {
public:
    HoldStream(ProgramItemSink &sink, ProgramStore &store) : sink_(sink), store_(store) {
        SetBufferSize(1 << 16);
    }
    ~HoldStream() override { flush(); }

private:
    void write_impl(const char *ptr, size_t size) override {
        sink_.write(ptr, size);
        pos_ += size;
        if (held_ || pos_ < 4096)
            return;
        held_ = true;
        switch (store_.job_.hold) {
        case ProgramStoreHold::InModuleWrite: {
            // Until exit is asked; then the write runs to its end, which exit waits for (U15).
            std::unique_lock<std::mutex> lock(store_.mu_);
            store_.cv_.wait(lock, [&] { return store_.exiting_; });
            break;
        }
        case ProgramStoreHold::FatalInModuleWrite:
            llvm::report_bad_alloc_error("eco-run test: the program-item serialiser's allocation "
                                         "failed (ECO_RUN_TIER_TEST_HOLD=serialise-fatal)");
        default:
            break;
        }
    }
    uint64_t current_pos() const override { return pos_; }

    ProgramItemSink &sink_;
    uint64_t pos_ = 0;
    ProgramStore &store_;
    bool held_ = false;
};

std::unique_ptr<ProgramStore> ProgramStore::start(ProgramStoreJob job) {
    if (!job.cache || !(job.storeModule || job.storePlan || job.storeFacts || job.storeExterns ||
                        job.manifest))
        return nullptr;
    std::unique_ptr<ProgramStore> store(new ProgramStore(std::move(job)));
    ProgramStore *self = store.get();
    store->thread_ = std::thread([self] { self->run(); });
    return store;
}

ProgramStore::ProgramStore(ProgramStoreJob job) : job_(std::move(job)) {
    wanted_ = (job_.storeModule ? 1 : 0) + (job_.storePlan ? 1 : 0) + (job_.storeFacts ? 1 : 0) +
              (job_.storeExterns ? 1 : 0);
}

ProgramStore::~ProgramStore() {
    stopForExit();
    if (!thread_.joinable())
        return;
    bool isParked;
    {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] { return phase_ == Phase::Done || phase_ == Phase::Parked; });
        isParked = phase_ == Phase::Parked;
    }
    if (isParked)
        thread_.detach();   // parked for ever; it touches nothing of this object again
    else
        thread_.join();
}

unsigned ProgramStore::stopForExit() {
    std::unique_lock<std::mutex> lock(mu_);
    exiting_ = true;
    cv_.notify_all();
    cv_.wait(lock, [&] { return phase_ != Phase::ModuleWrite; });
    return wanted_ - handed_;
}

void ProgramStore::settle() {
    std::unique_lock<std::mutex> lock(mu_);
    settling_ = true;
    cv_.notify_all();
    cv_.wait(lock, [&] { return phase_ == Phase::Done || phase_ == Phase::Parked; });
}

unsigned ProgramStore::manifestStores() const {
    std::lock_guard<std::mutex> lock(mu_);
    return manifestStores_;
}

unsigned ProgramStore::handed() const {
    std::lock_guard<std::mutex> lock(mu_);
    return handed_;
}

unsigned ProgramStore::wanted() const {
    std::lock_guard<std::mutex> lock(mu_);
    return wanted_;
}

void ProgramStore::offerTierFacts(std::string bytes) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (exiting_ || tierFactsOffered_ || phase_ == Phase::Done || phase_ == Phase::Parked)
            return;
        tierFacts_ = std::move(bytes);
        tierFactsOffered_ = true;
        ++wanted_;
    }
    cv_.notify_all();
}

bool ProgramStore::parked() const {
    std::lock_guard<std::mutex> lock(mu_);
    return phase_ == Phase::Parked;
}

bool ProgramStore::exiting() {
    std::lock_guard<std::mutex> lock(mu_);
    return exiting_;
}

void ProgramStore::parkThisThread(const char *reason, void (*beforePark)(const char *reason)) {
    if (tlStore)
        tlStore->park(reason, beforePark);
}

void ProgramStore::park(const char *reason, void (*beforePark)(const char *reason)) {
    if (beforePark)
        beforePark(reason);
    {
        // Nothing more is stored, and exit never waits for a parked thread.
        std::lock_guard<std::mutex> lock(mu_);
        phase_ = Phase::Parked;
    }
    cv_.notify_all();
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(1));
}

void ProgramStore::run() {
    blockAsynchronousSignals();
    setSpeculativePriority();
    if (job_.hooks.threadStarted)
        job_.hooks.threadStarted();
    tlStore = this;
    setThreadFatalPark(&ProgramStore::parkThisThread);
    auto finish = [&] {
        setThreadFatalPark(nullptr);
        tlStore = nullptr;
        if (job_.hooks.threadEnding)
            job_.hooks.threadEnding();
        {
            std::lock_guard<std::mutex> lock(mu_);
            phase_ = Phase::Done;
        }
        cv_.notify_all();
    };
    auto handOver = [&](ProgramItem item, std::string bytes) {
        job_.cache->store(job_.key, item, job_.setId, std::move(bytes));
        std::lock_guard<std::mutex> lock(mu_);
        ++handed_;
    };

    Digest setId = job_.setId;
    if (job_.storeModule) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (exiting_) {
                phase_ = Phase::Done;   // `finish` below
            } else {
                phase_ = Phase::ModuleWrite;
            }
        }
        if (exiting()) {
            finish();
            return;
        }
        // Straight into the cache's temporary file (R-B36): no copy of the item in memory.
        std::unique_ptr<ProgramItemSink> sink = job_.cache->streamModule(job_.key);
        bool written = false;
        if (sink) {
            HoldStream os(*sink, *this);
            llvm::Error err = writeProgramModule(job_.module, os, ProgramModuleFormat::Bytecode);
            written = !err;
            llvm::consumeError(std::move(err));
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            phase_ = Phase::Items;
        }
        cv_.notify_all();
        std::optional<Digest> id;
        if (written && !exiting())
            id = sink->commit();   // else the sink removes the file
        sink.reset();
        if (!id) {
            finish();
            return;
        }
        setId = *id;
        job_.setId = setId;
        {
            std::lock_guard<std::mutex> lock(mu_);
            ++handed_;
        }
    } else {
        std::lock_guard<std::mutex> lock(mu_);
        phase_ = Phase::Items;
    }
    if (job_.hold == ProgramStoreHold::BetweenItems) {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] { return exiting_; });
    }
    if (job_.storePlan && !exiting())
        handOver(ProgramItem::Plan, encodeUnitPlan(*job_.plan));
    if (job_.storeFacts && job_.facts && !exiting())
        handOver(ProgramItem::Facts, encodeSplitFacts(*job_.facts));
    if (job_.storeExterns && !exiting())
        handOver(ProgramItem::Externs, encodeExternNames(job_.externs));
    // The manifest (A4): rewritten while it changes, at most once a second, until exit or settle.
    // Encoded from plain memory, so nothing waits for it at exit. The tier facts (S9) when a tier
    // thread offers them.
    {
        uint64_t stored = job_.manifestLoaded;   // a manifest loaded unchanged is not rewritten
        bool first = true;
        for (;;) {
            bool settle;
            std::string tierFacts;
            bool haveTierFacts = false;
            {
                std::unique_lock<std::mutex> lock(mu_);
                if (!first)
                    cv_.wait_for(lock, std::chrono::seconds(1), [&] {
                        return exiting_ || settling_ || (tierFactsOffered_ && !tierFactsTaken_);
                    });
                if (exiting_)
                    break;
                settle = settling_;
                if (tierFactsOffered_ && !tierFactsTaken_) {
                    tierFacts = std::move(tierFacts_);
                    tierFactsTaken_ = haveTierFacts = true;
                }
            }
            first = false;
            if (haveTierFacts)
                handOver(ProgramItem::TierFacts, std::move(tierFacts));
            const uint64_t g = job_.manifest ? job_.manifest->generation() : 0;
            if (job_.manifest && g != stored && job_.manifest->size() > 0) {
                job_.cache->store(job_.key, ProgramItem::Manifest, setId, job_.manifest->encode());
                stored = g;
                std::lock_guard<std::mutex> lock(mu_);
                ++manifestStores_;
            }
            if (settle)
                break;
        }
    }
    finish();
}

} // namespace eco::jit
