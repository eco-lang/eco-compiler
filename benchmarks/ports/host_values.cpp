// A benchmark of the port values of the embedding API: how long it takes to pass a value from an Elm program to its
// host and one of the same type back. This is the host. The program is `src/PortBench.elm`, and `run.sh` builds the two
// and runs them.
//
//     host_values <workload> <echo|rebuild|direct|share> <rounds>
//
// The workload names the value: `rows` (a list of records), `doc` (nested records and lists), `ascii` and `unicode`
// (long Strings), `blob` (64 MiB of Bytes) or `dag` (a JSON value whose parts are shared). The program sends the value
// out, the host answers on the matching incoming port, and the program sends it again until `rounds` answers have come.
// It then compares the last answer with what it sent, for `blob` by length only, and reports on the port `done`.
//
// The mode is how the host makes its answer. The terms are those of `eco/eco_embed.h`.
//
//     echo      Retains the value, which makes an owned value that any thread may read, and sends that. The host does
//               no work of its own on the data.
//     rebuild   Reads the value into C++ data and builds it again with a snapshot builder, which makes a value outside
//               the program's heap.
//     direct    As `rebuild`, but with a direct builder, which writes straight into the program's heap from inside the
//               callback.
//     share     As `echo`, except for `blob`.
//
// Two workloads do not follow this list. `dag` is retained in every mode. `blob` is retained only in `share`, where the
// answer shares the buffer that the host lent at the start and the bytes are not copied. In the other modes the host
// reads its bytes in place and copies them once, into an emit made inside the callback.
//
// One line is printed for the run:
//
//     <workload> <mode> rounds=<n> total_ms=<t> per_round_us=<u> ok=<true|false>
//
// The time runs from just before the workload is sent to the program until the program's report has arrived. For `blob`
// it includes filling the buffer. The program's comparison of the last answer is included too, and `per_round_us` is
// the whole time divided by `rounds`.
//
// The arguments are hardly checked. An unknown mode acts as `echo`, and with fewer than one round the program still
// makes one round trip. The host waits for the report without a time limit, so an unknown workload, a send that is
// refused or an exception in a callback leaves it waiting for ever. A refused send is printed to stderr, except for the
// emit that answers `blob`.

#include <eco/eco_embed.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

/// One record of the `rows` workload, copied out of the program.
struct Row {
    int64_t id;
    std::string name;
    double score;
};
/// One section of a `Doc`.
struct Section {
    std::string heading;
    std::vector<int64_t> values;
    std::vector<double> weights;
    std::vector<std::string> tags;
};
/// The value of the `doc` workload, copied out of the program.
struct Doc {
    std::string title;
    std::vector<Section> sections;
};

/// The names of the record fields the host reads. They are kept for the whole run, not made for each read, because an
/// `eco::Field` remembers where it last found its field, which saves a lookup by name for each record.
const eco::Field kId{"id"}, kName{"name"}, kScore{"score"}, kTitle{"title"}, kSections{"sections"},
    kHeading{"heading"}, kValues{"values"}, kWeights{"weights"}, kTags{"tags"}, kOk{"ok"};

/// Returns a copy of the rows in `v`, which must be the value of the `rows` workload.
std::vector<Row> readRows(const eco::Value& v) {
    std::vector<Row> rows;
    for (const eco::Value& r : v.elements()) rows.push_back({r[kId].asInt(), r[kName].asString(), r[kScore].asFloat()});
    return rows;
}

/// Puts `rows` into `b` as one list of records. A build error is kept in `b`.
void writeRows(const std::vector<Row>& rows, eco::Builder& b) {
    b.list([&](eco::Builder& l) {
        for (const Row& r : rows)
            l.record([&](eco::Builder& x) { x.field("id", r.id).field("name", r.name).field("score", r.score); });
    });
}

/// Returns a copy of the document in `v`, which must be the value of the `doc` workload.
Doc readDoc(const eco::Value& v) {
    Doc d;
    d.title = v[kTitle].asString();
    for (const eco::Value& s : v[kSections].elements()) {
        Section sec;
        sec.heading = s[kHeading].asString();
        for (const eco::Value& x : s[kValues].elements()) sec.values.push_back(x.asInt());
        for (const eco::Value& x : s[kWeights].elements()) sec.weights.push_back(x.asFloat());
        for (const eco::Value& x : s[kTags].elements()) sec.tags.push_back(x.asString());
        d.sections.push_back(std::move(sec));
    }
    return d;
}

/// Puts `d` into `b` as one record. A build error is kept in `b`.
void writeDoc(const Doc& d, eco::Builder& b) {
    b.record([&](eco::Builder& r) {
        r.field("title", d.title);
        r.field("sections", [&](eco::Builder& ss) {
            ss.list([&](eco::Builder& l) {
                for (const Section& s : d.sections) {
                    l.record([&](eco::Builder& x) {
                        x.field("heading", s.heading);
                        x.field("values", [&](eco::Builder& f) {
                            f.list([&](eco::Builder& e) { for (int64_t i : s.values) e.put(i); });
                        });
                        x.field("weights", [&](eco::Builder& f) {
                            f.list([&](eco::Builder& e) { for (double w : s.weights) e.put(w); });
                        });
                        x.field("tags", [&](eco::Builder& f) {
                            f.list([&](eco::Builder& e) { for (const std::string& t : s.tags) e.put(t); });
                        });
                    });
                }
            });
        });
    });
}

