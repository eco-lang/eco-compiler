//===- TestRunnerCore.cpp - the IO of the eco-test worker (native) --------===//
//===----------------------------------------------------------------------===//

#include "TestRunner/TestRunnerCore.hpp"

#include "ResultFrames.hpp"
#include "Slot.hpp"
#include "allocator/RuntimeExports.h"
#include "json/JsonTape.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#endif

namespace EcoTest::Worker {

namespace F = EcoTest::Frames;
namespace S = EcoTest::Slot;

namespace {

#if defined(_WIN32)
/// Reads up to `n` bytes from `fd` into `buf`. Returns the number read, 0 at the end of input, or -1 with `errno` set.
/// `n` must be at most `INT_MAX`.
long long sysRead(int fd, char* buf, size_t n) { return _read(fd, buf, static_cast<unsigned>(n)); }
/// Writes up to `n` bytes from `buf` to `fd`. Returns the number written, or -1 with `errno` set. `n` must be at most
/// `INT_MAX`.
long long sysWrite(int fd, const char* buf, size_t n) { return _write(fd, buf, static_cast<unsigned>(n)); }
/// Creates the file `path`, or empties it if it exists, and opens it for writing without newline translation. Returns
/// a descriptor that the caller must close, or -1 with `errno` set.
int sysOpenTrunc(const std::string& path) {
    return _open(path.c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE);
}
/// Closes `fd`, ignoring an error.
void sysClose(int fd) { _close(fd); }
#else
/// Reads up to `n` bytes from `fd` into `buf`. Returns the number read, 0 at the end of input, or -1 with `errno` set.
long long sysRead(int fd, char* buf, size_t n) { return ::read(fd, buf, n); }
/// Writes up to `n` bytes from `buf` to `fd`. Returns the number written, or -1 with `errno` set.
long long sysWrite(int fd, const char* buf, size_t n) { return ::write(fd, buf, n); }
/// Creates the file `path`, or empties it if it exists, and opens it for writing, closed on exec. Returns a descriptor
/// that the caller must close, or -1 with `errno` set.
int sysOpenTrunc(const std::string& path) {
    return ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
}
/// Closes `fd`, ignoring an error.
void sysClose(int fd) { ::close(fd); }
#endif

/// Writes the `n` bytes at `data` to `fd`, in several writes if necessary, and returns whether all were written.
///
/// EINTR and EAGAIN are not errors here. On EAGAIN it tries again at once, without waiting.
bool writeAll(int fd, const char* data, size_t n) {
    while (n > 0) {
        const long long w = sysWrite(fd, data, n);
        if (w < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return false;
        }
        data += w;
        n -= static_cast<size_t>(w);
    }
    return true;
}

/// Returns the string member `name` of the root object of `doc`, or an empty string if it is missing or not a string.
std::string memberString(const Elm::JsonTape::Document& doc, const char* name) {
    const uint32_t i = doc.member(doc.root(), name);
    if (i == Elm::JsonTape::kNone || doc.at(i).type != Elm::JsonTape::Type::String) return std::string();
    return doc.at(i).text;
}

/// The worker to flush when the process exits, or null for none. Not owned: a worker that is destroyed clears it.
WorkerIO* gExitWorker = nullptr;

/// Flushes `gExitWorker`, if there is one. This is the function registered with `std::atexit`.
void exitFlushHandler() {
    if (gExitWorker) gExitWorker->flushAtExit();
}

} // namespace

WorkerIO::WorkerIO(int inFd, int outFd) : inFd_(inFd), outFd_(outFd) {}

WorkerIO::~WorkerIO() {
    if (gExitWorker == this) gExitWorker = nullptr;
    if (capturing_) eco_set_output_stream(previousStream_);
    if (resultsFd_ >= 0) sysClose(resultsFd_);
    if (logFd_ >= 0) sysClose(logFd_);
#if defined(_WIN32)
    if (slot_) UnmapViewOfFile(slot_);
    if (slotMapping_) CloseHandle(static_cast<HANDLE>(slotMapping_));
#else
    if (slot_) ::munmap(slot_, S::kFileBytes);
#endif
}

WorkerIO& WorkerIO::process() {
    // Allocated and never deleted, so that it can be used at any point of the process's exit.
    static WorkerIO* worker = new WorkerIO(0, 1);
    return *worker;
}

bool WorkerIO::readLine(std::string& line) {
    for (;;) {
        const size_t nl = inBuffer_.find('\n');
        if (nl != std::string::npos) {
            line.assign(inBuffer_, 0, nl);
            inBuffer_.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        if (eof_) {
            if (inBuffer_.empty()) return false;
            line.swap(inBuffer_);
            inBuffer_.clear();
            return true;
        }
        char buf[4096];
        const long long n = sysRead(inFd_, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            eof_ = true;
        } else if (n == 0) {
            eof_ = true;
        } else {
            inBuffer_.append(buf, static_cast<size_t>(n));
        }
    }
}

void WorkerIO::protocolLine(const std::string& text) {
    std::string line;
    line.reserve(F::kLineMarker.size() + text.size() + 1);
    line.append(F::kLineMarker);
    line.append(text);
    line.push_back('\n');
    writeAll(outFd_, line.data(), line.size());
}

std::string WorkerIO::start() {
    std::string line;
    if (!readLine(line)) return std::string();
    Elm::JsonTape::Document doc;
    std::string error;
    if (!doc.parse(line.data(), line.size(), error) || doc.root().type != Elm::JsonTape::Type::Object)
        throw std::runtime_error("eco-test worker: the config line is not a JSON object: " + error);
    const uint32_t v = doc.member(doc.root(), "version");
    if (v == Elm::JsonTape::kNone || doc.at(v).type != Elm::JsonTape::Type::Int ||
        doc.at(v).integer != F::kProtocolVersion)
        throw std::runtime_error("eco-test worker: unsupported protocol version in the config line");
    const std::string results = memberString(doc, "results");
    const std::string log = memberString(doc, "log");
    const std::string slot = memberString(doc, "slot");
    resultsFd_ = sysOpenTrunc(results);
    if (resultsFd_ < 0)
        throw std::runtime_error("eco-test worker: cannot create " + results + ": " + std::strerror(errno));
    logFd_ = sysOpenTrunc(log);
    if (logFd_ < 0) throw std::runtime_error("eco-test worker: cannot create " + log + ": " + std::strerror(errno));
    if (!slot.empty()) {
#if defined(_WIN32)
        const int wlen = MultiByteToWideChar(CP_UTF8, 0, slot.c_str(), -1, nullptr, 0);
        std::wstring wpath(static_cast<size_t>(wlen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, slot.c_str(), -1, wpath.data(), wlen);
        HANDLE file = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("eco-test worker: cannot open " + slot);
        // A slot file that is too short is extended here, not refused as in the branch for POSIX systems.
        HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, S::kFileBytes, nullptr);
        CloseHandle(file);
        if (!mapping) throw std::runtime_error("eco-test worker: cannot map " + slot);
        slot_ = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, S::kFileBytes);
        if (!slot_) {
            CloseHandle(mapping);
            throw std::runtime_error("eco-test worker: cannot map " + slot);
        }
        slotMapping_ = mapping;
#else
        const int fd = ::open(slot.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) throw std::runtime_error("eco-test worker: cannot open " + slot + ": " + std::strerror(errno));
        struct stat st {};
        if (::fstat(fd, &st) != 0 || st.st_size < static_cast<off_t>(S::kFileBytes)) {
            ::close(fd);
            throw std::runtime_error("eco-test worker: the slot " + slot + " is shorter than 4096 bytes");
        }
        void* p = ::mmap(nullptr, S::kFileBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        if (p == MAP_FAILED) throw std::runtime_error("eco-test worker: cannot map " + slot + ": " + std::strerror(errno));
        slot_ = p;
#endif
        if (!S::SlotView(slot_).headerValid())
            throw std::runtime_error("eco-test worker: " + slot + " has no slot header (magic ETS1, version 1)");
    }
    return line;
}

void WorkerIO::installExitFlush() {
    static bool registered = false;
    gExitWorker = this;
    if (!registered) {
        registered = true;
        std::atexit(exitFlushHandler);
    }
}

void WorkerIO::dieWithParent() {
#if defined(__linux__)
    const pid_t parent = ::getppid();
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    // If the parent ended before the `prctl` took effect, no signal will come, but this process has a new parent.
    if (::getppid() != parent) ::kill(::getpid(), SIGKILL);
#elif defined(__APPLE__)
    const pid_t parent = ::getppid();
    std::thread([parent] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (::getppid() != parent) ::kill(::getpid(), SIGKILL);
        }
    }).detach();
#endif
}

