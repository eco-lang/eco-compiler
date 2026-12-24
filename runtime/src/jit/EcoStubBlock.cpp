//===- EcoStubBlock.cpp - Stubs, lazy entries and slots of the lazy JIT ---===//

#include "EcoStubBlock.h"

#include "EcoSlot.h"

#include "llvm/Support/Memory.h"
#include "llvm/Support/Process.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32)
/// Registers the FDE at the given address with the unwinder. The FDE must stay in
/// place until it is deregistered.
extern "C" void __register_frame(void *);
/// Ends the registration of the FDE at the given address, which must be the one
/// passed to `__register_frame`.
extern "C" void __deregister_frame(void *);
#endif

namespace eco::jit {

namespace {

/// The size of an x86-64 stub in bytes, two bytes of padding included.
constexpr uint64_t kX86StubBytes = 8;
/// The size of an x86-64 lazy entry in bytes, four bytes of padding included.
constexpr uint64_t kX86LazyBytes = 16;
/// The size of an arm64 stub in bytes: four instructions.
constexpr uint64_t kArm64StubBytes = 16;
/// The size of an arm64 lazy entry in bytes: four instructions.
constexpr uint64_t kArm64LazyBytes = 16;
/// The number of arm64 lazy entries that share one copy of the resolver cell. They
/// take 64 KiB, well within the 1 MiB that the 19-bit word offset of their `ldr`
/// can reach.
constexpr uint32_t kArm64EntriesPerCell = 4096;
/// The size of the unwind part in bytes, on either architecture: a CIE and an FDE
/// of 24 bytes each, and a terminator of 8.
constexpr uint64_t kUnwindBytes = 56;

/// Returns the smallest multiple of `a` that is at least `n`. `a` must not be 0.
uint64_t roundUp(uint64_t n, uint64_t a) { return (n + a - 1) / a * a; }

/// Writes `v` to the 4 bytes at `p`, which need not be aligned, in the host's byte
/// order.
void put32(uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4); }
/// Writes `v` to the 8 bytes at `p`, which need not be aligned, in the host's byte
/// order.
void put64(uint8_t *p, uint64_t v) { std::memcpy(p, &v, 8); }

#if defined(__x86_64__) || defined(_M_X64)
/// Whether this file is compiled for x86-64, which selects the x86-64 stub layout.
constexpr bool kHostX86 = true;
#else
/// Whether this file is compiled for x86-64, which selects the x86-64 stub layout.
constexpr bool kHostX86 = false;
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
/// Whether this file is compiled for arm64, which selects the arm64 stub layout.
constexpr bool kHostArm64 = true;
#else
/// Whether this file is compiled for arm64, which selects the arm64 stub layout.
constexpr bool kHostArm64 = false;
#endif

/// Returns the offset in bytes of the arm64 lazy entry `k` from the first one,
/// where `k` counts from 0 within the block. Each full group of
/// `kArm64EntriesPerCell` entries before it is followed by 16 bytes, which hold a
/// copy of the resolver cell and padding.
uint64_t arm64LazyOffset(uint32_t k) {
    uint32_t group = k / kArm64EntriesPerCell, inGroup = k % kArm64EntriesPerCell;
    return (uint64_t)group * (kArm64EntriesPerCell * kArm64LazyBytes + 16) +
           (uint64_t)inGroup * kArm64LazyBytes;
}

} // namespace

