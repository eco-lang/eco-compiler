//===- LoweringStats.cpp - Wall-clock phase and MLIR pass timing ----------===//
#include "LoweringStats.h"

#include <atomic>

#include "mlir/Pass/Pass.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/Threading.h"

#include <algorithm>
#include <cstdlib>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif
#include "mlir/IR/BuiltinOps.h"
#include <unordered_map>
#include <vector>

using namespace mlir;

namespace eco {

namespace {
/// The instant timeline seconds are measured from: when this file's static
/// variables are initialised.
const LoweringStats::Clock::time_point kProcessEpoch = LoweringStats::Clock::now();
/// Returns whether `ECO_LOWERING_TIMELINE` was set when first asked.
bool timelineEnabled() {
    static const bool on = ::getenv("ECO_LOWERING_TIMELINE") != nullptr;
    return on;
}
} // namespace

void LoweringStats::timelineMark(llvm::StringRef name, bool begin) {
    if (!timelineEnabled())
        return;
    double t = std::chrono::duration<double>(Clock::now() - kProcessEpoch).count();
    std::string line = llvm::formatv("[timeline] {0:F3} {1} {2}{3}\n", t,
                                     (unsigned long)llvm::get_threadid(), begin ? "+" : "-",
                                     name.trim())
                           .str();
#if defined(_WIN32)
    ::_write(2, line.data(), static_cast<unsigned>(line.size()));
#else
    ::write(2, line.data(), line.size());
#endif
}

namespace {
/// The identifier the next `LoweringStats` takes. It starts at 1 because 0 is
/// what a thread's cache holds before it has cached anything.
std::atomic<uint64_t> gNextStatsGen{1};
} // namespace

LoweringStats::LoweringStats() : gen_(gNextStatsGen++) {}

LoweringStats::Shard &LoweringStats::localShard() {
    // `cached` dangles once the object it came from is destroyed, so it is read
    // only after `cachedGen` has matched.
    thread_local uint64_t cachedGen = 0;
    thread_local Shard *cached = nullptr;
    if (cachedGen == gen_)
        return *cached;
    std::lock_guard<std::mutex> lock(mu_);
    shards_.push_back(std::make_unique<Shard>());
    cached = shards_.back().get();
    cachedGen = gen_;
    return *cached;
}

void LoweringStats::record(llvm::StringRef name, Duration duration) {
    auto &e = localShard().phases[name];
    e.total += duration;
    e.count += 1;
}

void LoweringStats::recordTotal(llvm::StringRef name, Duration total, uint64_t count) {
    auto &e = localShard().phases[name];
    e.total += total;
    e.count += count;
}

LoweringStats::Clock::time_point LoweringStats::processEpoch() { return kProcessEpoch; }

void LoweringStats::recordPass(llvm::StringRef name, Duration duration) {
    auto &e = localShard().passes[name];
    e.total += duration;
    e.count += 1;
}

namespace {

/// Returns `d` as text with two decimals and a unit, padded on the left to
/// `width` display columns. The unit is microseconds (written "µs") below 1 ms,
/// milliseconds below 1 s, and seconds from there on.
std::string formatDuration(LoweringStats::Duration d, int width) {
    using namespace std::chrono;
    double us = duration<double, std::micro>(d).count();
    const char *unit;
    double value;
    // "µ" is two bytes in UTF-8 but one column wide; padding counts columns.
    int extraBytes = 0;
    if (us < 1000.0) {
        value = us;
        unit = "\xC2\xB5s"; // "µs"
        extraBytes = 1;
    } else if (us < 1'000'000.0) {
        value = us / 1000.0;
        unit = "ms";
    } else {
        value = us / 1'000'000.0;
        unit = "s";
    }
    std::string body = llvm::formatv("{0:f2} {1}", value, unit).str();
    int visibleWidth = static_cast<int>(body.size()) - extraBytes;
    if (visibleWidth < width)
        body.insert(body.begin(), width - visibleWidth, ' ');
    return body;
}

/// Returns whether `name` is that of a summary row, which its prefix alone
/// decides.
///
/// The prefix is a convention for callers. A phase that overlaps others but is
/// named without it is summed like any other phase. If summary rows are ever
/// named in another way, this test must be extended to match them.
bool isSummaryPhase(llvm::StringRef name) { return name.starts_with("eco-run: "); }

/// One name with its totals, copied out of a table so that it can be sorted.
struct Row {
    /// Points into the table the row was copied from, which must outlive the row.
    llvm::StringRef name;
    LoweringStats::Duration total;
    uint64_t count;
};

/// Writes `table` to `os` under `title`, sorted by descending time, with a
/// closing total. Writes nothing for an empty table.
///
/// Percentages are of `denom`, or of the table's own sum when `denom` is zero.
/// Summary rows show `-` for their percentage and are left out of the sum and
/// the total. A name longer than 44 bytes is cut to 41 and `...`.
void printSection(llvm::raw_ostream &os, llvm::StringRef title,
                  const llvm::StringMap<LoweringStats::Entry> &table,
                  LoweringStats::Duration denom) {
    if (table.empty())
        return;

    std::vector<Row> rows;
    rows.reserve(table.size());
    LoweringStats::Duration sum{};
    for (const auto &kv : table) {
        rows.push_back({kv.getKey(), kv.getValue().total, kv.getValue().count});
        if (!isSummaryPhase(kv.getKey()))
            sum += kv.getValue().total;
    }
    llvm::sort(rows, [](const Row &a, const Row &b) {
        return a.total > b.total;
    });

    LoweringStats::Duration baseline = denom.count() > 0 ? denom : sum;

    // llvm::format takes only scalars and pointers, so strings are padded here.
    auto padString = [](llvm::StringRef s, size_t width) {
        std::string out = s.str();
        if (out.size() < width)
            out.append(width - out.size(), ' ');
        return out;
    };

    // The width of the time column, in display columns.
    constexpr int kTimeWidth = 12;

    os << "\n" << title << "\n";
    os << "  " << padString("name", 44)
       << padString("time", kTimeWidth)
       << padString(" %", 8)
       << padString("calls", 8) << "\n";
    os << "  " << std::string(72, '-') << "\n";
    for (const auto &r : rows) {
        double pct = baseline.count() > 0
                         ? 100.0 * static_cast<double>(r.total.count()) /
                               static_cast<double>(baseline.count())
                         : 0.0;
        std::string nm = r.name.str();
        if (nm.size() > 44)
            nm = nm.substr(0, 41) + "...";
        os << "  " << padString(nm, 44) << formatDuration(r.total, kTimeWidth);
        if (isSummaryPhase(r.name))
            os << padString("      -", 8);   // As wide as a percentage.
        else
            os << llvm::format("%7.1f%%", pct);
        os << llvm::format("%8llu",
                           static_cast<unsigned long long>(r.count))
           << "\n";
    }
    os << "  " << std::string(72, '-') << "\n";
    os << "  " << padString("total", 44)
       << formatDuration(sum, kTimeWidth) << "\n";
}

/// Writes `phases` and `passes` as CSV to `path`, which is the value of
/// `ECO_LOWERING_STATS_CSV`, as `LoweringStats::print` describes. A file that
/// cannot be opened is reported on `os`. Rows with equal times are in name
/// order. `path` must not be null.
void writeCsv(llvm::raw_ostream &os, const char *path,
              const llvm::StringMap<LoweringStats::Entry> &phases,
              const llvm::StringMap<LoweringStats::Entry> &passes) {
    std::error_code ec;
    llvm::raw_fd_ostream out(path, ec);
    if (ec) {
        os << "ECO_LOWERING_STATS_CSV: cannot write " << path << ": " << ec.message() << "\n";
        return;
    }
    // Returns `s` as a CSV field, quoted if it needs to be.
    auto field = [](llvm::StringRef s) {
        if (s.find_first_of(",\"\n") == llvm::StringRef::npos)
            return s.str();
        std::string q = "\"";
        for (char c : s) {
            if (c == '"')
                q += '"';
            q += c;
        }
        return q + "\"";
    };
    out << "section,name,seconds,calls\n";
    auto section = [&](const char *name, const llvm::StringMap<LoweringStats::Entry> &table) {
        std::vector<Row> rows;
        for (const auto &kv : table)
            rows.push_back({kv.getKey(), kv.getValue().total, kv.getValue().count});
        llvm::sort(rows, [](const Row &a, const Row &b) {
            return a.total != b.total ? a.total > b.total : a.name < b.name;
        });
        for (const auto &r : rows)
            out << name << "," << field(r.name) << ","
                << llvm::format("%.6f", std::chrono::duration<double>(r.total).count()) << ","
                << static_cast<unsigned long long>(r.count) << "\n";
    };
    section("phase", phases);
    section("pass", passes);
}

} // namespace

void LoweringStats::print(llvm::raw_ostream &os) const {
    print(os, "eco-boot-native lowering stats");
}

void LoweringStats::print(llvm::raw_ostream &os, llvm::StringRef title) const {
    std::lock_guard<std::mutex> lock(mu_);

    // The lock keeps new shards from being registered, but does not stop a
    // thread from writing into its own, which is why nothing may be recording.
    llvm::StringMap<Entry> phases_, passes_;
    for (const auto &sh : shards_) {
        for (const auto &kv : sh->phases) {
            auto &e = phases_[kv.getKey()];
            e.total += kv.getValue().total;
            e.count += kv.getValue().count;
        }
        for (const auto &kv : sh->passes) {
            auto &e = passes_[kv.getKey()];
            e.total += kv.getValue().total;
            e.count += kv.getValue().count;
        }
    }

    Duration phaseSum{};
    for (const auto &kv : phases_)
        if (!isSummaryPhase(kv.getKey()))
            phaseSum += kv.getValue().total;

    os << "\n=== " << title << " ===\n";
    printSection(os, "Phases (wall clock):", phases_, phaseSum);
    printSection(os, "MLIR passes (wall clock, may overlap with phases):",
                 passes_, phaseSum);
    os << "\n";

    if (const char *csvPath = ::getenv("ECO_LOWERING_STATS_CSV"); csvPath && *csvPath)
        writeCsv(os, csvPath, phases_, passes_);
}

namespace {

/// A pass instrumentation that records the time of each pass run into a
/// `LoweringStats`, which it keeps a reference to and which must outlive it.
class StatsPassInstrumentation : public PassInstrumentation {
public:
    /// Creates an instrumentation that records into `stats`.
    explicit StatsPassInstrumentation(LoweringStats &stats) : stats_(stats) {}

