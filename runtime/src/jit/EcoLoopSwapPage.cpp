//===- EcoLoopSwapPage.cpp - The swap page of hot loop swapping -----------===//

#include "EcoLoopSwapPage.h"

#include "CodeSlab.h"

#include "llvm/Support/Process.h"

#include <atomic>
#include <cassert>

namespace eco::jit {

namespace {
/// Returns the word at `p`, read with a relaxed atomic load. JIT code may be writing the
/// word at the same time.
uint64_t relaxedLoad(const uint64_t *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }

/// The loop word's value for "no entry will come", and the smallest value that is an
/// entry's address. They must equal `kLoopWordNever` and `kLoopWordLimit` of
/// `EcoObjectLowering.h`, which this file does not include.
constexpr uint64_t kNever = 65535, kLimit = 65536;
} // namespace

std::unique_ptr<SwapPage> SwapPage::create(CodeSlab &slab, uint32_t units, uint32_t areaWords,
                                           std::string &error) {
    const uint64_t page = llvm::sys::Process::getPageSizeEstimate();
    const uint64_t want = 8ull * areaWords + 16ull * (units ? units : 1);
    const uint64_t bytes = (want + page - 1) / page * page;
    llvm::sys::MemoryBlock block = slab.allocate(bytes);
    if (!block.base()) {
        error = slab.exhaustedMessage(bytes);
        return nullptr;
    }
    std::unique_ptr<SwapPage> p(new SwapPage());
    p->base_ = reinterpret_cast<uint64_t>(block.base());
    p->bytes_ = bytes;
    p->units_ = units;
    p->areaWords_ = areaWords;
    return p;
}

void SwapPage::arm(uint32_t u, const uint64_t *table) {
    if (u < units_)
        __atomic_store_n(reinterpret_cast<uint64_t *>(wordAddress(u)),
                         reinterpret_cast<uint64_t>(table), __ATOMIC_RELEASE);
}

bool SwapPage::armed(uint32_t u) const {
    return !lazy_ && u < units_ && relaxedLoad(reinterpret_cast<const uint64_t *>(wordAddress(u))) != 0;
}

uint64_t SwapPage::transfers(uint32_t u) const {
    if (lazy_)
        return loopWords(u) ? relaxedLoad(reinterpret_cast<const uint64_t *>(regionAddress(u))) : 0;
    return u < units_ ? relaxedLoad(reinterpret_cast<const uint64_t *>(wordAddress(u) + 8)) : 0;
}

std::unique_ptr<SwapPage> SwapPage::createLazy(CodeSlab &slab, uint32_t areaWords,
                                               const std::vector<uint32_t> &wordsPerUnit,
                                               std::string &error) {
    std::vector<uint64_t> region(wordsPerUnit.size(), 0);
    uint64_t words = (uint64_t)areaWords + 2;   // The area, the requests word and the wait word.
    for (size_t u = 0; u < wordsPerUnit.size(); ++u)
        if (wordsPerUnit[u]) {
            region[u] = words;
            words += 1 + (uint64_t)wordsPerUnit[u];
        }
    const uint64_t page = llvm::sys::Process::getPageSizeEstimate();
    const uint64_t bytes = (8 * words + page - 1) / page * page;
    llvm::sys::MemoryBlock block = slab.allocate(bytes);
    if (!block.base()) {
        error = slab.exhaustedMessage(bytes);
        return nullptr;
    }
    std::unique_ptr<SwapPage> p(new SwapPage());
    p->base_ = reinterpret_cast<uint64_t>(block.base());
    p->bytes_ = bytes;
    p->units_ = (uint32_t)wordsPerUnit.size();
    p->areaWords_ = areaWords;
    p->lazy_ = true;
    p->regionWord_ = std::move(region);
    p->loopWords_ = wordsPerUnit;
    return p;
}

void SwapPage::wantLoop(uint32_t u, uint32_t k, uint64_t countdown) {
    if (lazy_ && k < loopWords(u) && countdown >= 1 && countdown < kNever)
        __atomic_store_n(reinterpret_cast<uint64_t *>(loopWordAddress(u, k)), countdown, __ATOMIC_RELAXED);
}

void SwapPage::armLoop(uint32_t u, uint32_t k, uint64_t address) {
    assert(address >= kLimit && "a loop entry's address is above the word's states (HEAP_108)");
    if (lazy_ && k < loopWords(u) && address >= kLimit)
        __atomic_store_n(reinterpret_cast<uint64_t *>(loopWordAddress(u, k)), address, __ATOMIC_RELEASE);
}

void SwapPage::neverLoop(uint32_t u, uint32_t k) {
    if (lazy_ && k < loopWords(u))
        __atomic_store_n(reinterpret_cast<uint64_t *>(loopWordAddress(u, k)), kNever, __ATOMIC_RELAXED);
}

uint64_t SwapPage::loopWord(uint32_t u, uint32_t k) const {
    return lazy_ && k < loopWords(u) ? relaxedLoad(reinterpret_cast<const uint64_t *>(loopWordAddress(u, k)))
                                     : 0;
}

uint64_t SwapPage::requests() const {
    return lazy_ ? __atomic_load_n(reinterpret_cast<const uint64_t *>(requestsAddress()), __ATOMIC_ACQUIRE)
                 : 0;
}

void SwapPage::setWait(bool on) {
    if (lazy_)
        __atomic_store_n(reinterpret_cast<uint64_t *>(waitAddress()), on ? 1 : 0, __ATOMIC_RELEASE);
}

void LoopRequestScanner::add(const Site &site) {
    std::lock_guard<std::mutex> lock(mutex_);
    list_.push_back(site);
    added_ = true;
}

std::vector<LoopRequestScanner::Site> LoopRequestScanner::scan(bool always) {
    std::vector<Site> seen;
    std::lock_guard<std::mutex> lock(mutex_);
    // Read before the loop words, so that they show the requests already counted, as
    // `SwapPage::requests` explains. A request made after this load changes the requests
    // word again, so a later scan finds it if this one does not.
    const uint64_t now = page_.requests();
    if (!always && !added_ && now == last_)
        return seen;
    last_ = now;
    added_ = false;
    size_t keep = 0;
    for (const Site &s : list_) {
        if (page_.loopWord(s.unit, s.k) == 0)
            seen.push_back(s);
        else
            list_[keep++] = s;
    }
    list_.resize(keep);
    return seen;
}

size_t LoopRequestScanner::wanted() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return list_.size();
}

} // namespace eco::jit