namespace stublayout {

void writeX86Code(uint8_t *code, uint64_t codeAddr, uint64_t lazyOffset, uint64_t slotsAddr,
                  uint32_t first, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k) {
        // stub: jmp *slot(%rip); int3; int3
        uint8_t *s = code + k * kX86StubBytes;
        uint64_t sAddr = codeAddr + k * kX86StubBytes;
        uint64_t slot = slotsAddr + 8 + 8 * (uint64_t)k;
        s[0] = 0xff;
        s[1] = 0x25;
        put32(s + 2, (uint32_t)(int32_t)((int64_t)slot - (int64_t)(sAddr + 6)));
        s[6] = 0xcc;
        s[7] = 0xcc;
        // lazy entry: mov $i, %r11d; jmp *cell(%rip); int3 x 4
        uint8_t *e = code + lazyOffset + k * kX86LazyBytes;
        uint64_t eAddr = codeAddr + lazyOffset + k * kX86LazyBytes;
        e[0] = 0x41;
        e[1] = 0xbb;
        put32(e + 2, first + k);
        e[6] = 0xff;
        e[7] = 0x25;
        put32(e + 8, (uint32_t)(int32_t)((int64_t)slotsAddr - (int64_t)(eAddr + 12)));
        std::memset(e + 12, 0xcc, 4);
    }
    for (uint64_t p = count * kX86StubBytes; p < lazyOffset; ++p)
        code[p] = 0xcc;
}

void writeX86Unwind(uint8_t *u, uint64_t unwindAddr, uint64_t codeAddr, uint64_t codeBytes) {
    static const uint8_t cie[24] = {
        0x14, 0x00, 0x00, 0x00,   // length 20
        0x00, 0x00, 0x00, 0x00,   // CIE id
        0x01,                     // version
        'z', 'R', 0x00,           // augmentation "zR"
        0x01,                     // code alignment 1
        0x78,                     // data alignment -8
        0x10,                     // return address column 16 (rip)
        0x01,                     // augmentation data length
        0x1b,                     // FDE encoding pcrel | sdata4
        0x0c, 0x07, 0x08,         // DW_CFA_def_cfa rsp, 8
        0x90, 0x01,               // DW_CFA_offset rip, cfa-8
        0x00, 0x00,               // DW_CFA_nop
    };
    std::memcpy(u, cie, sizeof cie);
    uint8_t *f = u + 24;
    put32(f + 0, 20);                                            // FDE length
    put32(f + 4, 28);                                            // CIE pointer: from this field back to `u`
    put32(f + 8, (uint32_t)(int32_t)((int64_t)codeAddr - (int64_t)(unwindAddr + 32)));
    put32(f + 12, (uint32_t)codeBytes);                          // pc_range
    f[16] = 0x00;                                                // augmentation data length
    std::memset(f + 17, 0x00, 7);                                // DW_CFA_nop
    put32(u + 48, 0);                                            // terminator
    put32(u + 52, 0);
}

uint64_t arm64LazyBytes(uint32_t count) {
    if (count == 0)
        return 0;
    return arm64LazyOffset(count - 1) + kArm64LazyBytes + 16;   // + the last group's cell copy
}

void writeArm64Code(uint8_t *code, uint64_t codeAddr, uint64_t lazyOffset, uint64_t slotsAddr,
                    uint32_t first, uint32_t count, uint64_t resolver) {
    for (uint32_t k = 0; k < count; ++k) {
        uint8_t *s = code + k * kArm64StubBytes;
        uint64_t sAddr = codeAddr + k * kArm64StubBytes;
        uint64_t slot = slotsAddr + 8 + 8 * (uint64_t)k;
        int64_t pages = (int64_t)(slot >> 12) - (int64_t)(sAddr >> 12);
        uint32_t immlo = (uint32_t)pages & 3, immhi = ((uint32_t)(pages >> 2)) & 0x7ffff;
        put32(s + 0, 0x90000000u | (immlo << 29) | (immhi << 5) | 16);           // adrp x16, slot
        put32(s + 4, 0xf9400000u | ((uint32_t)((slot & 0xfff) / 8) << 10) | (16 << 5) | 16);  // ldr x16, [x16, off]
        put32(s + 8, 0xd61f0200u);                                                 // br x16
        put32(s + 12, 0xd4200000u);                                                // brk #0
    }
    const uint64_t lazyBase = lazyOffset;
    for (uint32_t k = 0; k < count; ++k) {
        uint64_t off = lazyBase + arm64LazyOffset(k);
        uint8_t *e = code + off;
        uint64_t eAddr = codeAddr + off;
        uint32_t group = k / kArm64EntriesPerCell;
        uint32_t groupEnd = std::min(count, (group + 1) * kArm64EntriesPerCell);
        uint64_t cellOff = lazyBase + arm64LazyOffset(groupEnd - 1) + kArm64LazyBytes;
        uint64_t cellAddr = codeAddr + cellOff;
        uint32_t i = first + k;
        put32(e + 0, 0x52800000u | ((i & 0xffff) << 5) | 17);           // movz w17, #lo
        put32(e + 4, 0x72a00000u | ((i >> 16) << 5) | 17);              // movk w17, #hi, lsl 16
        int64_t words = ((int64_t)cellAddr - (int64_t)(eAddr + 8)) / 4;
        put32(e + 8, 0x58000000u | (((uint32_t)words & 0x7ffff) << 5) | 16);   // ldr x16, cell
        put32(e + 12, 0xd61f0200u);                                     // br x16
        if (k + 1 == groupEnd) {
            // The group's cell copy, then two `brk #0` as padding.
            put64(code + cellOff, resolver);
            put32(code + cellOff + 8, 0xd4200000u);
            put32(code + cellOff + 12, 0xd4200000u);
        }
    }
    (void)slotsAddr;
}

