//===- ResultFrames.hpp - the worker protocol and the result file --------===//
//
// eco-test runs a project's tests in worker processes, so that a test that crashes or hangs does not take the tool
// down with it. This component is the format in which a worker and the supervisor, the process that started it,
// exchange commands and results.
//
// Commands and results have separate channels. Short text lines on the worker's standard input and output say what to
// run and how far the worker has got: that is the protocol. The results themselves go to a file, as binary frames. A
// `done` line ties the two together, by saying how many bytes of the file are complete.
//
// The header defines the constants, the encoder and the decoder of the file, and this comment describes the protocol
// lines. The native worker (eco-test/package/cpp/TestRunner/TestRunnerCore.cpp) uses the definitions. The JVM worker
// (TestRunner.java), the JavaScript worker (TestRunner.js) and the test script eco-test/tests/worker/drive.py repeat
// the format by hand, so a change here must be made there too. The JSON of a `ready` line and of a record is written in
// eco-test/package/src/Eco/Test/Worker.elm.
//
// Terms:
//   runner         one runnable test, with its labels.
//   id             the number of a test. The tests of a run have the ids 0 .. count - 1.
//   plain test     a test that the worker has as a runner from the start. Its id has one runner.
//   indexed suite  a suite whose tests are built one at a time, each when it is needed. One of its ids can turn out to
//                  have several runners, or none.
//   sub            the position of a runner among the runners of its id, from 0. One result belongs to one (id, sub).
//
// ---------------------------------------------------------------------------------------------------------------
// The protocol
// ---------------------------------------------------------------------------------------------------------------
//
// The worker's stdin, stdout and stderr are pipes to the supervisor. Stderr is not part of the protocol. It carries
// crash reports, warnings and the Debug.log output made outside a test.
//
// Supervisor -> worker (stdin), one command per line, after a first line that is the config:
//   the config, one JSON object:
//     {"version":1,"worker":<w>,"seed":<u32>,"fuzz":<n>,"filter":null|"<pattern>",
//      "report":"consoleColor"|"consoleNoColor"|"consoleDebug"|"json"|"junit"|"exercism",
//      "verbosity":<n>,"recordAll":<bool>,"results":"<path>","log":"<path>","slot":"<path>"}
//     "worker" is the worker's index. "fuzz" is the number of runs of a fuzz test that does not set its own. "filter"
//     keeps the tests that have a label containing the pattern as a substring. It is not applied to tests marked with
//     `only`.
//     The worker creates the results and log files, or empties them if they exist. The log file receives the Debug.log
//     text of the tests. The slot, a small shared file that says which test is running (Slot.hpp), must exist already.
//     An empty "slot" makes the worker run without one.
//   run <a> <b>     Run the ids a .. b-1, each from sub 0, in ascending order.
//   resume <i> <s>  Run id i from sub s on. The runners before s are not run. The supervisor sends this for an indexed
//                   id, for example after runner s - 1 crashed.
//   labels <i>      Write a Labels frame for id i. This runs nothing, and does not move the worker's place in the
//                   plain tests, which are quick to find only in ascending order.
//   stop            Write out what is pending and exit with status 0. The end of stdin means the same.
//
// Worker -> supervisor (stdout). The worker is not the only writer of its stdout: a runtime can print statistics or
// warnings there. So every protocol line starts with `kLineMarker`, written <M> below, and ends with a newline, and
// the worker hands the whole line to the system in one write, repeating only for a part that was not taken. The
// supervisor files anything else with the worker's stderr output.
//   <M>ready <count> <json>
//       Sent once, after start-up. <count> is the number of ids, and <json> is
//       {"kind":"Plain"|"Only"|"Skipping"|"Invalid","plain":P,"suites":[{"name","first","size","queued"}...]}
//       with "error" as well when the kind is "Invalid". An invalid run has count 0.
//       The plain tests have the ids [0, P), and a suite has [first, first + size). A suite without tests still has
//       one id, and so size 1; its test is the failure that elm-test gives for an empty `Test.concat`.
//       "queued" is false for every suite when the kind is "Only": the run is then restricted to the plain tests
//       marked with `only`.
//       If the worker finds a name used twice at the top level of a project that has indexed suites, the run is one
//       id (P = 1, no suites), whose result is elm-test's failure for duplicate names.
//       Each worker of a run announces for itself, and the count and the JSON text must be the same in every `ready`.
//   <M>done <end> <resultsBytes> <logBytes>
//       Sent when a `run`, `resume` or `labels` command is finished. The result file holds exactly resultsBytes
//       bytes of complete frames, and the log file logBytes bytes. <end> is b for `run a b`, i + 1 for `resume i s`,
//       and i for `labels i`.
//   <M>retire <resultsBytes> <logBytes>
//       Sent only by a JVM worker, in place of `done`, when a test overflowed the stack and the worker caught the
//       error. It has written that test's result, and exits with status 0 without finishing the command. The frames
//       say how far it got. The supervisor gives what is left of the command to a new worker, and does not count the
//       exit as a crash of a test.
//
// ---------------------------------------------------------------------------------------------------------------
// The result file
// ---------------------------------------------------------------------------------------------------------------
//
// Each worker process has a result file of its own and only appends to it. The file is a sequence of frames. A frame
// is a header of `kHeaderBytes` bytes followed by a payload, and all numbers are little-endian:
//
//   offset  field
//   0       u8  magic = kFrameMagic
//   1       u8  kind (FrameKind)
//   2       u16 reserved, written as 0
//   4       u32 payloadBytes
//   8       i64 id
//   16      u32 sub
//   20      u32 reserved, written as 0
//   24      u64 durationNs
//   32      u64 logOffset  (where the Debug.log text of this result starts in the log file)
//   40      u64 logBytes   (the length of that text; 0 when the test logged nothing)
//
// Pass and Record frames use the whole header. In the other kinds sub, durationNs, logOffset and logBytes are 0.
//
//   PassRun   Consecutive ids that each passed at sub 0, merged to keep the file small: ids id .. id + count - 1.
//             Payload: u64 count, u64 durationSumNs. The log text of these tests is in the log file, but no frame
//             says where. A run does not extend past a gap in the ids, another frame, or the end of a command. Its
//             last id may have further results, in later frames.
//   Pass      One passing result with sub > 0. No payload.
//   Record    One result with details. Payload: the record JSON below, in UTF-8.
//   Labels    The answer to `labels i`. Payload: a JSON list with one list of labels for each runner of i, the
//             innermost label first.
//   RangeDone The end of a `run` or `resume` command; id is the <end> of its `done`. Payload: u64 filtered (the ids
//             of the command that had no runner, as when the filter removed them), u64 results (the results of the
//             command, every sub counted), then the histogram of their durations, kHistogramBuckets x u64. Bucket k
//             counts durations in [2^k, 2^(k+1)) microseconds, except that bucket 0 starts at 0 and the last bucket
//             has no upper end. A command that is cut short by a crash or by `retire` has no such frame.
//
// After `done` or `retire`, the frames up to resultsBytes are complete. After a crash there may be more, and the last
// of them may be cut off, so a reader takes the frames that `decodeFrames` accepts and ignores the rest.
//
// The record JSON is one object:
//   {"status":"pass"|"fail"|"todo","failed":<bool>,"todo":<bool>,"labels":[innermost..outermost],
//    "durationMs":<float>,"failures":[<elm-test-runner Failure.encode>],"todos":["..."],
//    "distributionReports":[<elm-test-runner encoding>],"logs":["...\n"],"text":"<reporter text>"|null,
//    "kind":"Only"|"Skipping"}
// A result can have both failures and todos. Its status is then "todo", and "failed" and "todo" are both true. "text"
// is the text that the reporter named in the config makes for this result, or null if it makes none. "kind" is present
// only for an indexed test that itself uses `only` or `skip`.
//
// A passing result is a Record, and not part of a PassRun or a Pass, when the reporter has non-empty text for it,
// when "recordAll" is true in the config, or when it has a "kind".
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_RESULT_FRAMES_HPP
#define ECO_TEST_RESULT_FRAMES_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace EcoTest::Frames {

