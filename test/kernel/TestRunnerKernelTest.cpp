// Tests of `WorkerIO`, the input and output of a native eco-test worker, and of its slot.
//
// eco-test runs a project's tests in worker processes, and the supervisor, the process that started a worker, reads
// what the worker wrote even after the worker has died in the middle of a test. A mistake in those bytes would lose
// results or blame a crash on the wrong test. So these tests compare protocol lines, result frames, log text and the
// slot with expected values.
//
// `WorkerIO` holds no Elm value, so no Elm program is needed. T1, T2, T4 and T5 play both sides: the test writes the
// supervisor's lines into a pipe that is the worker's input, makes the calls that the worker program would make, and
// reads the worker's files back. T1, T2 and T5 also read protocol lines from a second pipe. T3 uses the slot alone,
// without a `WorkerIO`. In T6 a child process is the worker, and its input is a file. ResultFrames.hpp defines the
// commands, lines and frames, and the terms id, sub and runner. Slot.hpp defines the slot, the small shared file that
// names the test in progress. Each test has a new directory in the system's temporary directory, and leaves it there.
//
//   T1  A `run` command. Passes at sub 0 of consecutive ids are merged in a PassRun frame, a Record frame ends the
//       PassRun, and a pass at sub 1 gets a Pass frame. The RangeDone frame counts 1 filtered id and 6 results, and its
//       histogram adds up to 6. The result size in the `done` line is that of the file, and the log size is 0.
//   T2  The `resume` and `labels` commands and the capture of printed text. The text printed between `begin` and
//       `finish` is returned and is in the log file, and the Record frame gives its place there.
//   T3  Reading the slot while another thread writes it. Readings that have an id above 0 and are not flagged as torn
//       are consistent, and an odd sequence number that does not change gives a torn reading.
//   T4  The slot's fields at their byte offsets: the magic before the first test, the others while a runner runs, and
//       the id, sub and phase again while its result is reported and when the worker is idle. The bytes from 48 to the
//       end of the file are zero. The offsets are written here as numbers, because the JVM and JavaScript workers have
//       copies of them.
//   T5  The end of input. After a command it gives a `Stop`, with the results in the file. Before the config line it
//       makes `start` return an empty string.
//   T6  A worker process that calls `std::exit(1)` while a runner is in progress. The earlier results and the text
//       printed so far are in the files, and the slot names the runner.
//
// T1 to T5 run in the test process, and T6 starts a copy of the test binary. None of them exists on Windows. A read
// from the worker's output has no time limit, so in T1, T2 and T5 a missing protocol line makes the test hang instead
// of fail. The wait for the child of T6 has no time limit either.
//
// Among what is not tested: a worker killed by a signal, malformed configs and commands, the durations in the frames,
// and the Tasks that make `WorkerIO` available to Elm code. The tests in eco-test/tests/worker run whole workers on the
// native, JVM and JavaScript backends.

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

/// Throws `std::runtime_error` with `what` in its message if `ok` is false. This fails the test and ends it.
void check(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error("TestRunnerKernel: " + what);
}

/// Returns the contents of the file `p`, or an empty string if it cannot be opened.
std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

/// Creates a new directory with a slot file, `slot-0`, in the state in which a supervisor hands it to a worker: all
/// zero except for the magic and the version. Returns the directory's path.
///
/// Nothing removes the directory. On Windows the magic and the version are not written.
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

/// Returns the config line, without a newline, of a worker whose result file, log file and slot are `results-0.bin`,
/// `log-0.txt` and `slot-0` in `dir`. If `slot` is false, the config gives no slot.
///
/// The paths are not escaped for JSON, so `dir` must not contain a quote or a backslash.
std::string configLine(const fs::path& dir, bool slot = true) {
    return "{\"version\":1,\"worker\":0,\"seed\":1,\"fuzz\":100,\"filter\":null,\"report\":\"consoleNoColor\","
           "\"verbosity\":0,\"recordAll\":false,\"results\":\"" + (dir / "results-0.bin").string() +
           "\",\"log\":\"" + (dir / "log-0.txt").string() + "\",\"slot\":\"" +
           (slot ? (dir / "slot-0").string() : std::string()) + "\"}";
}