void writeArm64Unwind(uint8_t *u, uint64_t unwindAddr, uint64_t codeAddr, uint64_t codeBytes) {
    static const uint8_t cie[24] = {
        0x14, 0x00, 0x00, 0x00,   // length 20
        0x00, 0x00, 0x00, 0x00,   // CIE id
        0x01,                     // version
        'z', 'R', 0x00,           // augmentation "zR"
        0x01,                     // code alignment 1
        0x78,                     // data alignment -8
        0x1e,                     // return address column 30 (x30)
        0x01,                     // augmentation data length
        0x1b,                     // FDE encoding pcrel | sdata4
        0x0c, 0x1f, 0x00,         // DW_CFA_def_cfa sp, 0
        0x08, 0x1e,               // DW_CFA_same_value x30
        0x00, 0x00,               // DW_CFA_nop
    };
    std::memcpy(u, cie, sizeof cie);
    uint8_t *f = u + 24;
    put32(f + 0, 20);
    put32(f + 4, 28);
    put32(f + 8, (uint32_t)(int32_t)((int64_t)codeAddr - (int64_t)(unwindAddr + 32)));
    put32(f + 12, (uint32_t)codeBytes);
    f[16] = 0x00;
    std::memset(f + 17, 0x00, 7);
    put32(u + 48, 0);
    put32(u + 52, 0);
}

} // namespace stublayout

StubBlock::Layout StubBlock::layoutFor(uint32_t count) {
    Layout l;
    if (kHostX86) {
        l.stubBytes = count * kX86StubBytes;
        l.lazyOffset = roundUp(l.stubBytes, 16);
        l.lazyBytes = count * kX86LazyBytes;
    } else if (kHostArm64) {
        l.stubBytes = count * kArm64StubBytes;
        l.lazyOffset = roundUp(l.stubBytes, 16);
        l.lazyBytes = stublayout::arm64LazyBytes(count);
    } else {
        return l;
    }
    l.codeBytes = l.lazyOffset + l.lazyBytes;
    l.unwindBytes = kUnwindBytes;
    l.slotBytes = 8 + 8 * (uint64_t)count;
    return l;
}