void WorkerIO::slotWrite(int64_t id, int32_t sub, uint32_t phase, uint64_t startedDelta, uint64_t logStart) {
    slotId_ = id;
    slotSub_ = sub;
    if (!slot_) return;
    S::SlotView(slot_).write(id, sub, static_cast<S::Phase>(phase), startedDelta, logStart);
}

void WorkerIO::slotPhase(uint32_t phase) {
    if (phase == static_cast<uint32_t>(S::Phase::Idle))
        slotWrite(-1, -1, phase, 0, S::SlotView::kKeep);
    else
        slotWrite(slotId_, slotSub_, phase, 0, S::SlotView::kKeep);
}

void WorkerIO::endPassRun() {
    if (runCount_ > 0) {
        std::string payload;
        F::appendU64(payload, runCount_);
        F::appendU64(payload, runDurNs_);
        F::Header h;
        h.kind = F::FrameKind::PassRun;
        h.id = runFirst_;
        F::appendFrame(pending_, h, payload);
    }
    runFirst_ = -1;
    runCount_ = 0;
    runDurNs_ = 0;
}

void WorkerIO::flush() {
    endPassRun();
    if (pending_.empty() || resultsFd_ < 0) return;
    writeAll(resultsFd_, pending_.data(), pending_.size());
    resultsBytes_ += pending_.size();
    pending_.clear();
}

