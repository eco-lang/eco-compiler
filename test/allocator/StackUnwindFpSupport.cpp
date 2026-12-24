// The FDEs are written by hand into one block of memory, laid out like an `.eh_frame` section: first a CIE, the record
// that holds what the FDEs share, then the dummy FDEs, then the FDEs of the two sections, and last a record length of 0
// to end the list. The FDEs of the two sections hold the same frame rule, for a function that starts by setting up a
// frame pointer.
//
// That rule is right at any call the function makes, which is where a walk or an exception finds the frame. It is wrong
// once the epilogue has popped `rbp`. It also does not say where the function saved any other register, so an unwinder
// that leaves the frame by it does not restore them.

#include "StackUnwindFpSupport.hpp"

#include "../../runtime/src/allocator/StackUnwind.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
/// Gives the unwinder the FDE at the address passed, which must stay in place until `__deregister_frame`. The unwinder
/// library defines it.
void __register_frame(void*);
/// Takes back the FDE at the address passed, which was given to `__register_frame`. The unwinder library defines it.
void __deregister_frame(void*);

// The linker defines these symbols, because the names of the two sections are C identifiers.
/// The first byte of the `ecoFpRec` section.
extern const unsigned char __start_eco_fpframes[];
/// The address just after the `ecoFpRec` section.
extern const unsigned char __stop_eco_fpframes[];
/// The first byte of the `ecoFpWrapper` section.
extern const unsigned char __start_eco_fpwrap[];
/// The address just after the `ecoFpWrapper` section.
extern const unsigned char __stop_eco_fpwrap[];
}

namespace EcoFpFrames {

namespace {

using Elm::StackUnwind::JitCode::Kind;

/// The CIE that all the FDEs here refer to.
///
/// It says that the FDEs hold absolute 8-byte addresses, and gives the frame rule at a function's first instruction.
/// The CFA, the address that DWARF rules are relative to, is `rsp` + 8, and the return address is at CFA - 8.
constexpr uint8_t kCie[24] = {
    0x14, 0x00, 0x00, 0x00,   // length 20
    0x00, 0x00, 0x00, 0x00,   // CIE id
    0x01,                     // version
    'z',  'R',  0x00,         // augmentation
    0x01,                     // code alignment 1
    0x78,                     // data alignment -8
    0x10,                     // return address column 16
    0x01,                     // augmentation data length
    0x00,                     // FDE encoding: absptr
    0x0c, 0x07, 0x08,         // DW_CFA_def_cfa rsp, 8
    0x90, 0x01,               // DW_CFA_offset rip, cfa-8
    0x00, 0x00,               // DW_CFA_nop
};

/// The frame rule of a function that starts with `push %rbp; mov %rsp, %rbp`, as DWARF call frame instructions (CFI).
///
/// - After the 1-byte push: the CFA is `rsp` + 16 (`DW_CFA_def_cfa_offset` 16), and the caller's `rbp` is at CFA - 16
///   (`DW_CFA_offset` of `rbp`, 2 units of the CIE's data alignment of -8).
/// - After the 3-byte move: the CFA is `rbp` + 16 (`DW_CFA_def_cfa_register` `rbp`).
constexpr uint8_t kFrameRecordCfi[8] = {0x41, 0x0e, 0x10, 0x86, 0x02, 0x43, 0x0d, 0x06};

/// The size in bytes of the FDE of a section: 25 bytes of fields, the 8 of `kFrameRecordCfi`, and padding to a multiple
/// of 8.
constexpr size_t kRealFdeBytes = 40;
/// The size in bytes of a dummy FDE: the 25 bytes of fields, and padding to a multiple of 8. It has no frame rule of
/// its own.
constexpr size_t kDummyFdeBytes = 32;

// The current registration. The three pointers are owned. They are null at first, and `unregisterFpFrames` sets them to
// null again. The unwinder keeps the addresses of the FDEs in `gBlob`, so it must not reallocate while they are
// registered.

/// The CIE, the dummy FDEs, the FDEs of the two sections and the final 0, in that order.
std::vector<uint8_t>* gBlob = nullptr;
/// The offset in `gBlob` of each FDE that `registerFpFrames` registered, in the order of registration.
std::vector<size_t>* gFdeOffsets = nullptr;
/// The offset in `gBlob` of the FDE of the `ecoFpWrapper` section. Meaningful only while `gBlob` is not null.
size_t gWrapFdeOffset = 0;
/// Whether the unwinder has the FDE of the `ecoFpWrapper` section now.
bool gWrapRegistered = false;
/// The bytes that the dummy FDEs describe, one each. They are never executed.
std::vector<uint8_t>* gDummyText = nullptr;
/// The ids of the `JitCode` ranges of the `ecoFpRec` and `ecoFpWrapper` sections. Meaningful only while `gBlob` is not
/// null.
uint64_t gIdFrames = 0, gIdWrap = 0;

/// Writes `v` to the 4 bytes at `p`, which need not be aligned.
void put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
/// Writes `v` to the 8 bytes at `p`, which need not be aligned.
void put64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }

/// Writes an FDE of `bytes` bytes at offset `off` of `blob`, for the `range` bytes of code from `lo`.
///
/// The CIE must be at offset 0 of `blob`. The FDE holds the rule `kFrameRecordCfi` if `cfi` is true, and otherwise no
/// rule of its own. `bytes` must be at least 33 with the rule and 25 without, and the FDE must fit in `blob`.
/// Neither is checked.
void writeFde(std::vector<uint8_t>& blob, size_t off, size_t bytes, uintptr_t lo, uint64_t range, bool cfi) {
    uint8_t* f = blob.data() + off;
    std::memset(f, 0, bytes);   // The padding must be DW_CFA_nop, which is 0.
    put32(f, static_cast<uint32_t>(bytes - 4));
    put32(f + 4, static_cast<uint32_t>(off + 4));   // The distance from this field back to the CIE.
    put64(f + 8, lo);
    put64(f + 16, range);
    f[24] = 0;   // augmentation data length
    if (cfi) std::memcpy(f + 25, kFrameRecordCfi, sizeof kFrameRecordCfi);
}

/// Returns whether the code at `p` starts with the instructions `push %rbp; mov %rsp, %rbp`, in one fixed encoding. If
/// not, prints a message on stderr that calls the code `name`. At least 4 bytes must be readable at `p`.
bool startsWithFrameRecord(const unsigned char* p, const char* name) {
    static const unsigned char prologue[4] = {0x55, 0x48, 0x89, 0xe5};
    if (std::memcmp(p, prologue, 4) == 0) return true;
    std::fprintf(stderr, "StackUnwindFpSupport: %s does not start with push %%rbp; mov %%rsp, %%rbp (%02x %02x %02x %02x)\n",
                 name, p[0], p[1], p[2], p[3]);
    return false;
}

}  // namespace