llvm::Expected<std::unique_ptr<StubBlock>>
StubBlock::create(CodeSlab &slab, llvm::ArrayRef<IndexedFunction> functions, uint32_t first,
                  uint32_t count, const void *resolver) {
    if ((uint64_t)first + count > functions.size())
        return llvm::createStringError(std::errc::invalid_argument,
                                       "stub block range past the program index");
    const Layout l = layoutFor(count);
    if (l.codeBytes == 0 && count > 0)
        return llvm::createStringError(std::errc::not_supported,
                                       "the lazy JIT has no stub layout for this target");
    const uint64_t page = llvm::sys::Process::getPageSizeEstimate();
    const uint64_t codePart = roundUp(std::max<uint64_t>(l.codeBytes, 1), page);
    const uint64_t unwindPart = roundUp(l.unwindBytes, page);
    const uint64_t slotPart = roundUp(l.slotBytes, page);
    llvm::sys::MemoryBlock all = slab.allocate(codePart + unwindPart + slotPart);
    if (!all.base())
        return llvm::createStringError(std::errc::not_enough_memory, "%s",
                                       slab.exhaustedMessage(codePart + unwindPart + slotPart).c_str());
    std::unique_ptr<StubBlock> b(new StubBlock());
    b->first_ = first;
    b->count_ = count;
    b->slab_ = slab.range();
    uint8_t *base = static_cast<uint8_t *>(all.base());
    const uint64_t baseAddr = reinterpret_cast<uint64_t>(base);
    b->code_ = {baseAddr, baseAddr + l.codeBytes};
    b->lazy_ = baseAddr + l.lazyOffset;
    b->unwind_ = {baseAddr + codePart, baseAddr + codePart + l.unwindBytes};
    b->slots_ = {baseAddr + codePart + unwindPart, baseAddr + codePart + unwindPart + l.slotBytes};
    uint8_t *slots = base + codePart + unwindPart;

    if (kHostX86) {
        stublayout::writeX86Code(base, baseAddr, l.lazyOffset, b->slots_.first, first, count);
        stublayout::writeX86Unwind(base + codePart, b->unwind_.first, baseAddr, l.codeBytes);
    } else {
        stublayout::writeArm64Code(base, baseAddr, l.lazyOffset, b->slots_.first, first, count,
                                   reinterpret_cast<uint64_t>(resolver));
        stublayout::writeArm64Unwind(base + codePart, b->unwind_.first, baseAddr, l.codeBytes);
    }
    put64(slots, reinterpret_cast<uint64_t>(resolver));
    for (uint32_t k = 0; k < count; ++k)
        put64(slots + 8 + 8 * (uint64_t)k, b->lazyEntryAddress(first + k));

    using llvm::sys::Memory;
    // `protectMappedMemory` also invalidates the instruction cache when it makes pages executable, so nothing here does
    // it separately.
    if (std::error_code ec = Memory::protectMappedMemory(llvm::sys::MemoryBlock(base, codePart),
                                                         Memory::MF_READ | Memory::MF_EXEC))
        return llvm::createStringError(ec, "cannot make the stub block executable");
    if (std::error_code ec = Memory::protectMappedMemory(
            llvm::sys::MemoryBlock(base + codePart, unwindPart), Memory::MF_READ))
        return llvm::createStringError(ec, "cannot make the stub block's unwind data read-only");
#if !defined(_WIN32)
    b->fde_ = base + codePart + 24;   // the FDE follows the 24 bytes of the CIE
    __register_frame(b->fde_);
#endif
    return std::move(b);
}

StubBlock::~StubBlock() {
#if !defined(_WIN32)
    if (fde_)
        __deregister_frame(fde_);
#endif
}

uint64_t StubBlock::stubAddress(uint32_t i) const {
    return code_.first + (uint64_t)(i - first_) * (kHostX86 ? kX86StubBytes : kArm64StubBytes);
}

uint64_t StubBlock::slotAddress(uint32_t i) const {
    return slots_.first + 8 + 8 * (uint64_t)(i - first_);
}

uint64_t StubBlock::lazyEntryAddress(uint32_t i) const {
    uint32_t k = i - first_;
    return lazy_ + (kHostX86 ? (uint64_t)k * kX86LazyBytes : arm64LazyOffset(k));
}

uint64_t StubBlock::slotValue(uint32_t i) const {
    return slotLoad(reinterpret_cast<const uint64_t *>(slotAddress(i)));
}

void StubBlock::publish(uint32_t i, uint64_t body) {
    slotStore(reinterpret_cast<uint64_t *>(slotAddress(i)), body);
}

