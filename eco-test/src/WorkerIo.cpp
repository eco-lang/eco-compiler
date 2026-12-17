//===- WorkerIo.cpp - Reading many worker pipes at once ---------------------===//

#include "WorkerIo.hpp"

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <io.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

namespace Elm::EcoTest {

namespace {

// The most a single read takes from a pipe.
constexpr std::size_t kReadChunk = 64 * 1024;

// Reads up to kReadChunk bytes from `fd` into `out`. Returns the byte count, 0 at end of file, -1 on an error
// other than an interrupt.
long readSome(int fd, std::string& out) {
    out.resize(kReadChunk);
    for (;;) {
#if defined(_WIN32)
        const int n = ::_read(fd, out.data(), static_cast<unsigned>(kReadChunk));
#else
        const ssize_t n = ::read(fd, out.data(), kReadChunk);
#endif
        if (n < 0 && errno == EINTR) {
            continue;
        }
        out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
        return static_cast<long>(n);
    }
}

#if !defined(_WIN32)

/**
 * The poll() backend: the supervisor's own thread reads every pipe.
 */
class PollWorkerIo final : public WorkerIo {
public:
    void watch(int fd, int key) override { fds_[key] = fd; }

    void unwatch(int key) override { fds_.erase(key); }

    bool watching(int key) const override { return fds_.count(key) != 0; }

    void wait(int timeoutMs, std::vector<Event>& events) override {
        std::vector<pollfd> set;
        std::vector<int> keys;
        set.reserve(fds_.size());
        for (const auto& [key, fd] : fds_) {
            set.push_back(pollfd{fd, POLLIN, 0});
            keys.push_back(key);
        }
        if (set.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
            return;
        }
        const int ready = ::poll(set.data(), set.size(), timeoutMs);
        if (ready <= 0) {
            return;  // Timeout, or EINTR: the caller looks at its flags.
        }
        for (std::size_t i = 0; i < set.size(); ++i) {
            if (set[i].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
                readOnce(keys[i], set[i].fd, events);
            }
        }
    }

    void drainNow(int key, std::vector<Event>& events) override {
        for (;;) {
            auto it = fds_.find(key);
            if (it == fds_.end()) {
                return;
            }
            pollfd p{it->second, POLLIN, 0};
            if (::poll(&p, 1, 0) <= 0 || !(p.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
                return;
            }
            readOnce(key, it->second, events);
        }
    }

private:
    // Reads once from a descriptor that poll() said is readable, ending its watch at end of file.
    void readOnce(int key, int fd, std::vector<Event>& events) {
        Event e;
        e.key = key;
        const long n = readSome(fd, e.data);
        if (n <= 0) {
            e.eof = true;
            fds_.erase(key);
        }
        events.push_back(std::move(e));
    }

    std::map<int, int> fds_;  // Watched descriptors by key.
};

#endif

/**
 * The thread backend: one blocking reader thread per descriptor, and a queue the caller drains.
 */
class ThreadWorkerIo final : public WorkerIo {
public:
    ~ThreadWorkerIo() override {
        // Every reader ends at its descriptor's end of file; the supervisor has killed and reaped its workers by now.
        std::vector<std::thread> threads;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto& [key, reader] : readers_) {
                threads.push_back(std::move(reader.thread));
            }
            readers_.clear();
            stopping_ = true;
        }
        space_.notify_all();
        for (std::thread& t : threads) {
            if (t.joinable()) {
                t.join();
            }
        }
    }

    void watch(int fd, int key) override {
        std::lock_guard<std::mutex> lock(mutex_);
        Reader& r = readers_[key];
        r.queuedBytes = 0;
        r.thread = std::thread([this, fd, key] { readLoop(fd, key); });
    }

    void unwatch(int key) override {
        std::thread t;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = readers_.find(key);
            if (it == readers_.end()) {
                return;
            }
            t = std::move(it->second.thread);
            readers_.erase(it);
            // Queued data of the key is dropped with it.
            for (auto q = queue_.begin(); q != queue_.end();) {
                q = q->key == key ? queue_.erase(q) : q + 1;
            }
        }
        space_.notify_all();
        if (t.joinable()) {
            t.join();
        }
    }

