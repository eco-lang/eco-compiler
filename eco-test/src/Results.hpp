//===- Results.hpp - The run's result stream on disk ------------------------===//
//
// A run can have more tests than should be held in memory, so its results are kept in files. This component reads the
// files in which worker processes deliver results, and writes the files in which the run's own account of them is kept.
//
// `ResultFrames.hpp` defines the terms used here (worker, supervisor, id, sub, frame) and the format that is read.
//
// Reading: `FrameReader` takes the frames of one worker's result file in steps, while the file is still growing.
// `WorkerRecord` is the decoded payload of a Record frame, the kind that describes one result in detail.
//
// Writing: `ResultStore` keeps two files in the results directory.
//
//   bitmap.bin     One bit per id, set when a result of that id is known. Id i is bit i % 8, counted from the least
//                  significant, of byte i / 8. The file is mapped into memory. There is none if the run has no ids.
//   records.jsonl  One JSON object per line, for each result that the store is told to record. (`Supervisor` normally
//                  leaves out tests that passed.) The members are:
//                    {"id","sub","status","labels":[innermost..outermost],"durationMs","failures":[..],"todos":[..],
//                     "distributionReports":[..],"log":{"file","offset","bytes"}|null,
//                     "crash":{"kind","exit":<n>|null,"signal":<n>|null,"stderrTail"}|null,"kind"}
//                  "status", "failures", "todos", "distributionReports" and the last "kind" are as in the record JSON
//                  of `ResultFrames.hpp`, and "kind" is likewise often absent. The text made for the reporter is left
//                  out. "log" says where the result's Debug.log text is, as `LogRef` does, and "crash" holds
//                  `CrashFields`.
//
// `writeTextFile` is separate from the store: it writes a text of the caller's to a file of the caller's choice.
//
// `Counters` holds the totals of a run. Nothing in this component adds to them.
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

/// A reader of one worker's result file, which goes on from where it last stopped.
///
/// It is either open, holding a file descriptor and a position in the file, or closed. It starts closed. The descriptor
/// is released by `close`, by the destructor, or by a further call of `open`. A reader can be neither copied nor moved.
class FrameReader {
public:
    /// Creates a closed reader.
    FrameReader() = default;
    ~FrameReader();
    FrameReader(const FrameReader&) = delete;
    FrameReader& operator=(const FrameReader&) = delete;

    /// Opens `path` for reading from its first byte, after closing any file that was open.
    ///
    /// Returns false, with the reason in `error`, if the file cannot be opened. The reader is then closed. On success
    /// `error` is not changed.
    bool open(const std::filesystem::path& path, std::string& error);

    /// Returns whether a file is open.
    bool isOpen() const { return fd_ >= 0; }

    /// Calls `onFrame` for each complete frame from `offset()` up to byte `limit` of the file, in file order, and moves
    /// `offset()` past them.
    ///
    /// `limit` is a position in the file, not a number of bytes to read. Without `exact`, `UINT64_MAX` stands for no
    /// limit. After a call that failed or met a malformed frame, `limit` must not be smaller than it was in that call.
    ///
    /// With `exact`, the frames must end exactly at `limit`, as they do at the size that a worker's `done` line gives.
    /// Without it, reading also ends successfully at the end of the file or at a frame that is cut off or malformed,
    /// which suits the file of a worker that crashed. `offset()` is then the start of that frame.
    ///
    /// Returns false, with the reason in `error`, if no file is open, if reading fails, or if `exact` is not met. The
    /// frames before the fault may have been passed to `onFrame` already, and are not passed again by a later call. On
    /// success `error` is not changed.
    ///
    /// The payload of a frame is valid only during the call of `onFrame`, which must not use this reader to open, read
    /// or close. `onFrame` is called on the calling thread, before `read` returns.
    bool read(uint64_t limit, bool exact, const std::function<void(const ::EcoTest::Frames::Frame&)>& onFrame,
              std::string& error);

    /// Returns the position in the file of the first byte after the frames that `read` has taken. It is 0 after a
    /// successful `open`, and keeps its value when the file is closed.
    uint64_t offset() const { return offset_; }

    /// Closes the file. Does nothing if none is open.
    void close();

private:
    int fd_ = -1;           ///< Owned by this object. -1 when closed.
    uint64_t offset_ = 0;
    std::string buffer_;    ///< Bytes of the file already read, the first of them at `offset_`.
};