uint64_t WorkerIO::appendLog(const std::string& text) {
    if (text.empty() || logFd_ < 0) return 0;
    writeAll(logFd_, text.data(), text.size());
    logBytes_ += text.size();
    return text.size();
}

void WorkerIO::countResult(uint64_t durationNs) {
    ++results_;
    ++histogram_[F::histogramBucket(durationNs)];
}

void WorkerIO::completeCommand() {
    if (cmdKind_ < 0) return;
    endPassRun();
    int64_t end;
    if (cmdKind_ == Command::Run || cmdKind_ == Command::Resume) {
        end = cmdKind_ == Command::Run ? cmdB_ : cmdA_ + 1;
        std::string payload;
        F::appendU64(payload, filtered_);
        F::appendU64(payload, results_);
        for (uint64_t c : histogram_) F::appendU64(payload, c);
        F::Header h;
        h.kind = F::FrameKind::RangeDone;
        h.id = end;
        F::appendFrame(pending_, h, payload);
    } else {
        end = cmdA_;
    }
    flush();
    protocolLine("done " + std::to_string(end) + " " + std::to_string(resultsBytes_) + " " +
                 std::to_string(logBytes_));
    cmdKind_ = -1;
}

void WorkerIO::announce(int64_t count, const std::string& json) {
    protocolLine("ready " + std::to_string(count) + " " + json);
}

