// The step-7 host of plans/native-port-values.md: the value port API. It drives src/PortBench.elm, as the step-0
// baseline host did over JSON text (its results: baseline-json-2026-12-07.txt; the host was deleted with the JSON
// API), and prints one line per workload:
//
//     <workload> <mode> rounds=<n> total_ms=<t> per_round_us=<u> ok=<bool>
//
// Modes: `echo` keeps exactly what came out (retain: a copy into snapshot space) and sends it back (one copy into
// the heap: the runtime's cost alone); `rebuild` reads the value through cursors into C++ structs and builds it
// again with a snapshot builder (what a host that uses the data pays); `direct` does the same with a direct builder,
// straight into the heap from inside the callback (step 8). Bytes have one path in those modes: read in place,
// answered with an emit from inside the callback. `share` (step 9) is `echo` but for Bytes, which are retained and
// sent back as they are: the blob the host lends at the start is an external body, so the retain shares its buffer
// and so does the delivery, and no round copies it.
//
//     host_values <workload> <echo|rebuild|direct|share> <rounds>      workload: rows doc ascii unicode blob dag

#include <eco/eco_embed.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

struct Row {
    int64_t id;
    std::string name;
    double score;
};
struct Section {
    std::string heading;
    std::vector<int64_t> values;
    std::vector<double> weights;
    std::vector<std::string> tags;
};
struct Doc {
    std::string title;
    std::vector<Section> sections;
};

const eco::Field kId{"id"}, kName{"name"}, kScore{"score"}, kTitle{"title"}, kSections{"sections"},
    kHeading{"heading"}, kValues{"values"}, kWeights{"weights"}, kTags{"tags"}, kOk{"ok"};

std::vector<Row> readRows(const eco::Value& v) {
    std::vector<Row> rows;
    for (const eco::Value& r : v.elements()) rows.push_back({r[kId].asInt(), r[kName].asString(), r[kScore].asFloat()});
    return rows;
}

void writeRows(const std::vector<Row>& rows, eco::Builder& b) {
    b.list([&](eco::Builder& l) {
        for (const Row& r : rows)
            l.record([&](eco::Builder& x) { x.field("id", r.id).field("name", r.name).field("score", r.score); });
    });
}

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

std::mutex mu;
std::condition_variable cv;
bool finished = false;
bool doneOk = false;
bool rebuild = false;
bool direct = false;

void check(const eco::SendResult& r) {
    if (!r) std::fprintf(stderr, "send refused: %s\n", r.message.c_str());
}

// Sends `v` back on `in`: kept as it is (echo), or read and rebuilt (rebuild).
template <class Read, class Write>
void answer(const eco::Port& in, const eco::Value& v, Read read, Write write) {
    if (!rebuild) {
        check(in.send(v.retain()));
    } else {
        const auto data = read(v);   // read everything first: a direct builder's calls may collect
        eco::Builder b = direct ? eco::Builder::direct(in) : eco::Builder{in};
        write(data, b);
        check(in.send(std::move(b)));
    }
}

}  // namespace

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