    void runBeforePass(Pass *pass, Operation *op) override {
        startTimes()[pass] = LoweringStats::Clock::now();
        if (isa<ModuleOp>(op))
            LoweringStats::timelineMark(pass->getName(), /*begin=*/true);
    }

    void runAfterPass(Pass *pass, Operation *op) override {
        finalize(pass);
        if (isa<ModuleOp>(op))
            LoweringStats::timelineMark(pass->getName(), /*begin=*/false);
    }

    void runAfterPassFailed(Pass *pass, Operation *op) override {
        finalize(pass);
    }

private:
    /// The passes now running on one thread, each with the time it started.
    using StartMap = std::unordered_map<Pass *, LoweringStats::Clock::time_point>;

    /// Returns the calling thread's start times, which all instances of this
    /// class share. The reference is valid until that thread ends.
    static StartMap &startTimes() {
        thread_local StartMap m;
        return m;
    }

    /// Records the time since `pass` started on this thread and forgets the
    /// start. Does nothing if no start is known. So a run that ends on another
    /// thread than it began on is not recorded, and of two overlapping runs of
    /// one `Pass` object on one thread only one is.
    void finalize(Pass *pass) {
        auto &m = startTimes();
        auto it = m.find(pass);
        if (it == m.end())
            return;
        auto duration = LoweringStats::Clock::now() - it->second;
        m.erase(it);
        stats_.recordPass(pass->getName(), duration);
    }

    LoweringStats &stats_; ///< Where runs are recorded. Must outlive this object.
};

} // namespace

std::unique_ptr<PassInstrumentation>
LoweringStats::makePassInstrumentation() {
    return std::make_unique<StatsPassInstrumentation>(*this);
}

} // namespace eco
