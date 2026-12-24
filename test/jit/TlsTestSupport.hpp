#pragma once

// Helpers for the tests of inline TLS, which is JIT code reaching two thread-local words of the runtime directly,
// through the thread pointer (`EcoJitTls.h` describes it). The words are `eco_tl_bump_state` and `eco_tl_root_sp`.
//
// Such a test has two needs. To show that code reaches the calling thread's own words, it may put values of its own in
// them, and `TlsWordGuard` puts the old values back. `threadPointer` and `readFsWord`, which exist only in x86-64 ELF
// builds, reach the words through the thread pointer and not by name. To check or damage the relocations of a compiled
// object, a test must know what they are and where they lie in the file, and `relocations` lists them.
//
// On a thread that has a heap, compiled code can allocate through `eco_tl_bump_state`, and `eco_tl_root_sp` is the
// cursor of the stack of root ranges that the collector reads. A test must therefore write them only on a thread that
// has no heap, such as a new thread that never calls `initThread`, and under a `TlsWordGuard`. Nothing here checks
// that.

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"

#include <cstdint>
#include <string>
#include <vector>

namespace TlsTestSupport {

/// A scope at whose end the calling thread's `eco_tl_bump_state` and `eco_tl_root_sp` get back the values they had at
/// its start.
///
/// It must be destroyed on the thread that made it, since the destructor writes the words of the thread it runs on.
/// That thread must have no heap if the words are changed in between. It cannot be copied or moved.
class TlsWordGuard {
public:
    /// Saves the calling thread's two words, and leaves them as they are.
    TlsWordGuard() : bump_(eco_tl_bump_state), root_(Elm::eco_tl_root_sp) {}
    ~TlsWordGuard() {
        eco_tl_bump_state = bump_;
        Elm::eco_tl_root_sp = root_;
    }
    TlsWordGuard(const TlsWordGuard &) = delete;
    TlsWordGuard &operator=(const TlsWordGuard &) = delete;

private:
    // The saved values, which are only written back and never followed. Either may be null.
    void *bump_;
    Elm::StackRootRangeRec *root_;
};

#if defined(__x86_64__) && defined(__ELF__)
/// Returns the calling thread's thread pointer, which x86-64 ELF keeps in the word at `%fs:0`.
inline uintptr_t threadPointer() {
    uintptr_t t;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(t));
    return t;
}

/// Returns the 8-byte word that lies `offset` bytes from the calling thread's thread pointer. The offset is negative
/// for a word below it. Eight readable bytes must lie there.
inline uint64_t readFsWord(int64_t offset) {
    uint64_t v;
    __asm__ volatile("movq %%fs:(%1), %0" : "=r"(v) : "r"(offset) : "memory");
    return v;
}
#endif

/// One relocation of a 64-bit ELF object, together with the places in the file where a test can patch it.
///
/// The first byte that the relocation applies to is at `targetFileOffset + offset` in the file.
struct Reloc {
    std::string symbol;             ///< Empty if the symbol has no name of its own, as a section symbol may not.
    uint32_t type = 0;              ///< An `R_X86_64_*` number, in an x86-64 object.
    int64_t addend = 0;
    uint64_t offset = 0;            ///< `r_offset`: counted from the start of the patched section.
    uint64_t infoAt = 0;            ///< The file offset of `r_info`. Its first four bytes are the type.
    uint64_t addendAt = 0;          ///< The file offset of `r_addend`.
    uint64_t targetFileOffset = 0;  ///< The file offset of the patched section's first byte.
};

/// Returns the relocations in the `SHT_RELA` sections of `bytes`, in file order within each section, leaving out those
/// that refer to no symbol (symbol index 0). Relocations in `SHT_REL` sections are not looked for.
///
/// `bytes` must be a little-endian 64-bit relocatable ELF object. Fails the test, by throwing, on an error that LLVM's
/// ELF reader reports, but that is not a full check: the ELF magic number and class are not checked, and the section
/// numbers in a relocation section's header are used unchecked.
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
            // An `Elf64_Rela` is `r_offset`, `r_info` and `r_addend`, eight bytes each.
            rel.infoAt = sec.sh_offset + index * sizeof(ELFT::Rela) + 8;
            rel.addendAt = sec.sh_offset + index * sizeof(ELFT::Rela) + 16;
            rel.targetFileOffset = target.sh_offset;
            out.push_back(rel);
        }
    }
    return out;
}

/// Returns those of `relocations(bytes)` whose symbol is named `symbol`.
inline std::vector<Reloc> relocationsAgainst(const std::string &bytes, const std::string &symbol) {
    std::vector<Reloc> out;
    for (const Reloc &r : relocations(bytes))
        if (r.symbol == symbol) out.push_back(r);
    return out;
}

}  // namespace TlsTestSupport