#if !defined(_WIN32)

/// A `WorkerIO` in this process, with a pipe for its input and one for its output.
///
/// The object owns both ends of both pipes and the worker. Destroying it destroys the worker and closes the pipes. It
/// can be neither copied nor moved.
struct Piped {
    int toWorker[2];    ///< The worker's input: the worker reads [0], the test writes [1]. [1] is -1 once closed.
    int fromWorker[2];  ///< The worker's output: the test reads [0], the worker writes [1].
    std::unique_ptr<WorkerIO> io;
    /// Creates the pipes and the worker, which has not been started. Throws if a pipe cannot be created.
    Piped() {
        check(::pipe(toWorker) == 0 && ::pipe(fromWorker) == 0, "pipe");
        io = std::make_unique<WorkerIO>(toWorker[0], fromWorker[1]);
    }
    ~Piped() {
        io.reset();
        for (int fd : {toWorker[0], toWorker[1], fromWorker[0], fromWorker[1]})
            if (fd >= 0) ::close(fd);
    }
    /// Writes `line` and a newline to the worker's input. Throws if not all of it was written.
    ///
    /// The worker reads it only in a later call, on this same thread, so the unread lines must fit in the pipe.
    void send(const std::string& line) {
        const std::string l = line + "\n";
        check(::write(toWorker[1], l.data(), l.size()) == static_cast<ssize_t>(l.size()), "write to the worker");
    }
    /// Ends the worker's input. What was sent before can still be read. Must be called at most once, and `send` must
    /// not be called after it.
    void closeInput() {
        ::close(toWorker[1]);
        toWorker[1] = -1;
    }
    /// Returns the next line of the worker's output, without the marker and the newline. Throws if the line does not
    /// start with the marker.
    ///
    /// The worker writes a protocol line before the call that sends it returns, so a line that was sent is already in
    /// the pipe. If there is none, this waits for ever.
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

/// Refuses a temporary string, because the returned frames would refer to its memory after it is gone.
std::vector<F::Frame> framesOf(std::string&& data) = delete;
/// Returns the frames in `data`, the contents of a result file. Throws if `data` does not consist of complete frames
/// alone.
///
/// The frames' payloads refer to the memory of `data`, which must outlive them and not change.
std::vector<F::Frame> framesOf(const std::string& data) {
    std::size_t consumed = 0;
    auto frames = F::decodeFrames(data, consumed);
    check(consumed == data.size(), "the result file does not decode to its end");
    return frames;
}

/// Returns the number at index `i` of a payload that is a list of u64 numbers, as in PassRun and RangeDone frames. The
/// payload must be long enough; this is not checked.
uint64_t payloadU64(const F::Frame& f, std::size_t i) {
    return F::getU64(reinterpret_cast<const unsigned char*>(f.payload.data()) + 8 * i);
}

/// Takes the runner `sub` of `id` through `begin` and `finish`, printing `log` in between unless it is null. The caller
/// must report the result.
void runTest(WorkerIO& io, int64_t id, int64_t sub, const char* log = nullptr) {
    io.begin(id, sub);
    if (log) eco_output_text(log);
    io.finish();
}

/// T1. Runs ids 0 to 5 in one command, then stops the worker, and checks the `ready` and `done` lines and the five
/// frames of the result file.
///
/// The durations in the frames are not checked.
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
    // 0, 1 and 3 pass, 2 fails, 4 has two runners that pass, and 5 has no runner.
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

/// T2. Resumes id 7 at sub 1 with a runner that prints two lines, asks for the labels of id 3, and then ends the input.
/// Checks the commands as `next` returns them, the captured text, the ends given in the `done` lines, the log file, and
/// the three frames of the result file.
///
/// Of the RangeDone frame only the kind and the id are checked. The id and the payload of the Record frame, the id of
/// the Labels frame, and the sizes in the `done` lines are not checked.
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

/// T3. Writes the slot 200,000 times on one thread while this thread reads it through a second mapping of the file.
///
/// The values of each write are computed from its number, so a reading that mixes two writes can be recognised. The
/// test fails if a reading that is not flagged as torn and has an id above 0 is mixed, or has a lower id than the one
/// compared before it. How many readings were compared is not checked, and it can be none if the writer finishes first.
/// After the writer has ended, the test checks that the last write is seen, and that an odd sequence number left in the
/// slot, as by a writer that died during a write, gives a torn reading.
void test_slot_seqlock() {
    fs::path dir = makeDir();
    const int fd = ::open((dir / "slot-0").c_str(), O_RDWR);
    void* w = ::mmap(nullptr, S::kFileBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    void* r = ::mmap(nullptr, S::kFileBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    check(w != MAP_FAILED && r != MAP_FAILED, "mmap");
    // The number of writes. It is also the id of the last one.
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
        // `read` can run out of tries and flag its reading as torn, for example if the writer is suspended during a
        // write on a loaded machine. That is not a fault. An id of 0 is what the slot holds before the first write;
        // such a reading is not compared.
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
    // The write only makes sure that the slot holds a complete one; the copied bytes then set the sequence number to 1.
    S::SlotView(w).write(1, 1, S::Phase::Running);
    std::memcpy(static_cast<char*>(w) + S::kOffSeq, "\x01\0\0\0\0\0\0\0", 8);
    check(v.read(1000).torn, "an odd seq that never changes reads as torn");
    ::munmap(w, S::kFileBytes);
    ::munmap(r, S::kFileBytes);
    (void)reads;
}

/// Returns the `T` stored at `off` bytes after `base`, in the byte order of the machine. `T` must be trivially
/// copyable. `base` must not be null, and the bytes must be readable; neither is checked. No alignment is needed.
template <class T>
T at(const unsigned char* base, std::size_t off) {
    T v;
    std::memcpy(&v, base + off, sizeof v);
    return v;
}

/// T4. Reads the slot file as plain bytes after steps of a worker, and compares the fields with expected values.
///
/// The magic is checked before the first test. All the other fields are checked while a runner is running, and some of
/// them while its result is being reported, while a second runner is running, and when the worker is idle. At the end,
/// all bytes from 48 to the end of the file must be zero. The offsets and phase numbers are written out here, and not
/// taken from Slot.hpp, so that a change to one that the test checks is noticed. The number of the phase `Building` is
/// not checked.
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
    eco_output_text("");   // Before `begin`, so it is not captured.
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

/// T5. Runs one id without a slot and then ends the input. Checks that `next` returns a `Stop` and that the result file
/// then holds two frames, the first of them a PassRun. A second worker, whose input ends before the config line, must
/// return an empty string from `start`.
///
/// The text of the `done` line and the kind of the second frame are not checked.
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
    p.line();   // The `done` line. Only its marker is checked.
    const std::string results = readFile(dir / "results-0.bin");
    auto frames = framesOf(results);
    check(frames.size() == 2 && frames[0].header.kind == F::FrameKind::PassRun, "flushed before Stop");
    Piped q;
    q.closeInput();
    check(q.io->start().empty(), "start at end of input gives an empty line");
}

/// T6. Runs `runTestRunnerExitChild` in a new process and checks what it left behind when it called `std::exit(1)` in
/// the middle of the runner of id 2.
///
/// Checks the exit code, the `ready` line, the frames of ids 0 and 1, the log file with the text of the unfinished
/// runner, and the slot. The exit handler does not end the command, so there is no RangeDone frame.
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
    std::exit(1);   // `Debug.todo` and `eco_crash` also end the process through `std::exit` here.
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
