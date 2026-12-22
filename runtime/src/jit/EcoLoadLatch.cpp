//===- EcoLoadLatch.cpp - A load on its own thread, behind a latch --------===//
//
// See EcoLoadLatch.h. No LLVM here (the ThreadSanitizer driver builds this file alone).
//
//===----------------------------------------------------------------------===//

#include "EcoLoadLatch.h"

namespace eco::jit {

LoadLatch::~LoadLatch() {
    stopForExit();
    if (!thread_.joinable())
        return;
    bool isParked;
    {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] { return ended(); });
        isParked = state_ == State::Parked;
    }
    if (isParked)
        thread_.detach();   // asleep for ever; it touches nothing of this object again
    else
        thread_.join();
}

void LoadLatch::start(Work work) {
    work_ = std::move(work);
    thread_ = std::thread([this] { body(); });
}

void LoadLatch::body() {
    if (work_.threadBegins)
        work_.threadBegins();
    bool run;
    {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] {
            return exiting_ || work_.hold == ModuleLoadHold::None ||
                   (work_.hold == ModuleLoadHold::UntilMain && mainStarted_);
        });
        run = !exiting_;
        if (run) {
            state_ = State::Running;
        } else {   // not started: it never runs during exit
            state_ = State::Failed;
            stoppedBeforeRun_ = true;
            error_ = "the run is exiting";
        }
    }
    if (run) {
        const auto t0 = std::chrono::steady_clock::now();
        std::string why = work_.run();
        std::lock_guard<std::mutex> lock(mu_);
        runTime_ = std::chrono::steady_clock::now() - t0;
        state_ = why.empty() ? State::Ready : State::Failed;
        error_ = std::move(why);
    }
    cv_.notify_all();
    if (work_.threadEnds)
        work_.threadEnds();
}

void LoadLatch::park(const std::string &why) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_ = State::Parked;
        error_ = why;
    }
    cv_.notify_all();
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(1));
}

bool LoadLatch::wait(std::string &why, std::chrono::steady_clock::duration *waited) {
    std::unique_lock<std::mutex> lock(mu_);
    std::chrono::steady_clock::duration d{};
    if (!ended()) {
        const auto t0 = std::chrono::steady_clock::now();
        cv_.wait(lock, [&] { return ended(); });
        d = std::chrono::steady_clock::now() - t0;
        waitTime_ += d;
        ++waits_;
    }
    if (waited)
        *waited = d;
    if (state_ == State::Ready)
        return true;
    why = error_;
    return false;
}

bool LoadLatch::ready() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_ == State::Ready;
}

bool LoadLatch::done() const {
    std::lock_guard<std::mutex> lock(mu_);
    return ended();
}

void LoadLatch::mainStarted() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        mainStarted_ = true;
    }
    cv_.notify_all();
}

void LoadLatch::stopForExit() {
    std::unique_lock<std::mutex> lock(mu_);
    exiting_ = true;
    cv_.notify_all();
    if (!thread_.joinable())
        return;   // never started
    // A held load ends at once (Failed); work in progress is waited for; a parked thread is not.
    cv_.wait(lock, [&] { return ended(); });
}

LoadLatch::State LoadLatch::state() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
}

bool LoadLatch::stoppedBeforeRun() const {
    std::lock_guard<std::mutex> lock(mu_);
    return stoppedBeforeRun_;
}

std::chrono::steady_clock::duration LoadLatch::runTime() const {
    std::lock_guard<std::mutex> lock(mu_);
    return runTime_;
}

std::chrono::steady_clock::duration LoadLatch::waitTime() const {
    std::lock_guard<std::mutex> lock(mu_);
    return waitTime_;
}

uint64_t LoadLatch::waits() const {
    std::lock_guard<std::mutex> lock(mu_);
    return waits_;
}

} // namespace eco::jit