Command WorkerIO::next() {
    completeCommand();
    for (;;) {
        std::string line;
        if (!readLine(line)) {
            flush();
            return Command{};
        }
        std::istringstream words(line);
        std::string word;
        if (!(words >> word)) continue;   // a blank line
        Command c;
        if (word == "stop") {
            flush();
            return Command{};
        }
        if (word == "run") {
            c.kind = Command::Run;
        } else if (word == "resume") {
            c.kind = Command::Resume;
        } else if (word == "labels") {
            c.kind = Command::Labels;
        } else {
            throw std::runtime_error("eco-test worker: unknown command: " + line);
        }
        if (!(words >> c.a)) throw std::runtime_error("eco-test worker: bad command: " + line);
        if (c.kind != Command::Labels && !(words >> c.b)) throw std::runtime_error("eco-test worker: bad command: " + line);
        cmdKind_ = c.kind;
        cmdA_ = c.a;
        cmdB_ = c.b;
        filtered_ = 0;
        results_ = 0;
        histogram_.fill(0);
        return c;
    }
}

void WorkerIO::enter(int64_t id) {
    slotWrite(id, -1, static_cast<uint32_t>(S::Phase::Building), 1, S::SlotView::kKeep);
}

void WorkerIO::begin(int64_t id, int64_t sub) {
    slotWrite(id, static_cast<int32_t>(sub), static_cast<uint32_t>(S::Phase::Running), 0, logBytes_);
    capture_ = std::make_unique<std::ostringstream>();
    previousStream_ = eco_set_output_stream(capture_.get());
    capturing_ = true;
    beginTime_ = std::chrono::steady_clock::now();
}

std::pair<double, std::string> WorkerIO::finish() {
    const auto end = std::chrono::steady_clock::now();
    std::string text;
    if (capturing_) {
        eco_set_output_stream(previousStream_);
        capturing_ = false;
        text = capture_->str();
        capture_.reset();
    }
    const uint64_t ns =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - beginTime_).count());
    lastDurNs_ = ns;
    lastLogOffset_ = logBytes_;
    lastLogBytes_ = appendLog(text);
    slotPhase(static_cast<uint32_t>(S::Phase::Reporting));
    return {static_cast<double>(ns) / 1e6, text};
}

void WorkerIO::pass(int64_t id, int64_t sub) {
    if (sub == 0 && runCount_ > 0 && runFirst_ + static_cast<int64_t>(runCount_) == id) {
        ++runCount_;
        runDurNs_ += lastDurNs_;
    } else if (sub == 0) {
        endPassRun();
        runFirst_ = id;
        runCount_ = 1;
        runDurNs_ = lastDurNs_;
    } else {
        endPassRun();
        F::Header h;
        h.kind = F::FrameKind::Pass;
        h.id = id;
        h.sub = static_cast<uint32_t>(sub);
        h.durationNs = lastDurNs_;
        h.logOffset = lastLogOffset_;
        h.logBytes = lastLogBytes_;
        F::appendFrame(pending_, h, {});
    }
    countResult(lastDurNs_);
    slotPhase(static_cast<uint32_t>(S::Phase::Idle));
}

void WorkerIO::record(int64_t id, int64_t sub, const std::string& json) {
    endPassRun();
    F::Header h;
    h.kind = F::FrameKind::Record;
    h.id = id;
    h.sub = static_cast<uint32_t>(sub);
    h.durationNs = lastDurNs_;
    h.logOffset = lastLogOffset_;
    h.logBytes = lastLogBytes_;
    F::appendFrame(pending_, h, json);
    countResult(lastDurNs_);
    slotPhase(static_cast<uint32_t>(S::Phase::Idle));
}

void WorkerIO::skipFiltered(int64_t) {
    endPassRun();
    ++filtered_;
    slotPhase(static_cast<uint32_t>(S::Phase::Idle));
}

void WorkerIO::labels(int64_t id, const std::string& json) {
    endPassRun();
    F::Header h;
    h.kind = F::FrameKind::Labels;
    h.id = id;
    F::appendFrame(pending_, h, json);
    slotPhase(static_cast<uint32_t>(S::Phase::Idle));
}

void WorkerIO::flushAtExit() {
    if (capturing_) {
        eco_set_output_stream(previousStream_);
        capturing_ = false;
        appendLog(capture_->str());
        capture_.reset();
    }
    flush();
}

} // namespace EcoTest::Worker
