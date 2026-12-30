//===- CodeSlab.cpp - One reserved region for all JIT memory --------------===//

#include "CodeSlab.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Process.h"

#include <algorithm>
#include <cstdlib>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace eco::jit {

namespace {

/// Returns the size of a page in bytes.
uint64_t pageSize() {
    static const uint64_t p = llvm::sys::Process::getPageSizeEstimate();
    return p;
}

/// Returns the smallest multiple of `a` that is at least `n`.
uint64_t roundUp(uint64_t n, uint64_t a) { return (n + a - 1) / a * a; }
/// Returns the largest multiple of `a` that is at most `n`.
uint64_t roundDown(uint64_t n, uint64_t a) { return n / a * a; }

/// Makes every page that [lo, hi) touches readable, and executable if `exec` is
/// set or else writable. Returns false if the system refuses. An empty range
/// succeeds.
bool protect(uint8_t *lo, uint8_t *hi, bool exec) {
    if (lo >= hi)
        return true;
    uint64_t a = roundDown(reinterpret_cast<uint64_t>(lo), pageSize());
    uint64_t b = roundUp(reinterpret_cast<uint64_t>(hi), pageSize());
#if defined(_WIN32)
    DWORD old;
    // A reserved page must be committed before it can be given a protection.
    // Pages that are committed already may be in the range too.
    if (!VirtualAlloc(reinterpret_cast<void *>(a), b - a, MEM_COMMIT, PAGE_READWRITE))
        return false;
    return VirtualProtect(reinterpret_cast<void *>(a), b - a,
                          exec ? PAGE_EXECUTE_READ : PAGE_READWRITE, &old) != 0;
#else
    return mprotect(reinterpret_cast<void *>(a), b - a,
                    exec ? (PROT_READ | PROT_EXEC) : (PROT_READ | PROT_WRITE)) == 0;
#endif
}

} // namespace

llvm::Expected<uint64_t> codeSlabBytesFromEnvironment() {
    const char *e = std::getenv("ECO_RUN_CODE_SLAB_MB");
    if (!e)
        return kDefaultCodeSlabBytes;
    unsigned long long mb = 0;
    llvm::StringRef s(e);
    if (s.empty() || s.getAsInteger(10, mb) || mb < 1 || mb > (kMaxCodeSlabBytes >> 20))
        return llvm::createStringError(std::errc::invalid_argument,
                                       "ECO_RUN_CODE_SLAB_MB must be a number of MiB from 1 to "
                                       "2048, not '%s'",
                                       e);
    return (uint64_t)mb << 20;
}

llvm::Expected<std::unique_ptr<CodeSlab>> CodeSlab::create(uint64_t bytes) {
    if (bytes == 0 || bytes > kMaxCodeSlabBytes)
        return llvm::createStringError(std::errc::invalid_argument,
                                       "JIT code slab size %llu is not in 1..%llu bytes",
                                       (unsigned long long)bytes,
                                       (unsigned long long)kMaxCodeSlabBytes);
    bytes = roundUp(bytes, pageSize());
    std::unique_ptr<CodeSlab> slab(new CodeSlab());
#if defined(_WIN32)
    void *p = VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_NOACCESS);
    if (!p)
        return llvm::createStringError(std::errc::not_enough_memory,
                                       "cannot reserve the JIT code slab (%llu bytes)",
                                       (unsigned long long)bytes);
#else
    void *p = mmap(nullptr, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
        return llvm::createStringError(std::errc::not_enough_memory,
                                       "cannot reserve the JIT code slab (%llu bytes)",
                                       (unsigned long long)bytes);
#endif
    slab->base_ = static_cast<uint8_t *>(p);
    slab->size_ = bytes;
    return std::move(slab);
}

CodeSlab::~CodeSlab() {
    if (!base_)
        return;
#if defined(_WIN32)
    VirtualFree(base_, 0, MEM_RELEASE);
#else
    munmap(base_, size_);
#endif
}