/// The prefix that tells a worker's protocol lines from other text on its standard output. Its first character is the
/// ASCII control character RS (record separator).
inline constexpr std::string_view kLineMarker = "\x1e" "ET1 ";
/// The version of the protocol, sent as "version" in the config line. A worker refuses a config with another version.
inline constexpr int kProtocolVersion = 1;

/// The first byte of every frame. A reader that finds another value there is not at the start of a frame.
inline constexpr uint8_t kFrameMagic = 0xE7;
/// The size of a frame header in bytes.
inline constexpr std::size_t kHeaderBytes = 48;
/// The number of buckets in the duration histogram of a RangeDone frame. The ranges double from one bucket to the next,
/// as `histogramBucket` describes.
inline constexpr std::size_t kHistogramBuckets = 40;

/// What a frame reports, which also decides the form of its payload. The comment at the top of this file gives the
/// payloads.
///
/// The values are stored in result files and repeated by hand in the workers that are not native, so they must not be
/// renumbered. `decodeFrames` and `FrameReader::read` (Results.cpp) test for the range 1 to 5 by number, so a new kind
/// needs a change in both.
enum class FrameKind : uint8_t {
    PassRun = 1,    ///< Consecutive ids that each passed at sub 0.
    Record = 2,     ///< One result with its details as JSON.
    Labels = 3,     ///< The answer to a `labels` command.
    RangeDone = 4,  ///< The end of a `run` or `resume` command, with its totals.
    Pass = 5,       ///< One passing result at a sub above 0.
};

