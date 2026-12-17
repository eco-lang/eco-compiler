//===- Results.hpp - The run's result stream on disk ------------------------===//
//
// What the supervisor keeps of a run, and where (plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-
// reporters.md §3 and §5). Nothing here grows with the number of tests in memory:
//
//   bitmap.bin     ceil(count / 8) bytes, mapped: bit `id` is set when a result of test `id` is known;
//   records.jsonl  one line per non-passing result (per result with --record-all or the console's -v listing),
//                  without the reporter text: {"id","sub","status","labels":[innermost..],"durationMs","failures",
//                  "todos","distributionReports","log":{"file","offset","bytes"}|null,"crash":{...}|null}
//                  ("kind" too, for an indexed test whose own tree used only/skip);
//   summary.json   the counters, written last.
//
// `FrameReader` reads a worker's result file (ResultFrames.hpp) incrementally with positioned reads in 1 MiB chunks.
// `WorkerRecord` is a decoded Record frame payload (plan 10 §6.1).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_RESULTS_H
#define ECO_TEST_RESULTS_H

#include "MappedFile.hpp"
#include "ResultFrames.hpp"

#include "json/JsonTape.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Elm::EcoTest {

/**
 * Reads the frames of one worker's result file, from where it last stopped.
 */
class FrameReader {
public:
    FrameReader() = default;
    ~FrameReader();
    FrameReader(const FrameReader&) = delete;
    FrameReader& operator=(const FrameReader&) = delete;

    // Opens `path` for reading. Returns false with `error` set when it cannot be opened.
    bool open(const std::filesystem::path& path, std::string& error);

    // Tells whether a file is open.
    bool isOpen() const { return fd_ >= 0; }

    // Decodes the frames from the current offset up to byte `limit` of the file, calling `onFrame` for each, and
    // moves the offset past them. With `exact`, the frames must end exactly at `limit` (a worker's `done` promises
    // that); otherwise (after a crash) reading stops at the first frame that is cut off or malformed, and `limit`
    // may be UINT64_MAX for the whole file. Returns false with `error` set on an IO error, or when `exact` fails.
    bool read(uint64_t limit, bool exact, const std::function<void(const ::EcoTest::Frames::Frame&)>& onFrame,
              std::string& error);

    // The file offset of the next frame.
    uint64_t offset() const { return offset_; }

    // Closes the file.
    void close();

private:
    int fd_ = -1;           // The result file.
    uint64_t offset_ = 0;   // Bytes consumed.
    std::string buffer_;    // Bytes read past `offset_` that do not yet make a whole frame.
};

/**
 * A worker's Record frame payload, decoded (plan 10 §6.1).
 */
struct WorkerRecord {
    JsonTape::Document doc;            // The parsed JSON.
    std::string status;                // "pass", "fail" or "todo".
    bool failed = false;               // Result.summary's failed count.
    bool todo = false;                 // Result.summary's todo count.
    bool hasText = false;              // "text" is a string.
    std::string text;                  // The active reporter's text.
    std::optional<std::string> kind;   // "Only" or "Skipping", for an indexed test's own tree.

    // Parses `payload`. Returns false with `error` set when it is not a record object.
    bool parse(std::string_view payload, std::string& error);
};

/**
 * The run's counters (summary.json).
 */
struct Counters {
    uint64_t passed = 0;
    uint64_t failed = 0;      // Failing results, crashes and timeouts included.
    uint64_t todo = 0;
    uint64_t crashed = 0;     // Tests that crashed their worker (also counted in failed).
    uint64_t timedOut = 0;    // Tests killed at the timeout (also counted in failed).
    uint64_t filtered = 0;    // Ids the filter removed (indexed suites).
    uint64_t results = 0;     // Results, each once.
    uint64_t durationNs = 0;  // The sum of the per-test durations.
    std::array<uint64_t, ::EcoTest::Frames::kHistogramBuckets> histogram{};  // RangeDone's buckets, summed.
};

/**
 * Where a record's captured logs are.
 */
struct LogRef {
    std::string file;     // The worker's log file name, relative to the results directory.
    uint64_t offset = 0;
    uint64_t bytes = 0;
};

/**
 * The supervisor's crash or timeout details for records.jsonl.
 */
struct CrashFields {
    std::string kind;                // "debugTodo", "runtimeError", "stackOverflow", "segfault", "outOfMemory",
                                     // "fatal", "killed", "timeout", "signal", "exit".
    std::optional<int> exit;         // The exit code, when the worker exited.
    std::optional<int> signal;       // The signal, when it was killed by one.
    std::string stderrTail;          // The last lines of its stderr.
};

/**
 * The files of the results directory that the supervisor writes: bitmap.bin, records.jsonl, summary.json.
 */
class ResultStore {
public:
    ResultStore() = default;
    ~ResultStore();
    ResultStore(const ResultStore&) = delete;
    ResultStore& operator=(const ResultStore&) = delete;

    // Creates the bitmap for `count` ids and records.jsonl in `dir`. Returns false with `error` set on failure.
    bool open(const std::filesystem::path& dir, uint64_t count, std::string& error);

    // Sets the bit of `id` (ids outside [0, count) are ignored).
    void setBit(int64_t id);

    // Sets the bits of ids [first, first + n).
    void setRange(int64_t first, uint64_t n);

    // The number of bits set.
    uint64_t popcount() const;

    // The first id of the half-open `ranges` whose bit is clear, if any.
    std::optional<uint64_t> firstClear(const std::vector<std::pair<uint64_t, uint64_t>>& ranges) const;

    // Appends a records.jsonl line for a worker record.
    void writeRecordLine(int64_t id, int32_t sub, const WorkerRecord& record, double durationMs,
                         const std::optional<LogRef>& log);

    // Appends a records.jsonl line for a crash or timeout record.
    void writeCrashLine(int64_t id, int32_t sub, const std::vector<std::string>& labels, double durationMs,
                        const std::string& description, const std::optional<LogRef>& log, const CrashFields& crash);

    // Flushes records.jsonl. Returns false when a write failed.
    bool flush();

    // The path of records.jsonl.
    const std::filesystem::path& recordsPath() const { return recordsPath_; }

    // Unmaps the bitmap and closes records.jsonl.
    void close();

private:
    // Appends one line to records.jsonl.
    void writeLine(const std::string& line);

    MappedFile bitmap_;                   // bitmap.bin.
    uint64_t count_ = 0;                  // The ids it covers.
    std::filesystem::path recordsPath_;   // records.jsonl.
    std::FILE* records_ = nullptr;        // Open records.jsonl, with a 1 MiB buffer.
    bool writeFailed_ = false;            // A records.jsonl write failed.
};

// Writes `json` (one JSON object) to `path` with a trailing newline. Returns false with `error` set on failure.
bool writeTextFile(const std::filesystem::path& path, const std::string& text, std::string& error);

} // namespace Elm::EcoTest

#endif // ECO_TEST_RESULTS_H