bool CodeSlab::makeWritable(uint8_t *lo, uint8_t *hi) {
    if (!protect(lo, hi, /*exec=*/false))
        return false;
    if (!pages_.empty() && lo < hi)
        for (uint64_t i = (uint64_t)(lo - base_) / pageSize(),
                      e = roundUp((uint64_t)(hi - base_), pageSize()) / pageSize();
             i < e; ++i) {
            pages_[i].protection = PageState::ReadWrite;
            pages_[i].codeMadeWritable |= pages_[i].code;
        }
    return true;
}

bool CodeSlab::makeExecutable(uint8_t *lo, uint8_t *hi) {
    if (!protect(lo, hi, /*exec=*/true))
        return false;
    if (!pages_.empty() && lo < hi)
        for (uint64_t i = (uint64_t)(lo - base_) / pageSize(),
                      e = roundUp((uint64_t)(hi - base_), pageSize()) / pageSize();
             i < e; ++i) {
            pages_[i].protection = PageState::ReadExecute;
            pages_[i].dataMadeExecutable |= pages_[i].data;
        }
    return true;
}

void CodeSlab::markPages(uint64_t lo, uint64_t hi, bool PageState::*flag) {
    if (pages_.empty() || lo >= hi)
        return;
    for (uint64_t i = lo / pageSize(), e = roundUp(hi, pageSize()) / pageSize(); i < e; ++i)
        pages_[i].*flag = true;
}

void CodeSlab::trackPages() {
    std::lock_guard<std::mutex> lock(mutex_);
    pages_.assign(size_ / pageSize(), PageState{});
}

std::vector<CodeSlab::PageState> CodeSlab::pageStates() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pages_;
}

llvm::sys::MemoryBlock CodeSlab::allocate(uint64_t bytes) {
    bytes = roundUp(bytes == 0 ? 1 : bytes, pageSize());
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t start = roundUp(low_, pageSize());
    if (start + bytes > size_ - roundUp(high_, pageSize()))
        return llvm::sys::MemoryBlock();
    uint8_t *p = base_ + start;
    if (!makeWritable(p, p + bytes))
        return llvm::sys::MemoryBlock();
    low_ = start + bytes;
    return llvm::sys::MemoryBlock(p, bytes);
}

uint8_t *CodeSlab::allocateCode(uint64_t bytes, unsigned align) {
    if (align == 0)
        align = 16;
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t start = roundUp(low_, align);
    uint64_t end = start + (bytes == 0 ? 1 : bytes);
    if (end > size_ - roundUp(high_, pageSize()))
        return nullptr;
    uint8_t *p = base_ + start;
    const bool prepared = start >= codeWritableLo_ && end <= codeWritableHi_;
    if (!prepared && !makeWritable(p, base_ + end))
        return nullptr;
    low_ = end;
    return p;
}

bool CodeSlab::sealCode(uint8_t *p, uint64_t bytes) {
    if (bytes == 0)
        return true;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!makeExecutable(p, p + bytes))
        return false;
    // Inside a link window the pages are not marked yet: `endLink` marks the
    // code of the whole window if it succeeds.
    if (codeWritableHi_ == 0)
        markPages((uint64_t)(p - base_), (uint64_t)(p - base_) + bytes, &PageState::code);
    llvm::sys::Memory::InvalidateInstructionCache(p, bytes);
    return true;
}

uint8_t *CodeSlab::allocateData(uint64_t bytes, unsigned align) {
    if (align == 0)
        align = 16;
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t top = size_ - high_;
    if (bytes > top)
        return nullptr;
    uint64_t start = roundDown(top - bytes, align);
    if (start < roundUp(low_, pageSize()))
        return nullptr;
    uint64_t newHigh = size_ - start;
    if (newHigh > dataMapped_) {
        uint64_t mappedLo = size_ - roundUp(newHigh, pageSize());
        if (!makeWritable(base_ + mappedLo, base_ + size_ - dataMapped_))
            return nullptr;
        dataMapped_ = roundUp(newHigh, pageSize());
    }
    high_ = newHigh;
    markPages(start, start + std::max<uint64_t>(bytes, 1), &PageState::data);
    return base_ + start;
}