/// The details of one result, decoded from the payload of a Record frame. `ResultFrames.hpp` describes the JSON.
///
/// The members other than `doc` are copies of what `parse` found in it. The rest, such as the labels and the failures,
/// is only in `doc`.
struct WorkerRecord {
    JsonTape::Document doc;            ///< The whole payload.
    std::string status;                ///< "pass", "fail" or "todo".
    bool failed = false;               ///< The result has a failure. It can have a todo as well.
    bool todo = false;                 ///< The result has a todo. It can have a failure as well.
    bool hasText = false;              ///< The reporter made a text for this result. The text may be empty.
    std::string text;                  ///< That text, or empty if there is none.
    std::optional<std::string> kind;   ///< The record's "kind". Absent if the record has none.

    /// Replaces this record with the one in `payload`.
    ///
    /// Returns false, with the reason in `error`, if `payload` is not a JSON object with one of the three statuses. The
    /// members are then of no use. On success `error` is not changed. The other members of the JSON are not checked: a
    /// missing or mistyped one counts as false or absent here, and is left as it is in `doc`.
    bool parse(std::string_view payload, std::string& error);
};

/// The totals of a run.
///
/// A result with both a failure and a todo can count in both `failed` and `todo`, so `passed`, `failed` and `todo` can
/// add up to more than `results`.
struct Counters {
    uint64_t passed = 0;
    uint64_t failed = 0;      ///< Includes crashes and timeouts.
    uint64_t todo = 0;
    uint64_t crashed = 0;     ///< Tests blamed for a crash of their worker, without those in `timedOut`.
    uint64_t timedOut = 0;    ///< Tests blamed for taking too long, so that their worker was killed.
    uint64_t filtered = 0;    ///< Ids without runners, as when the filter removed them. From the RangeDone frames.
    uint64_t results = 0;     ///< One id can have several.
    uint64_t durationNs = 0;  ///< The sum over the results, so it can exceed the time the run took.
    /// Results by duration, summed from the RangeDone frames, whose buckets `ResultFrames.hpp` describes. The results
    /// of a command that was cut short are missing, because it has no such frame.
    std::array<uint64_t, ::EcoTest::Frames::kHistogramBuckets> histogram{};
};

/// The part of a worker's log file that holds the Debug.log text of one result.
struct LogRef {
    std::string file;     ///< The file's name, relative to the results directory.
    uint64_t offset = 0;  ///< Where the text starts, in bytes.
    uint64_t bytes = 0;   ///< The length of the text. `ResultStore` treats 0 as no text.
};

/// How a worker ended when a test crashed it or ran out of time: the "crash" member of a line of records.jsonl.
struct CrashFields {
    /// The cause, as far as it could be told: "debugTodo", "runtimeError", "stackOverflow", "segfault",
    /// "outOfMemory", "fatal", "killed", "timeout", "signal" or "exit". "signal" and "exit" are the causes with no
    /// name of their own. Nothing here checks the value. If how the worker ended is not known, `exit` and `signal`
    /// are both absent, and the cause is "timeout" after a timeout and otherwise "exit".
    std::string kind;
    std::optional<int> exit;         ///< The exit code. Absent if the worker did not end by exiting.
    std::optional<int> signal;       ///< The signal, or on Windows the NTSTATUS error code. Absent if there was none.
    /// Text from near the end of the worker's stderr. It can include lines from its stdout, and a statistics report
    /// printed by the runtime is normally left out.
    std::string stderrTail;
};

/// The record of a run's results on disk: which ids have a result, and a line of detail for each result given to it.
/// The comment at the top of this file describes its two files, bitmap.bin and records.jsonl.
///
/// A store starts closed and is opened by `open`. It is closed by `close`, by the destructor, or by a further call of
/// `open`, and its files stay on disk. It can be neither copied nor moved.
///
/// The bitmap and the lines are independent: recording a line does not set the id's bit. Lines are buffered, and a
/// failure to write one is reported only by `flush`, so `flush` must be called before closing if failures matter.
class ResultStore {
public:
    /// Creates a closed store.
    ResultStore() = default;
    ~ResultStore();
    ResultStore(const ResultStore&) = delete;
    ResultStore& operator=(const ResultStore&) = delete;