/// The header of a frame, without the magic and the reserved bytes.
struct Header {
    FrameKind kind = FrameKind::Record;
    uint32_t payloadBytes = 0;  ///< Set by `decodeFrames`. `appendFrame` ignores it and uses the payload's size.
    int64_t id = 0;             ///< The first id for a PassRun, the end of the command for a RangeDone.
    uint32_t sub = 0;
    uint64_t durationNs = 0;    ///< Used by Pass and Record. A PassRun has the sum of its durations in its payload.
    uint64_t logOffset = 0;     ///< Used by Pass and Record: where the result's log text starts in the log file.
    uint64_t logBytes = 0;      ///< Used by Pass and Record: the length of that text, 0 if there is none.
};

/// Writes `v` to the 2 bytes at `p`, little-endian. `p` needs no alignment.
inline void putU16(unsigned char* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
/// Writes `v` to the 4 bytes at `p`, little-endian. `p` needs no alignment.
inline void putU32(unsigned char* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i));
}
/// Writes `v` to the 8 bytes at `p`, little-endian. `p` needs no alignment.
inline void putU64(unsigned char* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = uint8_t(v >> (8 * i));
}
/// Reads a little-endian number from the 4 bytes at `p`, which needs no alignment.
inline uint32_t getU32(const unsigned char* p) {
    uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
/// Reads a little-endian number from the 8 bytes at `p`, which needs no alignment.
inline uint64_t getU64(const unsigned char* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

/// Appends to `out` one frame with the fields of `h` and the given payload.
///
/// The payload must be shorter than 4 GiB. Its length is stored in 32 bits, and a longer one is not detected.
inline void appendFrame(std::string& out, const Header& h, std::string_view payload) {
    unsigned char hdr[kHeaderBytes] = {};
    hdr[0] = kFrameMagic;
    hdr[1] = static_cast<uint8_t>(h.kind);
    putU16(hdr + 2, 0);
    putU32(hdr + 4, static_cast<uint32_t>(payload.size()));
    putU64(hdr + 8, static_cast<uint64_t>(h.id));
    putU32(hdr + 16, h.sub);
    putU32(hdr + 20, 0);
    putU64(hdr + 24, h.durationNs);
    putU64(hdr + 32, h.logOffset);
    putU64(hdr + 40, h.logBytes);
    out.append(reinterpret_cast<const char*>(hdr), kHeaderBytes);
    out.append(payload.data(), payload.size());
}

/// Appends `v` to `out` as 8 little-endian bytes, the form of the numbers in PassRun and RangeDone payloads.
inline void appendU64(std::string& out, uint64_t v) {
    unsigned char b[8];
    putU64(b, v);
    out.append(reinterpret_cast<const char*>(b), 8);
}

/// Returns the histogram bucket that counts a duration of `durationNs`, as an index below `kHistogramBuckets`.
///
/// Bucket k counts durations of 2^k up to 2^(k+1) microseconds, the upper end excluded. Bucket 0 also counts shorter
/// ones, and the last bucket all longer ones.
inline std::size_t histogramBucket(uint64_t durationNs) {
    uint64_t us = durationNs / 1000;
    std::size_t k = 0;
    while (us >= 2 && k < kHistogramBuckets - 1) {
        us >>= 1;
        ++k;
    }
    return k;
}

/// A decoded frame.
///
/// `payload` refers to the buffer given to `decodeFrames` and owns nothing. It is valid until that buffer is changed or
/// destroyed.
struct Frame {
    Header header;
    std::string_view payload;
};

/// Returns the complete frames at the start of `data`, and sets `consumed` to the number of bytes they occupy.
///
/// Decoding stops at the first frame that is cut off or whose magic or kind is wrong. `consumed` is then less than
/// `data.size()`, but the result does not say which of these it was. Payloads are not examined. The returned frames
/// refer to the memory of `data`, which must stay unchanged while their payloads are in use.
inline std::vector<Frame> decodeFrames(std::string_view data, std::size_t& consumed) {
    std::vector<Frame> frames;
    std::size_t at = 0;
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
    while (data.size() - at >= kHeaderBytes) {
        const unsigned char* p = bytes + at;
        if (p[0] != kFrameMagic || p[1] < 1 || p[1] > 5) break;
        Frame f;
        f.header.kind = static_cast<FrameKind>(p[1]);
        f.header.payloadBytes = getU32(p + 4);
        f.header.id = static_cast<int64_t>(getU64(p + 8));
        f.header.sub = getU32(p + 16);
        f.header.durationNs = getU64(p + 24);
        f.header.logOffset = getU64(p + 32);
        f.header.logBytes = getU64(p + 40);
        if (data.size() - at - kHeaderBytes < f.header.payloadBytes) break;
        f.payload = data.substr(at + kHeaderBytes, f.header.payloadBytes);
        frames.push_back(f);
        at += kHeaderBytes + f.header.payloadBytes;
    }
    consumed = at;
    return frames;
}

} // namespace EcoTest::Frames

#endif // ECO_TEST_RESULT_FRAMES_HPP
