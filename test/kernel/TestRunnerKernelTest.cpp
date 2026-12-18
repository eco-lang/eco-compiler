// eco/test's worker kernel, native side (plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md, Tests).
//
// `WorkerIO` (eco-test/package/cpp/TestRunner/TestRunnerCore.hpp) holds the worker's IO and no Elm value, so these
// tests drive it directly: its stdin is a pipe the test writes the supervisor's lines into, its stdout a pipe the
// test reads the protocol lines from, and its files live in a fresh directory. The Task bindings around it
// (TestRunnerExports.cpp) are exercised end to end by eco-test/tests/worker/ on every backend.
//
//   T1  frames: a PassRun across consecutive passes, a Record that ends it, a Pass for sub > 0, RangeDone with the
//       filtered count, the result count and the histogram; `done` byte counts equal the files' sizes
//   T2  Debug.log capture between begin and finish, its log range in the Record header, `resume` and `labels`
//   T3  the slot's seqlock: a writer thread and a reader that must never see a mixed update as consistent
//   T4  the slot's byte offsets, read back through a plain byte view (the Java and JS writers' contract)
//   T5  end of input on stdin: `next` returns Stop after flushing
//   T6  the atexit flush: a spawned child calls std::exit(1) inside a test; its earlier frames and the partial
//       capture reach the files, and the slot names the test and phase

#include "TestRunnerKernelTest.hpp"

#include "../../eco-test/package/cpp/TestRunner/TestRunnerCore.hpp"
#include "../../eco-test/src/ResultFrames.hpp"
#include "../../eco-test/src/Slot.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../SpawnedChildren.hpp"
#include "../TestSuite.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace F = EcoTest::Frames;
namespace S = EcoTest::Slot;
using EcoTest::Worker::Command;
using EcoTest::Worker::WorkerIO;

