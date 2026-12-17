#pragma once

// Helpers for the inline-TLS tests of plans/eco-run-jit-12-tls-fast-paths.md (TlsOffsets,
// TlsRelocRewrite, TlsJitLink): the guard that saves and restores the runtime's two TLS words on a
// fresh thread, a read through %fs, and the relocations of an ELF object.
//
// No test writes a runtime TLS word on a thread that has a heap: writes happen only on fresh
// std::threads or pthreads (which never call initThread), each under a TlsWordGuard.

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"

#include <cstdint>
#include <string>
#include <vector>

namespace TlsTestSupport {

// Saves eco_tl_bump_state and Elm::eco_tl_root_sp of the calling thread and writes them back on
// destruction. Use only on a thread that has no heap.
class TlsWordGuard {
public:
    TlsWordGuard() : bump_(eco_tl_bump_state), root_(Elm::eco_tl_root_sp) {}
    ~TlsWordGuard() {
        eco_tl_bump_state = bump_;
        Elm::eco_tl_root_sp = root_;
    }
    TlsWordGuard(const TlsWordGuard &) = delete;
    TlsWordGuard &operator=(const TlsWordGuard &) = delete;

private:
    void *bump_;
    Elm::StackRootRangeRec *root_;
};

#if defined(__x86_64__) && defined(__ELF__)
// The thread pointer (%fs:0).
inline uintptr_t threadPointer() {
    uintptr_t t;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(t));
    return t;
}

// The word at %fs:offset.
inline uint64_t readFsWord(int64_t offset) {
    uint64_t v;
    __asm__ volatile("movq %%fs:(%1), %0" : "=r"(v) : "r"(offset) : "memory");
    return v;
}
#endif

// One relocation of an ELF64 x86-64 object, with where its fields are in the file.
struct Reloc {
    std::string symbol;
    uint32_t type = 0;
    int64_t addend = 0;
    uint64_t offset = 0;            // r_offset, in the patched section
    uint64_t infoAt = 0;            // file offset of r_info
    uint64_t addendAt = 0;          // file offset of r_addend
    uint64_t targetFileOffset = 0;  // file offset of the patched section's bytes
};

// Every RELA relocation of `bytes` that names a symbol. Fails the test on a malformed object.
inline std::vector<Reloc> relocations(const std::string &bytes) {
    using ELFT = llvm::object::ELF64LE;
    auto elf = llvm::object::ELFFile<ELFT>::create(llvm::StringRef(bytes));
    if (!elf) TEST_FAIL("not an ELF object: " + llvm::toString(elf.takeError()));
    auto sections = elf->sections();
    if (!sections) TEST_FAIL(llvm::toString(sections.takeError()));
    std::vector<Reloc> out;
    for (const ELFT::Shdr &sec : *sections) {
        if (sec.sh_type != llvm::ELF::SHT_RELA) continue;
        const ELFT::Shdr &symtab = (*sections)[sec.sh_link];
        const ELFT::Shdr &target = (*sections)[sec.sh_info];
        auto strtab = elf->getStringTableForSymtab(symtab);
        if (!strtab) TEST_FAIL(llvm::toString(strtab.takeError()));
        auto relas = elf->relas(sec);
        if (!relas) TEST_FAIL(llvm::toString(relas.takeError()));
        size_t k = 0;
        for (const ELFT::Rela &r : *relas) {
            const size_t index = k++;
            auto sym = elf->getRelocationSymbol(r, &symtab);
            if (!sym) TEST_FAIL(llvm::toString(sym.takeError()));
            if (!*sym) continue;
            auto name = (*sym)->getName(*strtab);
            if (!name) TEST_FAIL(llvm::toString(name.takeError()));
            Reloc rel;
            rel.symbol = name->str();
            rel.type = r.getType(false);
            rel.addend = r.r_addend;
            rel.offset = r.r_offset;
            // An Elf64_Rela is r_offset, r_info, r_addend, eight bytes each.
            rel.infoAt = sec.sh_offset + index * sizeof(ELFT::Rela) + 8;
            rel.addendAt = sec.sh_offset + index * sizeof(ELFT::Rela) + 16;
            rel.targetFileOffset = target.sh_offset;
            out.push_back(rel);
        }
    }
    return out;
}

// The relocations of `bytes` against `symbol`.
inline std::vector<Reloc> relocationsAgainst(const std::string &bytes, const std::string &symbol) {
    std::vector<Reloc> out;
    for (const Reloc &r : relocations(bytes))
        if (r.symbol == symbol) out.push_back(r);
    return out;
}

}  // namespace TlsTestSupport
