//===- EcoUnitCounters.cpp - Unit entry counters and the counting detector ===//

#include "EcoUnitCounters.h"

#include "CodeSlab.h"

#include "llvm/Support/Process.h"

#include <algorithm>
#include <cstdio>
#include <map>

namespace eco::jit {

namespace {

// A relaxed read of an aligned 8-byte word another thread writes with plain
// stores (JIT code) or relaxed atomic stores (a test's stand-in writer).
inline uint64_t relaxedLoad(const uint64_t *word) {
    return __atomic_load_n(word, __ATOMIC_RELAXED);
}

} // namespace

std::unique_ptr<CounterPage> CounterPage::create(CodeSlab &slab, uint32_t units,
                                                 std::string &error) {
    const uint64_t page = llvm::sys::Process::getPageSizeEstimate();
    const uint64_t want = 8ull * (units ? units : 1);
    const uint64_t bytes = (want + page - 1) / page * page;
    llvm::sys::MemoryBlock block = slab.allocate(bytes);
    if (!block.base()) {
        error = slab.exhaustedMessage(bytes);
        return nullptr;
    }
    std::unique_ptr<CounterPage> p(new CounterPage());
    p->base_ = reinterpret_cast<uint64_t>(block.base());
    p->bytes_ = bytes;
    p->units_ = units;
    return p;
}

uint64_t CounterPage::read(uint32_t u) const {
    return u < units_ ? relaxedLoad(words() + u) : 0;
}

CountSource::CountSource(Config config) : config_(std::move(config)) {
    for (uint32_t u = 0; u < config_.counted.size(); ++u)
        if (config_.counted[u]) {
            pending_.push_back(u);
            countedUnits_ += 1;
        }
    const size_t n = config_.counted.size() ? config_.counted.size() : 1;
    lowBar_ = std::make_unique<std::atomic<uint8_t>[]>(n);
    for (size_t u = 0; u < n; ++u)
        lowBar_[u].store(0, std::memory_order_relaxed);
    const uint64_t full = config_.hotCalls ? config_.hotCalls : 1;
    lowBarCalls_ = std::max<uint64_t>(1, full / kProfileLowBarDivisor);
}

void CountSource::setLowBar(uint32_t unit) {
    if (unit < config_.counted.size())
        lowBar_[unit].fetch_or(1, std::memory_order_relaxed);
}

bool CountSource::lowBarVerdict(uint32_t unit) const {
    return unit < config_.counted.size() && (lowBar_[unit].load(std::memory_order_acquire) & 2) != 0;
}

void CountSource::attach(const uint64_t *words) {
    words_.store(words, std::memory_order_release);
}

bool CountSource::start(std::string &) {
    stopped_.store(false);
    started_.store(true);
    return true;
}

void CountSource::stop() { stopped_.store(true); }

uint64_t CountSource::load(uint32_t unit) const {
    const uint64_t *words = words_.load(std::memory_order_acquire);
    return words ? relaxedLoad(words + unit) : 0;
}

void CountSource::poll(int64_t, std::vector<HotVerdict> &over) {
    if (!started_.load() || !words_.load(std::memory_order_acquire))
        return;
    scans_.fetch_add(1, std::memory_order_relaxed);
    const uint64_t threshold = config_.hotCalls ? config_.hotCalls : 1;
    size_t kept = 0;
    for (size_t k = 0; k < pending_.size(); ++k) {
        const uint32_t u = pending_[k];
        const uint64_t n = load(u);
        const bool low = (lowBar_[u].load(std::memory_order_relaxed) & 1) != 0;
        if (n >= threshold) {
            over.push_back({u, n});
            verdicts_.fetch_add(1, std::memory_order_relaxed);
        } else if (low && n >= lowBarCalls_) {
            // Below the full bar: a class-B verdict (JitRunProfile).
            lowBar_[u].fetch_or(2, std::memory_order_release);
            lowBarVerdicts_.fetch_add(1, std::memory_order_relaxed);
            over.push_back({u, n});
            verdicts_.fetch_add(1, std::memory_order_relaxed);
        } else {
            pending_[kept++] = u;
        }
    }
    pending_.resize(kept);
}

uint64_t CountSource::score(uint32_t unit) const {
    return unit < config_.counted.size() && config_.counted[unit] ? load(unit) : 0;
}

void CountSource::describe(HotLog &log) {
    // The sampler's pairs, all zero, so one reader takes either file; then
    // this source's own.
    log.pairs = {
        {"period_ns", "0"},        {"samples", "0"},         {"weight", "0"},
        {"dropped", "0"},          {"stray", "0"},           {"overlaps", "0"},
        {"log_full", "0"},         {"host_s", "0.000000"},   {"engine_s", "0.000000"},
        {"theta_ms", "0"},         {"tier1_s", "0.000000"},
        {"detect", name()},
        {"hot_calls", std::to_string(config_.hotCalls)},
        {"counted", std::to_string(countedUnits_)},
        {"scans", std::to_string(scans_.load(std::memory_order_relaxed))},
    };
    log.columns = {"samples", "cpu_s"};
    log.tailColumns = {"calls"};
    log.rows.clear();
    for (uint32_t u = 0; u < config_.counted.size(); ++u) {
        if (!config_.counted[u])
            continue;
        const uint64_t n = load(u);
        if (n == 0)
            continue;
        HotLog::Row row;
        row.unit = u;
        row.cells = {"0", "0.000000"};
        row.tail = {std::to_string(n)};
        log.rows.push_back(std::move(row));
    }
}

//===----------------------------------------------------------------------===//
// EitherSource
//===----------------------------------------------------------------------===//

const char *eitherByName(EitherSource::By by) {
    switch (by) {
    case EitherSource::By::Sample: return "sample";
    case EitherSource::By::Count: return "count";
    case EitherSource::By::None: break;
    }
    return "";
}

EitherSource::EitherSource(std::unique_ptr<HotSource> sample, std::unique_ptr<CountSource> count,
                           uint32_t units)
    : sample_(std::move(sample)), count_(std::move(count)), units_(units),
      loops_(std::string(count_->name()) == "count-loops"),
      by_(new std::atomic<uint8_t>[units ? units : 1]) {
    for (uint32_t u = 0; u < (units ? units : 1); ++u)
        by_[u].store((uint8_t)By::None, std::memory_order_relaxed);
}

bool EitherSource::start(std::string &why) {
    // Counting needs nothing from the system; were it ever to refuse, nothing
    // is left armed.
    if (!count_->start(why))
        return false;
    std::string sampleWhy;
    const bool on = sample_->start(sampleWhy);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sampleOff_ = on ? std::string() : (sampleWhy.empty() ? "the sampler did not start" : sampleWhy);
    }
    sampling_.store(on, std::memory_order_release);
    return true;
}