/// Guards `finished` and `doneOk`, which the `done` callback writes on the eco thread. `main` reads `finished` under
/// it, and `doneOk` without it once `finished` is true, as the program reports only once.
std::mutex mu;
/// Notified when `finished` becomes true.
std::condition_variable cv;
/// Whether the program has reported on `done`.
bool finished = false;
/// Whether the program reported that the last answer matched what it sent.
bool doneOk = false;
/// Whether `answer` reads values and builds them again, as in modes `rebuild` and `direct`, instead of retaining them.
/// The `dag` and `blob` callbacks do not use it. Set before the program starts, and only read after that.
bool rebuild = false;
/// Whether `answer`, when it builds a value again, uses a direct builder instead of a snapshot builder. Set before the
/// program starts, and only read after that.
bool direct = false;

/// Prints a line to stderr if `r` is a refused send, with the reason if `r` holds one. Nothing is sent again.
void check(const eco::SendResult& r) {
    if (!r) std::fprintf(stderr, "send refused: %s\n", r.message.c_str());
}

/// Answers the value `v` on `in`, retained or built again as the mode says. It must be called from the callback that
/// was given `v`.
///
/// `read(v)` must return the data of `v` as a copy that does not refer to the program's heap, and `write(data, b)` must
/// put that data into the builder `b` as one value of `in`'s type. Neither is called when the value is only retained.
template <class Read, class Write>
void answer(const eco::Port& in, const eco::Value& v, Read read, Write write) {
    if (!rebuild) {
        check(in.send(v.retain()));
    } else {
        // Everything is read before the builder is made: a direct builder's calls may collect, which makes `v` stale.
        const auto data = read(v);
        eco::Builder b = direct ? eco::Builder::direct(in) : eco::Builder{in};
        write(data, b);
        check(in.send(std::move(b)));
    }
}

}  // namespace

/// Runs one workload in one mode and prints its result line.
///
/// Returns 0 if the program ended with exit code 0 and reported that the last answer matched, 2 if there are fewer than
/// three arguments, and 1 otherwise.
int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: host_values <workload> <echo|rebuild|direct|share> <rounds>\n");
        return 2;
    }
    const std::string workload = argv[1];
    direct = std::string(argv[2]) == "direct";
    rebuild = direct || std::string(argv[2]) == "rebuild";
    const int rounds = std::atoi(argv[3]);

    const eco::Port start{"start"}, rowsOut{"rowsOut"}, docOut{"docOut"}, textOut{"textOut"}, dagOut{"dagOut"},
        done{"done"}, rowsIn{"rowsIn"}, docIn{"docIn"}, textIn{"textIn"}, dagIn{"dagIn"}, blobOut{"blobOut"},
        blobIn{"blobIn"};

    auto s1 = rowsOut.subscribe([&](const eco::Value& v) { answer(rowsIn, v, readRows, writeRows); });
    auto s2 = docOut.subscribe([&](const eco::Value& v) { answer(docIn, v, readDoc, writeDoc); });
    auto s3 = textOut.subscribe([&](const eco::Value& v) {
        answer(textIn, v, [](const eco::Value& x) { return x.asString(); },
               [](const std::string& s, eco::Builder& b) { b.put(s); });
    });
    auto s4 = dagOut.subscribe([&](const eco::Value& v) { check(dagIn.send(v.retain())); });
    const bool share = std::string(argv[2]) == "share";
    auto s5 = blobOut.subscribe([&](const eco::Value& v) {
        if (share) {
            check(blobIn.send(v.retain()));
            return;
        }
        // `in` stays valid while the payload is filled, because an emit inside a delivery does not collect.
        const std::span<const uint8_t> in = v.asBytes();
        blobIn.emit(in.size(), [in](std::span<uint8_t> out) {
            std::memcpy(out.data(), in.data(), in.size());
            return in.size();
        });
    });
    auto s6 = done.subscribe([&](const eco::Value& v) {
        std::lock_guard<std::mutex> lock(mu);
        doneOk = v[kOk].asBool();
        finished = true;
        cv.notify_all();
    });

    if (eco::start(argc, argv) != 0) {
        std::fprintf(stderr, "start failed: %s\n", eco::lastError());
        return 1;
    }
    const auto t0 = std::chrono::steady_clock::now();
    eco::Builder go{start};
    go.record([&](eco::Builder& r) { r.field("workload", workload).field("rounds", rounds); });
    check(start.send(std::move(go)));
    // The program has no Bytes of its own to send: it waits for these, and then sends them out in every round.
    if (workload == "blob") {
        const size_t n = size_t(64) << 20;
        auto* buf = new uint8_t[n];
        for (size_t i = 0; i < n; ++i) buf[i] = uint8_t(i * 131);
        check(blobIn.sendBuffer(std::span<const uint8_t>(buf, n), [](void* p) { delete[] static_cast<uint8_t*>(p); },
                                buf));
    }
    {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [] { return finished; });
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("%s %s rounds=%d total_ms=%.1f per_round_us=%.1f ok=%s\n", workload.c_str(), argv[2], rounds, ms,
                ms * 1000.0 / rounds, doneOk ? "true" : "false");
    eco::stop();
    return eco::join() == 0 && doneOk ? 0 : 1;
}