namespace {

void check(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error("TestRunnerKernel: " + what);
}

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// A fresh directory with a zeroed slot that carries the supervisor's header.
fs::path makeDir() {
    fs::path dir = eco_test::makeRunDir();
    std::string zeros(S::kFileBytes, '\0');
    std::ofstream(dir / "slot-0", std::ios::binary).write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
#if !defined(_WIN32)
    const int fd = ::open((dir / "slot-0").c_str(), O_RDWR);
    void* p = ::mmap(nullptr, S::kFileBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    S::SlotView(p).initHeader();
    ::munmap(p, S::kFileBytes);
#endif
    return dir;
}

std::string configLine(const fs::path& dir, bool slot = true) {
    return "{\"version\":1,\"worker\":0,\"seed\":1,\"fuzz\":100,\"filter\":null,\"report\":\"consoleNoColor\","
           "\"verbosity\":0,\"recordAll\":false,\"results\":\"" + (dir / "results-0.bin").string() +
           "\",\"log\":\"" + (dir / "log-0.txt").string() + "\",\"slot\":\"" +
           (slot ? (dir / "slot-0").string() : std::string()) + "\"}";
}

#if !defined(_WIN32)

// A worker on two pipes: `toWorker` is its stdin, `fromWorker` its stdout.
struct Piped {
    int toWorker[2];
    int fromWorker[2];
    std::unique_ptr<WorkerIO> io;
    Piped() {
        check(::pipe(toWorker) == 0 && ::pipe(fromWorker) == 0, "pipe");
        io = std::make_unique<WorkerIO>(toWorker[0], fromWorker[1]);
    }
    ~Piped() {
        io.reset();
        for (int fd : {toWorker[0], toWorker[1], fromWorker[0], fromWorker[1]})
            if (fd >= 0) ::close(fd);
    }
    void send(const std::string& line) {
        const std::string l = line + "\n";
        check(::write(toWorker[1], l.data(), l.size()) == static_cast<ssize_t>(l.size()), "write to the worker");
    }
    void closeInput() {
        ::close(toWorker[1]);
        toWorker[1] = -1;
    }
    // The next protocol line, without the marker; the worker has written it before returning, so the pipe holds it.
    std::string line() {
        std::string out;
        char c;
        while (::read(fromWorker[0], &c, 1) == 1) {
            if (c == '\n') break;
            out.push_back(c);
        }
        check(out.compare(0, F::kLineMarker.size(), F::kLineMarker) == 0, "protocol line without marker: " + out);
        return out.substr(F::kLineMarker.size());
    }
};

// The frames' payloads are views into `data`: it must outlive them, so a temporary is refused (a dangling view read
// freed memory, which glibc left intact and macOS reused).
std::vector<F::Frame> framesOf(std::string&& data) = delete;
std::vector<F::Frame> framesOf(const std::string& data) {
    std::size_t consumed = 0;
    auto frames = F::decodeFrames(data, consumed);
    check(consumed == data.size(), "the result file does not decode to its end");
    return frames;
}

uint64_t payloadU64(const F::Frame& f, std::size_t i) {
    return F::getU64(reinterpret_cast<const unsigned char*>(f.payload.data()) + 8 * i);
}

// Runs one test (id, sub) through begin/finish, optionally logging `log`.
void runTest(WorkerIO& io, int64_t id, int64_t sub, const char* log = nullptr) {
    io.begin(id, sub);
    if (log) eco_output_text(log);
    io.finish();
}

// ---- T1 ----------------------------------------------------------------------------------------------------------

void test_frames_and_coalescing() {
    fs::path dir = makeDir();
    Piped p;
    p.send(configLine(dir));
    check(!p.io->start().empty(), "start returns the config line");
    p.io->announce(6, "{\"kind\":\"Plain\"}");
    check(p.line() == "ready 6 {\"kind\":\"Plain\"}", "ready line");

    p.send("run 0 6");
    Command c = p.io->next();
    check(c.kind == Command::Run && c.a == 0 && c.b == 6, "run command");
    // 0, 1 pass; 2 fails (Record); 3 passes; 4 has two runners, both pass; 5 is filtered.
    for (int64_t id : {0, 1}) {
        p.io->enter(id);
        runTest(*p.io, id, 0);
        p.io->pass(id, 0);
    }
    p.io->enter(2);
    runTest(*p.io, 2, 0);
    p.io->record(2, 0, "{\"status\":\"fail\"}");
    p.io->enter(3);
    runTest(*p.io, 3, 0);
    p.io->pass(3, 0);
    p.io->enter(4);
    runTest(*p.io, 4, 0);
    p.io->pass(4, 0);
    runTest(*p.io, 4, 1);
    p.io->pass(4, 1);
    p.io->enter(5);
    p.io->skipFiltered(5);

    p.send("stop");
    c = p.io->next();
    check(c.kind == Command::Stop, "stop");
    std::istringstream done(p.line());
    std::string word;
    int64_t end = 0;
    uint64_t rbytes = 0, lbytes = 0;
    done >> word >> end >> rbytes >> lbytes;
    check(word == "done" && end == 6, "done 6");
    const std::string data = readFile(dir / "results-0.bin");
    check(rbytes == data.size() && lbytes == 0, "done's byte counts are the files' sizes");

    auto frames = framesOf(data);
    check(frames.size() == 5, "five frames, got " + std::to_string(frames.size()));
    check(frames[0].header.kind == F::FrameKind::PassRun && frames[0].header.id == 0 && payloadU64(frames[0], 0) == 2,
          "PassRun 0 x2");
    check(frames[1].header.kind == F::FrameKind::Record && frames[1].header.id == 2 &&
              frames[1].payload == "{\"status\":\"fail\"}",
          "Record 2");
    check(frames[2].header.kind == F::FrameKind::PassRun && frames[2].header.id == 3 && payloadU64(frames[2], 0) == 2,
          "PassRun 3 x2 (3 and the sub 0 of 4)");
    check(frames[3].header.kind == F::FrameKind::Pass && frames[3].header.id == 4 && frames[3].header.sub == 1,
          "Pass 4/1");
    const F::Frame& rd = frames[4];
    check(rd.header.kind == F::FrameKind::RangeDone && rd.header.id == 6, "RangeDone 6");
    check(rd.payload.size() == 8 * (2 + F::kHistogramBuckets), "RangeDone payload size");
    check(payloadU64(rd, 0) == 1 && payloadU64(rd, 1) == 6, "RangeDone filtered 1, results 6");
    uint64_t sum = 0;
    for (std::size_t k = 0; k < F::kHistogramBuckets; ++k) sum += payloadU64(rd, 2 + k);
    check(sum == 6, "the histogram counts every result");
}

// ---- T2 ----------------------------------------------------------------------------------------------------------

void test_logs_resume_labels() {
    fs::path dir = makeDir();
    Piped p;
    p.send(configLine(dir));
    p.io->start();
    p.send("resume 7 1");
    Command c = p.io->next();
    check(c.kind == Command::Resume && c.a == 7 && c.b == 1, "resume command");
    p.io->enter(7);
    p.io->begin(7, 1);
    eco_output_text("seen: 1\n");
    eco_output_text("seen: 2\n");
    auto [ms, text] = p.io->finish();
    check(text == "seen: 1\nseen: 2\n" && ms >= 0.0, "finish returns the captured text");
    p.io->record(7, 1, "{}");
    p.send("labels 3");
    c = p.io->next();
    check(c.kind == Command::Labels && c.a == 3, "labels command");
    std::istringstream d1(p.line());
    std::string w;
    int64_t end = 0;
    d1 >> w >> end;
    check(w == "done" && end == 8, "resume 7 1 completes as done 8");
    p.io->labels(3, "[[\"b\",\"a\"]]");
    p.closeInput();
    c = p.io->next();
    check(c.kind == Command::Stop, "end of input");
    std::istringstream d2(p.line());
    d2 >> w >> end;
    check(w == "done" && end == 3, "labels 3 completes as done 3");

    const std::string log = readFile(dir / "log-0.txt");
    check(log == "seen: 1\nseen: 2\n", "the log file holds the capture");
    const std::string results = readFile(dir / "results-0.bin");
    auto frames = framesOf(results);
    check(frames.size() == 3, "Record, RangeDone, Labels");
    check(frames[0].header.kind == F::FrameKind::Record && frames[0].header.sub == 1 &&
              frames[0].header.logOffset == 0 && frames[0].header.logBytes == log.size(),
          "the Record carries the log range");
    check(frames[1].header.kind == F::FrameKind::RangeDone && frames[1].header.id == 8, "RangeDone 8");
    check(frames[2].header.kind == F::FrameKind::Labels && frames[2].payload == "[[\"b\",\"a\"]]", "Labels");
}

// ---- T3 ----------------------------------------------------------------------------------------------------------

void test_slot_seqlock() {
    fs::path dir = makeDir();
    const int fd = ::open((dir / "slot-0").c_str(), O_RDWR);
    void* w = ::mmap(nullptr, S::kFileBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    void* r = ::mmap(nullptr, S::kFileBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);   // a second mapping
    ::close(fd);
    check(w != MAP_FAILED && r != MAP_FAILED, "mmap");
    constexpr int64_t kWrites = 200000;
    std::atomic<bool> doneWriting{false};
    std::thread writer([&] {
        S::SlotView v(w);
        for (int64_t n = 1; n <= kWrites; ++n)
            v.write(n, static_cast<int32_t>(n % 1000), static_cast<S::Phase>(n % 4), 1, static_cast<uint64_t>(n) * 3);
        doneWriting = true;
    });
    S::SlotView v(r);
    uint64_t reads = 0;
    int64_t lastId = 0;
    // Failures are recorded, not thrown, until the writer is joined: a throw here would destroy a joinable
    // std::thread (std::terminate, and the failure's message is lost).
    std::string failure;
    while (!doneWriting.load() && failure.empty()) {
        S::Snapshot s = v.read();
        // A torn reading is read() giving up after its spin bound, which a writer preempted mid-write outlasts
        // on a loaded host; it is flagged, not passed off as consistent, so skip it. A reading that does not
        // say torn must be consistent.
        if (s.torn || s.id <= 0) continue;
        ++reads;
        if (!(s.sub == s.id % 1000 && static_cast<int64_t>(s.phase) == s.id % 4 &&
              s.logStart == static_cast<uint64_t>(s.id) * 3 && s.testsStarted == static_cast<uint64_t>(s.id)))
            failure = "a consistent snapshot";
        else if (s.id < lastId)
            failure = "ids never go back";
        lastId = s.id;
    }
    writer.join();
    check(failure.empty(), failure);
    S::Snapshot last = v.read();
    check(last.id == kWrites && last.testsStarted == static_cast<uint64_t>(kWrites) && (last.seq & 1) == 0,
          "the last write is visible");
    // A writer that died mid-write leaves seq odd: the reader gives up and says so.
    S::SlotView(w).write(1, 1, S::Phase::Running);
    std::memcpy(static_cast<char*>(w) + S::kOffSeq, "\x01\0\0\0\0\0\0\0", 8);
    check(v.read(1000).torn, "an odd seq that never changes reads as torn");
    ::munmap(w, S::kFileBytes);
    ::munmap(r, S::kFileBytes);
    (void)reads;
}

// ---- T4 ----------------------------------------------------------------------------------------------------------

template <class T>
T at(const unsigned char* base, std::size_t off) {
    T v;
    std::memcpy(&v, base + off, sizeof v);
    return v;
}

void test_slot_offsets() {
    fs::path dir = makeDir();
    Piped p;
    p.send(configLine(dir));
    p.io->start();
    const std::string before = readFile(dir / "slot-0");
    check(at<uint32_t>(reinterpret_cast<const unsigned char*>(before.data()), 0) == 0x31535445u &&
              before.compare(0, 4, "ETS1") == 0,
          "magic: the bytes ETS1");
    p.io->enter(41);
    p.io->enter(42);
    eco_output_text("");   // nothing captured yet
    p.io->begin(42, 3);
    {
        const std::string b = readFile(dir / "slot-0");
        const auto* u = reinterpret_cast<const unsigned char*>(b.data());
        check(at<uint32_t>(u, 4) == 1, "version at 4");
        check(at<uint64_t>(u, 8) % 2 == 0 && at<uint64_t>(u, 8) == 6, "seq at 8: three writes");
        check(at<int64_t>(u, 16) == 42, "id at 16");
        check(at<int32_t>(u, 24) == 3, "sub at 24");
        check(at<uint32_t>(u, 28) == 2, "phase at 28: running");
        check(at<uint64_t>(u, 32) == 2, "testsStarted at 32");
        check(at<uint64_t>(u, 40) == 0, "logStart at 40");
    }
    eco_output_text("x\n");
    p.io->finish();
    {
        const std::string b = readFile(dir / "slot-0");
        const auto* u = reinterpret_cast<const unsigned char*>(b.data());
        check(at<uint32_t>(u, 28) == 3 && at<int64_t>(u, 16) == 42 && at<int32_t>(u, 24) == 3, "reporting (42, 3)");
    }
    p.io->pass(42, 3);
    p.io->enter(43);
    p.io->begin(43, 0);
    {
        const std::string b = readFile(dir / "slot-0");
        const auto* u = reinterpret_cast<const unsigned char*>(b.data());
        check(at<uint64_t>(u, 40) == 2, "logStart: the log's size at begin");
        check(at<uint64_t>(u, 32) == 3, "testsStarted 3");
    }
    p.io->finish();
    p.io->pass(43, 0);
    {
        const std::string b = readFile(dir / "slot-0");
        const auto* u = reinterpret_cast<const unsigned char*>(b.data());
        check(at<int64_t>(u, 16) == -1 && at<int32_t>(u, 24) == -1 && at<uint32_t>(u, 28) == 0, "idle");
        for (std::size_t i = 48; i < S::kFileBytes; ++i) check(u[i] == 0, "bytes past 48 stay zero");
    }
}

// ---- T5 ----------------------------------------------------------------------------------------------------------

void test_end_of_input() {
    fs::path dir = makeDir();
    Piped p;
    p.send(configLine(dir, /*slot=*/false));
    p.io->start();
    p.send("run 0 1");
    check(p.io->next().kind == Command::Run, "run");
    p.io->enter(0);
    runTest(*p.io, 0, 0);
    p.io->pass(0, 0);
    p.closeInput();
    check(p.io->next().kind == Command::Stop, "end of input is Stop");
    p.line();   // done 1
    const std::string results = readFile(dir / "results-0.bin");
    auto frames = framesOf(results);
    check(frames.size() == 2 && frames[0].header.kind == F::FrameKind::PassRun, "flushed before Stop");
    // And no config at all: start sees end of input.
    Piped q;
    q.closeInput();
    check(q.io->start().empty(), "start at end of input gives an empty line");
}

// ---- T6 ----------------------------------------------------------------------------------------------------------

void test_atexit_flush() {
    fs::path dir = makeDir();
    const std::string input = configLine(dir) + "\nrun 0 5\n";
    eco_test::CapturedRun r = eco_test::runCaptured(
        {eco_test::selfExePath(), eco_test::kChildFlag, (dir / "child-result").string(), "testrunner-exit",
         dir.string()},
        {}, "", input);
    check(r.exitCode == 1, "the child exits 1 (got " + std::to_string(r.exitCode) + "): " + r.output);
    check(r.output.find(std::string(F::kLineMarker) + "ready 5 {}") != std::string::npos, "the child announced");
    const std::string results = readFile(dir / "results-0.bin");
    auto frames = framesOf(results);
    check(frames.size() == 2, "the PassRun and the Record before the crash, got " + std::to_string(frames.size()));
    check(frames[0].header.kind == F::FrameKind::PassRun && frames[0].header.id == 0 && payloadU64(frames[0], 0) == 1,
          "PassRun 0");
    check(frames[1].header.kind == F::FrameKind::Record && frames[1].header.id == 1, "Record 1");
    const std::string log = readFile(dir / "log-0.txt");
    check(log == "one: 1\npartial: 2\n", "the crashing test's partial log was flushed: " + log);
    const std::string b = readFile(dir / "slot-0");
    const auto* u = reinterpret_cast<const unsigned char*>(b.data());
    check(at<int64_t>(u, 16) == 2 && at<int32_t>(u, 24) == 0 && at<uint32_t>(u, 28) == 2 &&
              at<uint64_t>(u, 40) == 7,
          "the slot names test 2, sub 0, running, logStart 7");
}

#endif  // !_WIN32

}  // namespace

int runTestRunnerExitChild(const std::string& dir) {
    (void)dir;
#if defined(_WIN32)
    return 2;
#else
    WorkerIO& io = WorkerIO::process();
    if (io.start().empty()) return 3;
    io.installExitFlush();
    io.announce(5, "{}");
    if (io.next().kind != Command::Run) return 4;
    io.enter(0);
    io.begin(0, 0);
    io.finish();
    io.pass(0, 0);
    io.enter(1);
    io.begin(1, 0);
    eco_output_text("one: 1\n");
    io.finish();
    io.record(1, 0, "{\"status\":\"fail\"}");
    io.enter(2);
    io.begin(2, 0);
    eco_output_text("partial: 2\n");
    std::exit(1);   // as Debug.todo and eco_crash end the process
#endif
}

void registerTestRunnerKernelTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::UnitTest("TestRunnerKernel T1 frames and pass runs", test_frames_and_coalescing));
    suite.add(Testing::UnitTest("TestRunnerKernel T2 log capture, resume, labels", test_logs_resume_labels));
    suite.add(Testing::UnitTest("TestRunnerKernel T3 slot seqlock under a reader", test_slot_seqlock));
    suite.add(Testing::UnitTest("TestRunnerKernel T4 slot byte offsets", test_slot_offsets));
    suite.add(Testing::UnitTest("TestRunnerKernel T5 end of input", test_end_of_input));
    suite.add(Testing::UnitTest("TestRunnerKernel T6 atexit flush in a dying child", test_atexit_flush));
#else
    (void)suite;
#endif
}