void EitherSource::stop() {
    // The timer first, as under the sampler alone; then the count source
    // marks the next poll as the last.
    sample_->stop();
    sampling_.store(false, std::memory_order_release);
    count_->stop();
}

void EitherSource::take(By source, std::vector<HotVerdict> &over) {
    for (const HotVerdict &v : scratch_) {
        if (v.unit >= units_)
            continue;
        uint8_t none = (uint8_t)By::None;
        // The first source to name a unit gives its verdict.
        if (!by_[v.unit].compare_exchange_strong(none, (uint8_t)source, std::memory_order_relaxed))
            continue;
        (source == By::Sample ? bySample_ : byCount_).fetch_add(1, std::memory_order_relaxed);
        over.push_back(v);
    }
    scratch_.clear();
}

void EitherSource::poll(int64_t nowNs, std::vector<HotVerdict> &over) {
    // A sampling source that never started reports nothing (its `poll`
    // returns at once); one that was stopped still hands over its ring.
    scratch_.clear();
    sample_->poll(nowNs, scratch_);
    take(By::Sample, over);
    count_->poll(nowNs, scratch_);
    take(By::Count, over);
}

std::string EitherSource::sampleOff() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sampleOff_;
}

EitherSource::By EitherSource::by(uint32_t unit) const {
    return unit < units_ ? (By)by_[unit].load(std::memory_order_relaxed) : By::None;
}

uint32_t EitherSource::verdictsBy(By source) const {
    return source == By::Sample  ? bySample_.load(std::memory_order_relaxed)
           : source == By::Count ? byCount_.load(std::memory_order_relaxed)
                                 : 0;
}

void EitherSource::describe(HotLog &log) {
    HotLog s, c;
    sample_->describe(s);
    count_->describe(c);
    // The sampling source's pairs, then the count source's own (those it adds
    // to the sampler's names), then this source's.
    log.pairs = s.pairs;
    for (const auto &pair : c.pairs) {
        bool known = false;
        for (const auto &have : s.pairs)
            known = known || have.first == pair.first;
        if (!known)
            log.pairs.push_back(pair.first == "detect" ? std::make_pair(pair.first, std::string(name()))
                                                       : pair);
    }
    log.pairs.push_back({"sampling", sampleOff().empty() ? "on" : "off"});
    log.pairs.push_back({"by_sample", std::to_string(verdictsBy(By::Sample))});
    log.pairs.push_back({"by_count", std::to_string(verdictsBy(By::Count))});
    log.columns = s.columns;
    log.tailColumns = c.tailColumns;
    log.tailColumns.push_back("by");
    // One row per unit either source has a measure for, in unit order.
    std::map<uint32_t, HotLog::Row> rows;
    for (HotLog::Row &r : s.rows) {
        HotLog::Row &row = rows[r.unit];
        row.unit = r.unit;
        row.cells = std::move(r.cells);
        row.tail.assign(c.tailColumns.size(), "0");
    }
    for (HotLog::Row &r : c.rows) {
        HotLog::Row &row = rows[r.unit];
        if (row.cells.empty()) {
            row.unit = r.unit;
            row.cells = r.cells;   // the count source's zero sample cells
        }
        row.tail = std::move(r.tail);
    }
    log.rows.clear();
    for (auto &[unit, row] : rows) {
        row.tail.push_back(eitherByName(by(unit)));
        log.rows.push_back(std::move(row));
    }
}

} // namespace eco::jit