void StubBlock::redirect(uint32_t i, uint64_t body) {
    const char *why = nullptr;
    if (i < first_ || i - first_ >= count_)
        why = "which this stub block does not cover";
    else if (slotValue(i) == lazyEntryAddress(i))
        why = "whose slot holds its lazy entry";
    else if (body < slab_.first || body >= slab_.second)
        why = "to a body outside the code slab";
    if (why) {
        std::fprintf(stderr, "[jit] FATAL: redirect of function %" PRIu32 " %s (HEAP_105)\n", i, why);
        std::fflush(nullptr);
        std::abort();
    }
    slotStore(reinterpret_cast<uint64_t *>(slotAddress(i)), body);
}

JitObject StubBlock::describe(llvm::ArrayRef<IndexedFunction> functions) const {
    JitObject o;
    o.name = kStubObjectName;
    o.code.push_back(code_);
    o.data.push_back(unwind_);
    o.data.push_back(slots_);
    const uint64_t stubSize = kHostX86 ? kX86StubBytes : kArm64StubBytes;
    const uint64_t lazySize = kHostX86 ? kX86LazyBytes : kArm64LazyBytes;
    o.symbols.reserve(3 * (size_t)count_);
    for (uint32_t k = 0; k < count_; ++k) {
        const uint32_t i = first_ + k;
        const std::string &n = functions[i].name;
        o.symbols.push_back({n, stubAddress(i), stubSize, true});
        o.symbols.push_back({"__eco_lazy." + n, lazyEntryAddress(i), lazySize, true});
        o.symbols.push_back({"__eco_slot." + n, slotAddress(i), 8, false});
    }
    return o;
}

void StubBlock::dump(llvm::ArrayRef<IndexedFunction> functions, std::string &bytes,
                     std::string &text) {
    const uint32_t count = (uint32_t)functions.size();
    const uint64_t page = 4096;
    const uint64_t stubBytes = count * kX86StubBytes;
    const uint64_t lazyOffset = roundUp(stubBytes, 16);
    const uint64_t codeBytes = lazyOffset + count * kX86LazyBytes;
    const uint64_t codePart = roundUp(std::max<uint64_t>(codeBytes, 1), page);
    const uint64_t unwindPart = page;
    const uint64_t slotBytes = 8 + 8 * (uint64_t)count;
    const uint64_t slotPart = roundUp(slotBytes, page);
    bytes.assign(codePart + unwindPart + slotPart, '\0');
    auto *p = reinterpret_cast<uint8_t *>(bytes.data());
    const uint64_t slotsAddr = codePart + unwindPart;
    stublayout::writeX86Code(p, 0, lazyOffset, slotsAddr, 0, count);
    stublayout::writeX86Unwind(p + codePart, codePart, 0, codeBytes);
    for (uint32_t k = 0; k < count; ++k)
        put64(p + slotsAddr + 8 + 8 * (uint64_t)k, lazyOffset + k * kX86LazyBytes);
    char line[256];
    text.clear();
    std::snprintf(line, sizeof line,
                  "# x86-64 stub block for %u functions, slab at 0\n"
                  "code 0x0-0x%llx (stubs 0x0, lazy entries 0x%llx)\nunwind 0x%llx-0x%llx\n"
                  "slots 0x%llx-0x%llx (resolver cell 0x%llx)\n",
                  count, (unsigned long long)codeBytes, (unsigned long long)lazyOffset,
                  (unsigned long long)codePart, (unsigned long long)(codePart + kUnwindBytes),
                  (unsigned long long)slotsAddr, (unsigned long long)(slotsAddr + slotBytes),
                  (unsigned long long)slotsAddr);
    text += line;
    for (uint32_t k = 0; k < count; ++k) {
        std::snprintf(line, sizeof line, "%u stub 0x%llx lazy 0x%llx slot 0x%llx %s\n", k,
                      (unsigned long long)(k * kX86StubBytes),
                      (unsigned long long)(lazyOffset + k * kX86LazyBytes),
                      (unsigned long long)(slotsAddr + 8 + 8 * (uint64_t)k),
                      functions[k].name.c_str());
        text += line;
    }
}

} // namespace eco::jit
