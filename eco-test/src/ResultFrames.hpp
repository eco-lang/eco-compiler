//===- ResultFrames.hpp - the worker protocol and the result file --------===//
//
// What an eco-test worker and its supervisor say to each other (plans/eco-0.3.0-elm-explorations-10-eco-test-
// package-and-worker.md §5-§6; the supervisor is plan 11's). The native kernel
// (eco-test/package/cpp/TestRunner/TestRunnerExports.cpp) writes through these definitions; the JVM and JS kernels
// (TestRunner.java, TestRunner.js) write the same bytes and lines by hand, and the tests check all three against
// this file.
//
// ---------------------------------------------------------------------------------------------------------------
// The protocol
// ---------------------------------------------------------------------------------------------------------------
//
// One worker process per worker slot. Its stdin and stdout are pipes from the supervisor; its stderr is a pipe the
// supervisor drains (Debug.log output outside a test, crash reports, runtime warnings go there).
//
// Supervisor -> worker (stdin), one command per line:
//   line 1: the config, one JSON object:
//     {"version":1,"worker":<w>,"seed":<u32>,"fuzz":<n>,"filter":null|"<pattern>",
//      "report":"consoleColor"|"consoleNoColor"|"consoleDebug"|"json"|"junit"|"exercism",
//      "verbosity":<n>,"recordAll":<bool>,"results":"<path>","log":"<path>","slot":"<path>"}
//     The worker creates (truncates) the results and log files; the slot must exist (Slot.hpp). "slot" may be
//     "" to run without one (tests only).
//   run <a> <b>     run ids a .. b-1, each from sub 0, in ascending order
//   resume <i> <s>  run id i from sub s (after a crash inside a multi-runner indexed id)
//   labels <i>      write a Labels frame for id i, running nothing and not moving the plain cursor
//   stop            flush and exit 0. End of input on stdin means the same.
//
// Worker -> supervisor (stdout): every protocol line starts with kLineMarker ("\x1e" "ET1 "), because stdout is not
// the worker's alone (GC statistics builds print to std::cout; a JVM may warn there). Any other stdout line is
// noise, to be copied to the worker's stderr record and otherwise ignored. Each line is written with one write.
//   <M>ready <count> <json>                 once, after start-up. <count> ids in all; <json> is
//       {"kind":"Plain"|"Only"|"Skipping"|"Invalid","plain":P,"suites":[{"name","first","size","queued"}...]}
//       plus "error" for "Invalid". Plain tests are ids [0, P); suite k is [first, first + size) (a suite of size 0
//       has one id, whose test is the empty `Test.concat` failure). "queued": false for every suite when the plain
//       kind is "Only" (elm-test-rs would run only the `only` tests). A duplicate name across plain tests and
//       indexed suites makes a run of exactly one id (P = 1, no suites), whose result is elm-test's failure.
//       Every worker announces; all must agree.
//   <M>done <end> <resultsBytes> <logBytes> after each command: every frame up to resultsBytes of the result file is
//       complete and written, and the log file holds logBytes bytes. <end> is b for `run a b`, i + 1 for
//       `resume i s`, i for `labels i`.
//   <M>retire <resultsBytes> <logBytes>     (JVM only) the worker caught a StackOverflowError in a test (plan 05,
//       ruling M1), wrote that result, and exits 0 now without finishing the command; the supervisor starts a
//       replacement for the rest of the command (the frames say how far it got). No test is blamed.
//
// ---------------------------------------------------------------------------------------------------------------
// The result file
// ---------------------------------------------------------------------------------------------------------------
//
// Per worker, binary, append-only, little-endian. Each frame is a kHeaderBytes header and a payload:
//
//   offset  field
//   0       u8  magic = kFrameMagic
//   1       u8  kind (FrameKind)
//   2       u16 reserved (0)
//   4       u32 payloadBytes
//   8       i64 id
//   16      u32 sub
//   20      u32 reserved (0)
//   24      u64 durationNs
//   32      u64 logOffset  (where this result's captured Debug.log text starts in the log file)
//   40      u64 logBytes   (its length; 0 when the test logged nothing)
//
//   PassRun   id = the first id; ids id .. id + count - 1 each passed at sub 0. Payload: u64 count,
//             u64 durationSumNs. Duration and log fields of the header are 0 (the logs of passes are in the log
//             file, in id order, but not indexed). A run ends at a gap, at any other frame, and at the end of each
//             command. (Plan 10 said "ids that each gave exactly one runner": an id whose later subs follow as Pass
//             or Record frames may also be in a run, for its sub 0.)
//   Record    one result (id, sub) with its record JSON as the payload (UTF-8), see below.
//   Labels    the answer to `labels i`: a JSON list of label lists (innermost label first), one per runner of i.
//   RangeDone id = the end of the command's range (as in `done`). Payload: u64 filtered, u64 results (the
//             results of the command, subs included), then kHistogramBuckets x u64: bucket k counts durations in
//             [2^k, 2^(k+1)) microseconds, bucket 0 also holding durations below 1 µs, the last bucket everything
//             above. Not written for `labels`.
//   Pass      one passing result (id, sub) with sub > 0. No payload.
//
// The supervisor reads only up to the resultsBytes of the last `done`; after a crash it also reads every complete
// frame past it (a frame whose magic is wrong or whose payload is cut off ends the readable part).
//
// The record JSON (one object; how it is reported is plan 11's):
//   {"status":"pass"|"fail"|"todo","failed":<bool>,"todo":<bool>,"labels":[innermost..outermost],
//    "durationMs":<float>,"failures":[<elm-test-runner Failure.encode>],"todos":["..."],
//    "distributionReports":[<elm-test-runner encoding>],"logs":["...\n"],"text":"<reporter text>"|null,
//    "kind":"Only"|"Skipping"}   ("kind" only for an indexed test whose own tree used only/skip)
// A pass gets a Record instead of a PassRun/Pass when the reporter has text for it, with --record-all, or when it
// carries "kind".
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

