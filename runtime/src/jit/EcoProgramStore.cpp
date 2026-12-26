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

/// The store whose thread this is, or null on any other thread. It stays set on a parked thread, whose store may have
/// been destroyed.
thread_local ProgramStore *tlStore = nullptr;

/// Blocks signals on the calling thread, so that the program's handlers for them do not run on it. The signals that
/// report a crash are left as they are. Does nothing on Windows.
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

/// The stream through which MLIR writes the module item into the cache's sink, which saves collecting the item in a
/// string first. It also carries out the test holds that act inside the write.
///
/// It keeps references to the sink and the store, which must outlive it. A failed write is not reported here: the
/// sink's `commit` then stores nothing.
class ProgramStore::HoldStream final : public llvm::raw_ostream {
public:
    /// Creates a stream that writes to `sink` for `store`.
    HoldStream(ProgramItemSink &sink, ProgramStore &store) : sink_(sink), store_(store) {
        SetBufferSize(1 << 16);
    }
    ~HoldStream() override { flush(); }

private:
    /// The hold comes once, in the call that brings the bytes written to 4096 or more, or in the first for a recipe.
    void write_impl(const char *ptr, size_t size) override {
        sink_.write(ptr, size);
        pos_ += size;
        if (held_ || (pos_ < 4096 && store_.job_.recipe.empty()))
            return;
        held_ = true;
        switch (store_.job_.hold) {
        case ProgramStoreHold::InModuleWrite: {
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
    uint64_t pos_ = 0;    ///< Bytes passed to the sink.
    ProgramStore &store_;
    bool held_ = false;   ///< Whether the point of the hold has been passed, with a hold or without.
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
        thread_.detach();   // It sleeps for ever, so it could not be joined.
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
                phase_ = Phase::Done;
            } else {
                phase_ = Phase::ModuleWrite;
            }
        }
        if (exiting()) {
            finish();
            return;
        }
        std::unique_ptr<ProgramItemSink> sink = job_.cache->streamModule(job_.key);
        bool written = false;
        if (sink) {
            HoldStream os(*sink, *this);
            llvm::Error err = llvm::Error::success();
            if (job_.recipe.empty())
                err = writeProgramModule(job_.module, os, ProgramModuleFormat::Bytecode);
            else
                os << job_.recipe;
            os.flush();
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
            id = sink->commit();   // Without this the sink discards the item.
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
    {
        uint64_t stored = job_.manifestLoaded;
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
            // Read before the manifest is encoded, so that an entry added in between still counts as a change.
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