    bool watching(int key) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return readers_.count(key) != 0;
    }

    void wait(int timeoutMs, std::vector<Event>& events) override {
        std::unique_lock<std::mutex> lock(mutex_);
        data_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return !queue_.empty(); });
        takeLocked(-1, events);
    }

    void drainNow(int key, std::vector<Event>& events) override {
        std::unique_lock<std::mutex> lock(mutex_);
        takeLocked(key, events);
    }

private:
    /**
     * One watched descriptor.
     */
    struct Reader {
        std::thread thread;          // Its reader.
        std::size_t queuedBytes = 0; // Bytes of its events waiting in the queue.
    };

    // The most a reader keeps queued before it waits for the supervisor, so a flood of stderr cannot grow the
    // queue without bound.
    static constexpr std::size_t kMaxQueuedBytes = 4 * 1024 * 1024;

    // Moves queued events (of `key`, or every key when -1) into `events`. Caller holds the mutex.
    void takeLocked(int key, std::vector<Event>& events) {
        bool took = false;
        for (auto q = queue_.begin(); q != queue_.end();) {
            if (key != -1 && q->key != key) {
                ++q;
                continue;
            }
            auto r = readers_.find(q->key);
            if (r != readers_.end()) {
                r->second.queuedBytes -= q->data.size();
                if (q->eof) {
                    // The reader has ended: detach its record, the thread is joined here.
                    if (r->second.thread.joinable()) {
                        r->second.thread.join();
                    }
                    readers_.erase(r);
                }
            }
            events.push_back(std::move(*q));
            q = queue_.erase(q);
            took = true;
        }
        if (took) {
            space_.notify_all();
        }
    }

    // The body of a reader thread.
    void readLoop(int fd, int key) {
        for (;;) {
            Event e;
            e.key = key;
            const long n = readSome(fd, e.data);
            if (n <= 0) {
                e.eof = true;
            }
            std::unique_lock<std::mutex> lock(mutex_);
            space_.wait(lock, [&] {
                auto r = readers_.find(key);
                return stopping_ || r == readers_.end() || r->second.queuedBytes < kMaxQueuedBytes;
            });
            auto r = readers_.find(key);
            if (stopping_ || r == readers_.end()) {
                return;  // Unwatched: drop the data.
            }
            r->second.queuedBytes += e.data.size();
            const bool eof = e.eof;
            queue_.push_back(std::move(e));
            data_.notify_all();
            if (eof) {
                return;
            }
        }
    }

    mutable std::mutex mutex_;          // Guards everything below.
    std::condition_variable data_;      // Signalled when the queue gains an event.
    std::condition_variable space_;     // Signalled when the queue loses bytes or a reader is dropped.
    std::map<int, Reader> readers_;     // The watched keys.
    std::deque<Event> queue_;           // Events not yet taken, in arrival order.
    bool stopping_ = false;             // Set by the destructor.
};

} // namespace

#if !defined(_WIN32)
std::unique_ptr<WorkerIo> makePollWorkerIo() { return std::make_unique<PollWorkerIo>(); }
#endif

std::unique_ptr<WorkerIo> makeThreadWorkerIo() { return std::make_unique<ThreadWorkerIo>(); }

std::unique_ptr<WorkerIo> makeDefaultWorkerIo() {
#if defined(_WIN32)
    return makeThreadWorkerIo();
#else
    return makePollWorkerIo();
#endif
}

bool writeAll(int fd, std::string_view data) {
    while (!data.empty()) {
#if defined(_WIN32)
        const int n = ::_write(fd, data.data(), static_cast<unsigned>(data.size()));
#else
        const ssize_t n = ::write(fd, data.data(), data.size());
#endif
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

void closeFd(int& fd) {
    if (fd >= 0) {
#if defined(_WIN32)
        ::_close(fd);
#else
        ::close(fd);
#endif
    }
    fd = -1;
}

} // namespace Elm::EcoTest