std::string CodeSlab::prepareLink(uint64_t bytes, LinkPlacement placement) {
    std::lock_guard<std::mutex> lock(mutex_);
    // Rounding the code end up to a page boundary cannot pass the lowest page of
    // data, because the allocating functions keep code and data on separate pages.
    // So a full slab stays full, and no check for room is needed.
    if (placement == LinkPlacement::FreshPages)
        low_ = roundUp(low_, pageSize());
    const uint64_t gapLo = roundUp(low_, pageSize());
    const uint64_t gapHi = size_ - roundUp(high_, pageSize());
    if (bytes == 0 || gapLo >= gapHi)
        return "";
    // The link may put all of `bytes` into code or all of it into data, so each
    // side gets pages for the whole amount, and the two may overlap in the gap.
    const uint64_t codeLo = roundDown(low_, pageSize());
    const uint64_t codeHi = std::min(roundUp(low_ + bytes, pageSize()), gapHi);
    if (codeHi > codeLo && !makeWritable(base_ + codeLo, base_ + codeHi))
        return "cannot make " + std::to_string(codeHi - codeLo) +
               " bytes of the JIT code slab writable (out of memory?)";
    codeWritableLo_ = low_;
    codeWritableHi_ = codeHi;
    const uint64_t dataLo = std::max(gapLo, roundDown(size_ - high_ - std::min(bytes, size_ - high_), pageSize()));
    const uint64_t newMapped = size_ - dataLo;
    if (newMapped > dataMapped_) {
        if (!makeWritable(base_ + dataLo, base_ + size_ - dataMapped_))
            return "cannot make " + std::to_string(newMapped - dataMapped_) +
                   " bytes of the JIT code slab writable (out of memory?)";
        dataMapped_ = newMapped;
    }
    return "";
}

bool CodeSlab::endLink() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (codeWritableHi_ == 0)
        return true;
    // The first page is included even if the link allocated no code:
    // `prepareLink` made it writable, and it may hold earlier code.
    const uint64_t lo = roundDown(codeWritableLo_, pageSize());
    const uint64_t hi = roundUp(low_, pageSize());
    const uint64_t codeLo = codeWritableLo_;
    codeWritableLo_ = codeWritableHi_ = 0;
    if (hi <= lo)
        return true;
    if (!makeExecutable(base_ + lo, base_ + hi))
        return false;
    markPages(codeLo, low_, &PageState::code);
    llvm::sys::Memory::InvalidateInstructionCache(base_ + lo, hi - lo);
    return true;
}

uint64_t CodeSlab::freeBytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t lo = roundUp(low_, pageSize()), hi = roundUp(high_, pageSize());
    return lo + hi >= size_ ? 0 : size_ - lo - hi;
}

uint64_t CodeSlab::usedBytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return low_ + high_;
}

std::pair<uint64_t, uint64_t> CodeSlab::range() const {
    uint64_t b = reinterpret_cast<uint64_t>(base_);
    return {b, b + size_};
}

bool CodeSlab::contains(uint64_t address, uint64_t bytes) const {
    auto [lo, hi] = range();
    return address >= lo && address <= hi && bytes <= hi - address;
}

std::string CodeSlab::exhaustedMessage(uint64_t need) const {
    return std::string(kExhaustedPrefix) + "an object needs up to " + std::to_string(need) + " bytes, " +
           std::to_string(freeBytes()) + " of " + std::to_string(size_) +
           " are free; set ECO_RUN_CODE_SLAB_MB (at most 2048)";
}

} // namespace eco::jit
