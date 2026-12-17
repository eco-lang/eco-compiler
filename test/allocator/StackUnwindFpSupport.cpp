// See StackUnwindFpSupport.hpp.

#include "StackUnwindFpSupport.hpp"

#include "../../runtime/src/allocator/StackUnwind.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
void __register_frame(void*);
void __deregister_frame(void*);
// The section bounds the linker defines for the C-identifier sections of StackUnwindFpFrames.c.
extern const unsigned char __start_eco_fpframes[];
extern const unsigned char __stop_eco_fpframes[];
extern const unsigned char __start_eco_fpwrap[];
extern const unsigned char __stop_eco_fpwrap[];
}

namespace EcoFpFrames {

namespace {

using Elm::StackUnwind::JitCode::Kind;

// The CIE (24 bytes): version 1, "zR", code alignment 1, data alignment -8, return address column 16 (rip),
// FDE pointers absolute (DW_EH_PE_absptr), CFA = rsp + 8, rip at CFA - 8.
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

// The frame rule of a function that starts with `push %rbp; mov %rsp, %rbp`: advance 1, CFA = rsp + 16
// (DW_CFA_def_cfa_offset 16), rbp at CFA - 16 (DW_CFA_offset rbp, 2); advance 3, CFA = rbp + 16
// (DW_CFA_def_cfa_register rbp).
constexpr uint8_t kFrameRecordCfi[8] = {0x41, 0x0e, 0x10, 0x86, 0x02, 0x43, 0x0d, 0x06};

constexpr size_t kRealFdeBytes = 40;    // length, CIE pointer, pc_begin, pc_range, 0, the CFI, nops
constexpr size_t kDummyFdeBytes = 32;   // the same without CFI

std::vector<uint8_t>* gBlob = nullptr;      // CIE, dummies, the two real FDEs, terminator
std::vector<size_t>* gFdeOffsets = nullptr; // every FDE registered, in order
size_t gWrapFdeOffset = 0;
bool gWrapRegistered = false;
std::vector<uint8_t>* gDummyText = nullptr; // the bytes the dummy FDEs cover; never executed
uint64_t gIdFrames = 0, gIdWrap = 0;

void put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
void put64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }

// Writes an FDE at `off` of `blob` (`bytes` long, so the CFI is followed by nops) for [lo, lo + range).
void writeFde(std::vector<uint8_t>& blob, size_t off, size_t bytes, uintptr_t lo, uint64_t range, bool cfi) {
    uint8_t* f = blob.data() + off;
    std::memset(f, 0, bytes);   // DW_CFA_nop is 0
    put32(f, static_cast<uint32_t>(bytes - 4));
    put32(f + 4, static_cast<uint32_t>(off + 4));   // back to the CIE at offset 0
    put64(f + 8, lo);
    put64(f + 16, range);
    f[24] = 0;   // augmentation data length
    if (cfi) std::memcpy(f + 25, kFrameRecordCfi, sizeof kFrameRecordCfi);
}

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
    // The terminator stays 0. Dummies first, so the real FDEs are the newest: the public libunwind's search passes
    // every dummy before it finds them, as it passes earlier units before a late one.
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