    /// Creates the two files in the directory `dir`, which must exist, for the ids 0 to `count` - 1. Files already
    /// there under those names lose their contents, except that a bitmap.bin is left alone if `count` is 0.
    ///
    /// The bits start as `MappedFile::create` leaves the bytes of a new file, which on POSIX systems is all clear.
    ///
    /// Returns false, with the reason in `error`, if a file cannot be created. The store must then be opened again
    /// before anything but `close` is used. On success `error` is not changed.
    bool open(const std::filesystem::path& dir, uint64_t count, std::string& error);

    /// Records that a result of `id` is known. An id outside the range given to `open` is ignored. The store must not
    /// have been closed since.
    void setBit(int64_t id);

    /// Records that results of the `n` ids from `first` on are known.
    ///
    /// Ids from the `count` given to `open` on are ignored, but `first` itself must not be greater than `count`, and
    /// `first + n` must not overflow. This is not checked, and breaking it can write outside the bitmap. A negative
    /// `first` makes the call do nothing. The store must not have been closed since `open`.
    void setRange(int64_t first, uint64_t n);

    /// Returns the number of ids recorded as having a result, or 0 when closed. It reads the whole bitmap.
    uint64_t popcount() const;

    /// Returns the first id in `ranges` that is not recorded as having a result, or nothing if all are.
    ///
    /// Each range is a first id and the id after its last. They are searched in the order given, and ids from the
    /// `count` given to `open` on are passed over. The store must not have been closed since `open`.
    std::optional<uint64_t> firstClear(const std::vector<std::pair<uint64_t, uint64_t>>& ranges) const;

    /// Appends a line to records.jsonl for the result `sub` of `id`, with the details in `record`.
    ///
    /// The store must be open. `record` must have been filled by a successful `parse`. Its labels, failures, todos and
    /// distribution reports are taken from `record.doc` without being checked, and are empty lists if missing. They are
    /// printed anew, so a number in them may be written differently than in the payload. `durationMs` must be finite.
    /// "log" is null if `log` is absent or has a length of 0, and "crash" is null.
    void writeRecordLine(int64_t id, int32_t sub, const WorkerRecord& record, double durationMs,
                         const std::optional<LogRef>& log);

    /// Appends a line to records.jsonl for a test blamed for the end of its worker, by a crash or a timeout.
    ///
    /// The store must be open. The status is "fail", and the one failure has `description` as its text. `labels` are
    /// the test's, innermost first. `sub` is written as given, so it can be negative where the runner is not known.
    /// `durationMs` must be finite. "log" is null if `log` is absent or has a length of 0.
    void writeCrashLine(int64_t id, int32_t sub, const std::vector<std::string>& labels, double durationMs,
                        const std::string& description, const std::optional<LogRef>& log, const CrashFields& crash);

    /// Hands the buffered lines to the system. Returns false if this or any earlier write since `open` has failed.
    /// After such a failure further lines are dropped.
    bool flush();

    /// Returns the path of records.jsonl, which is empty before the first `open` and is kept after `close`. The
    /// reference is valid for the life of the store, and `open` changes the path it refers to.
    const std::filesystem::path& recordsPath() const { return recordsPath_; }

    /// Closes both files. Does nothing if the store is closed. An error while writing out the last lines is ignored.
    void close();

private:
    /// Appends `line` and a line break to records.jsonl. Does nothing if the file is not open or a write has failed.
    void writeLine(const std::string& line);

    MappedFile bitmap_;                   ///< Closed if `count_` is 0.
    uint64_t count_ = 0;                  ///< The number of ids given to `open`. `close` does not reset it.
    std::filesystem::path recordsPath_;
    std::FILE* records_ = nullptr;        ///< records.jsonl, owned by this object. Null when closed.
    bool writeFailed_ = false;            ///< A write to `records_` has failed. Only a successful `open` clears it.
};

/// Makes `text` and a line break the contents of the file `path`, creating it or replacing what it held.
///
/// Returns false, with a message in `error`, if the file cannot be opened or written. It may then be left empty or
/// incomplete. On success `error` is not changed.
bool writeTextFile(const std::filesystem::path& path, const std::string& text, std::string& error);

} // namespace Elm::EcoTest

#endif // ECO_TEST_RESULTS_H