/// The prefix of every worker protocol line: ASCII RS, then "ET1 ".
inline constexpr std::string_view kLineMarker = "\x1e" "ET1 ";
/// The config line's "version".
inline constexpr int kProtocolVersion = 1;

inline constexpr uint8_t kFrameMagic = 0xE7;
inline constexpr std::size_t kHeaderBytes = 48;
inline constexpr std::size_t kHistogramBuckets = 40;

enum class FrameKind : uint8_t {
    PassRun = 1,
    Record = 2,
    Labels = 3,
    RangeDone = 4,
    Pass = 5,
};

/// A decoded frame header.
struct Header {
    FrameKind kind = FrameKind::Record;
    uint32_t payloadBytes = 0;
    int64_t id = 0;
    uint32_t sub = 0;
    uint64_t durationNs = 0;
    uint64_t logOffset = 0;
    uint64_t logBytes = 0;
};

inline void putU16(unsigned char* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
inline void putU32(unsigned char* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i));
}
inline void putU64(unsigned char* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = uint8_t(v >> (8 * i));
}
inline uint32_t getU32(const unsigned char* p) {
    uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
inline uint64_t getU64(const unsigned char* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

/// Appends one frame to `out`.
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

/// Appends the little-endian u64 `v` to `out` (payload building).
inline void appendU64(std::string& out, uint64_t v) {
    unsigned char b[8];
    putU64(b, v);
    out.append(reinterpret_cast<const char*>(b), 8);
}

/// The duration histogram bucket of `durationNs`.
inline std::size_t histogramBucket(uint64_t durationNs) {
    uint64_t us = durationNs / 1000;
    std::size_t k = 0;
    while (us >= 2 && k < kHistogramBuckets - 1) {
        us >>= 1;
        ++k;
    }
    return k;
}

/// A decoded frame: its header and a view of its payload inside the decoded buffer.
struct Frame {
    Header header;
    std::string_view payload;
};

/// Decodes the complete frames at the start of `data`. Stops at the first frame that is cut off or whose magic or
/// kind is wrong. Returns the frames and sets `consumed` to the bytes they span.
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