uintptr_t framesLo() { return reinterpret_cast<uintptr_t>(__start_eco_fpframes); }
uintptr_t framesHi() { return reinterpret_cast<uintptr_t>(__stop_eco_fpframes); }
uintptr_t wrapLo() { return reinterpret_cast<uintptr_t>(__start_eco_fpwrap); }
uintptr_t wrapHi() { return reinterpret_cast<uintptr_t>(__stop_eco_fpwrap); }

bool registerFpFrames(size_t dummyFdes) {
    if (gBlob != nullptr) return false;
    if (!startsWithFrameRecord(__start_eco_fpframes, "ecoFpRec") ||
        !startsWithFrameRecord(__start_eco_fpwrap, "ecoFpWrapper"))
        return false;
    gBlob = new std::vector<uint8_t>(sizeof kCie + dummyFdes * kDummyFdeBytes + 2 * kRealFdeBytes + 4, 0);
    gFdeOffsets = new std::vector<size_t>();
    gDummyText = new std::vector<uint8_t>(dummyFdes + 1, 0xcc);
    std::memcpy(gBlob->data(), kCie, sizeof kCie);
    size_t off = sizeof kCie;
    for (size_t i = 0; i < dummyFdes; ++i) {
        writeFde(*gBlob, off, kDummyFdeBytes, reinterpret_cast<uintptr_t>(gDummyText->data() + i), 1, false);
        gFdeOffsets->push_back(off);
        off += kDummyFdeBytes;
    }
    writeFde(*gBlob, off, kRealFdeBytes, framesLo(), framesHi() - framesLo(), true);
    gFdeOffsets->push_back(off);
    off += kRealFdeBytes;
    writeFde(*gBlob, off, kRealFdeBytes, wrapLo(), wrapHi() - wrapLo(), true);
    gWrapFdeOffset = off;
    gFdeOffsets->push_back(off);
    // The dummies come first, so that a search in the order of registration passes all of them before it finds the FDE
    // of a section, as it would pass the unwind data of earlier JIT code.
    for (size_t o : *gFdeOffsets) __register_frame(gBlob->data() + o);
    gWrapRegistered = true;
    gIdFrames = Elm::StackUnwind::JitCode::add(framesLo(), framesHi(), Kind::Code);
    gIdWrap = Elm::StackUnwind::JitCode::add(wrapLo(), wrapHi(), Kind::Code);
    return true;
}

void unregisterWrapperFde() {
    if (gBlob == nullptr || !gWrapRegistered) return;
    __deregister_frame(gBlob->data() + gWrapFdeOffset);
    gWrapRegistered = false;
}

void unregisterFpFrames() {
    if (gBlob == nullptr) return;
    Elm::StackUnwind::JitCode::remove(gIdFrames);
    Elm::StackUnwind::JitCode::remove(gIdWrap);
    for (size_t o : *gFdeOffsets) {
        if (o == gWrapFdeOffset && !gWrapRegistered) continue;
        __deregister_frame(gBlob->data() + o);
    }
    delete gBlob;
    delete gFdeOffsets;
    delete gDummyText;
    gBlob = nullptr;
    gFdeOffsets = nullptr;
    gDummyText = nullptr;
    gWrapRegistered = false;
}

}  // namespace EcoFpFrames
