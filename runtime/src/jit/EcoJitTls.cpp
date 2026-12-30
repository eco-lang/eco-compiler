//===- EcoJitTls.cpp - Inline TLS for JIT code ----------------------------===//
//
// The largest part of this file is `scanInlineTls`, one scan of an ELF object that serves both the rewrite and the
// refusal. The scan reads the relocations in `SHT_REL` and `SHT_RELA` sections. It lists what it accepts there, not
// what it refuses, so a relocation of an unforeseen type against a thread-local symbol is an error.
//
//===----------------------------------------------------------------------===//

#include "EcoJitTls.h"
#include "EcoJIT.h"
#include "EcoJITLink.h"
#include "EcoTlsSymbols.h"
#include "allocator/RootSet.hpp"
#include "allocator/RuntimeExports.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <cstring>
#include <vector>

// `ECO_JIT_TLS_SUPPORTED` is defined where the host can offer inline TLS. The words must be in the thread-local block
// laid out at program start, at the same offset on every thread. That is relied on with glibc, and with a static musl
// build that was checked. The build defines `ECO_JIT_TLS_STATIC_MUSL` for a static musl host configured with
// `ECO_JIT_TLS_MUSL`, and `ECO_JIT_TLS_UNVERIFIED_HOST` for one that was not. With any other libc, JIT code keeps
// the call form.
#if defined(__x86_64__) && defined(__ELF__) && !defined(ECO_JIT_TLS_UNVERIFIED_HOST) &&             \
    (defined(__GLIBC__) || defined(ECO_JIT_TLS_STATIC_MUSL))
#define ECO_JIT_TLS_SUPPORTED 1

/// Returns the offset of `eco_tl_bump_state` from the thread pointer. It asks for the offset with the relocation that
/// inline TLS in compiled code uses, `R_X86_64_GOTTPOFF`, so the value is the one the host program itself uses.
static int64_t tpoffBumpState() {
    int64_t o;
    __asm__("movq eco_tl_bump_state@GOTTPOFF(%%rip), %0" : "=r"(o));
    return o;
}

/// Returns the offset of `eco_tl_root_sp` from the thread pointer, in the same way.
static int64_t tpoffRootSp() {
    int64_t o;
    __asm__("movq eco_tl_root_sp@GOTTPOFF(%%rip), %0" : "=r"(o));
    return o;
}

/// Returns the calling thread's thread pointer, which x86-64 ELF systems keep at `%fs:0`.
static uintptr_t threadPointer() {
    uintptr_t t;
    __asm__("movq %%fs:0, %0" : "=r"(t));
    return t;
}
#endif

namespace eco::jit {

using namespace llvm;
/// The ELF layout of the objects read here: 64-bit, little-endian.
using ELF64LE = object::ELF64LE;
/// LLVM's reader for such an object. It refers to the object's bytes and does not own them.
using ELFFile64 = object::ELFFile<ELF64LE>;

std::optional<HostTlsOffsets> hostTlsOffsets() {
#ifdef ECO_JIT_TLS_SUPPORTED
    return HostTlsOffsets{tpoffBumpState(), tpoffRootSp()};
#else
    return std::nullopt;
#endif
}

Error checkHostTlsOffsets(const HostTlsOffsets &offsets) {
#ifdef ECO_JIT_TLS_SUPPORTED
    const uintptr_t tp = threadPointer();
    if (tp + static_cast<uintptr_t>(offsets.bumpState) !=
        reinterpret_cast<uintptr_t>(&eco_tl_bump_state))
        return createStringError("eco_tl_bump_state is not at the thread-pointer offset");
    if (tp + static_cast<uintptr_t>(offsets.rootSp) !=
        reinterpret_cast<uintptr_t>(&Elm::eco_tl_root_sp))
        return createStringError("eco_tl_root_sp is not at the thread-pointer offset");
    return Error::success();
#else
    (void)offsets;
    return createStringError("no inline-TLS support on this host");
#endif
}

namespace {

/// The position in bytes of `r_info`, which holds the relocation's type, inside an `Elf64_Rela`. The record is
/// `r_offset`, `r_info` and `r_addend`, eight bytes each.
constexpr uint64_t kRelaInfoOffset = 8;
static_assert(sizeof(ELF64LE::Rela) == 24, "Elf64_Rela is 24 bytes");

/// Returns whether `name` is one of `kInlineTlsSymbols`, the variables JIT code may refer to.
bool isInlineTlsName(StringRef name) {
    for (const char *n : eco::kInlineTlsSymbols)
        if (name == n)
            return true;
    return false;
}

/// Returns the name of `sec`, or "section <index>" if the name cannot be read. `index` must be the section's own.
std::string sectionName(const ELFFile64 &elf, const ELF64LE::Shdr &sec, size_t index) {
    if (Expected<StringRef> n = elf.getSectionName(sec))
        return n->str();
    else
        consumeError(n.takeError());
    return "section " + std::to_string(index);
}

/// Makes the error for a thread-local reference or definition that is not accepted. It reads "object '<objectId>':
/// unsupported thread-local reference: <what> against '<symbol>' at <section>+0x<offset>", with `offset` in hex.
Error refusal(StringRef objectId, StringRef what, StringRef symbol, StringRef section,
              uint64_t offset) {
    std::string text;
    raw_string_ostream os(text);
    os << "object '" << objectId << "': unsupported thread-local reference: " << what
       << " against '" << symbol << "' at " << section << "+0x" << format_hex_no_prefix(offset, 1);
    return createStringError(os.str());
}

/// Makes the error for an object whose ELF structures cannot be read. `err` is the cause, and its text is included.
Error malformed(StringRef objectId, Error err) {
    return createStringError("object '" + objectId.str() +
                             "': cannot read it for the TLS rewrite: " + toString(std::move(err)));
}

/// Returns whether the four bytes at `offset` in `bytes` are the displacement of `movq disp(%rip), %reg` or
/// `addq disp(%rip), %reg`. It is false if the instruction would not fit in `bytes`.
///
/// The three bytes before the displacement are tested. They must be a REX prefix of 0x48, or 0x4C for `r8` to `r15`,
/// then opcode 0x8B (`movq`) or 0x03 (`addq`), then a ModRM byte with mod 00 and rm 101, which means relative to
/// `%rip`. LLVM can emit the `addq` form when the address of the word is itself wanted as a value. Both forms read the
/// GOT entry, so both work when that entry is reached through `R_X86_64_GOTPCREL`.
///
/// Prefixes before the REX byte are not looked at. The rewrite leaves the instruction as it is, so a prefix has the
/// effect it would have had with the original relocation. LLVM puts no `%fs` override on these instructions.
bool isRipRelativeLoadOrAdd(ArrayRef<uint8_t> bytes, uint64_t offset) {
    if (offset < 3 || offset + 4 > bytes.size())
        return false;
    const uint8_t rex = bytes[offset - 3], opcode = bytes[offset - 2], modrm = bytes[offset - 1];
    return (rex == 0x48 || rex == 0x4C) && (opcode == 0x8B || opcode == 0x03) &&
           (modrm & 0xC7) == 0x05;
}

} // namespace

namespace {

/// Does the work of `rewriteInlineTlsRelocations` if `rewrite` is true, and of `refuseInlineTlsRelocations` if not.
///
/// Nothing is patched until the whole object has passed. Relocations are looked at first, so that a refusal can name
/// the place in the code, and then the symbol tables and the section flags.
Expected<std::unique_ptr<MemoryBuffer>> scanInlineTls(std::unique_ptr<MemoryBuffer> object,
                                                      bool rewrite) {
    const StringRef bytes = object->getBuffer();
    if (!bytes.starts_with(ELF::ElfMagic))
        return std::move(object);
    Expected<ELFFile64> parsed = ELFFile64::create(bytes);
    if (!parsed) {
        consumeError(parsed.takeError());
        return std::move(object);   // too short for an ELF header
    }
    const ELFFile64 &elf = *parsed;
    if (elf.getHeader().e_machine != ELF::EM_X86_64 ||
        elf.getHeader().e_ident[ELF::EI_CLASS] != ELF::ELFCLASS64 ||
        elf.getHeader().e_ident[ELF::EI_DATA] != ELF::ELFDATA2LSB)
        return std::move(object);
    const StringRef id = object->getBufferIdentifier();

    auto sectionsOr = elf.sections();
    if (!sectionsOr)
        return malformed(id, sectionsOr.takeError());
    const auto sections = *sectionsOr;

    // A relocation counts as thread-local by its symbol, not by its type.
    std::vector<uint64_t> patches;   // file offsets of the `r_info` fields to rewrite
    for (size_t i = 0; i < sections.size(); ++i) {
        const ELF64LE::Shdr &relSec = sections[i];
        if (relSec.sh_type != ELF::SHT_RELA && relSec.sh_type != ELF::SHT_REL)
            continue;
        if (relSec.sh_link >= sections.size() || relSec.sh_info >= sections.size())
            return malformed(id, createStringError("relocation section " + std::to_string(i) +
                                                   " links a missing section"));
        const ELF64LE::Shdr &symtab = sections[relSec.sh_link];
        const ELF64LE::Shdr &target = sections[relSec.sh_info];
        auto strtab = elf.getStringTableForSymtab(symtab);
        if (!strtab)
            return malformed(id, strtab.takeError());

        // Returns the symbol a relocation refers to and its name, or null and an empty name if it refers to none.
        auto symbolOf = [&](const ELF64LE::Rel &r) -> Expected<std::pair<const ELF64LE::Sym *, StringRef>> {
            auto sym = elf.getRelocationSymbol(r, &symtab);
            if (!sym)
                return sym.takeError();
            if (!*sym)
                return std::make_pair(static_cast<const ELF64LE::Sym *>(nullptr), StringRef());
            auto name = (*sym)->getName(*strtab);
            if (!name)
                return name.takeError();
            return std::make_pair(*sym, *name);
        };

        // `SHT_REL` is not expected for x86-64, so no thread-local reference in such a section is accepted.
        if (relSec.sh_type == ELF::SHT_REL) {
            auto rels = elf.rels(relSec);
            if (!rels)
                return malformed(id, rels.takeError());
            for (const ELF64LE::Rel &r : *rels) {
                auto s = symbolOf(r);
                if (!s)
                    return malformed(id, s.takeError());
                if (s->first && (isInlineTlsName(s->second) || s->first->getType() == ELF::STT_TLS))
                    return refusal(id, object::getELFRelocationTypeName(ELF::EM_X86_64,
                                                                        r.getType(false)),
                                   s->second, sectionName(elf, target, relSec.sh_info),
                                   r.r_offset);
            }
            continue;
        }

        auto relas = elf.relas(relSec);
        if (!relas)
            return malformed(id, relas.takeError());
        ArrayRef<uint8_t> contents;
        bool haveContents = false;
        size_t k = 0;
        for (const ELF64LE::Rela &r : *relas) {
            const size_t index = k++;
            auto s = symbolOf(r);
            if (!s)
                return malformed(id, s.takeError());
            const ELF64LE::Sym *sym = s->first;
            if (!sym)
                continue;
            const bool ours = isInlineTlsName(s->second);
            if (!ours && sym->getType() != ELF::STT_TLS)
                continue;
            const uint32_t type = r.getType(false);
            auto refuse = [&] {
                return refusal(id, object::getELFRelocationTypeName(ELF::EM_X86_64, type),
                               s->second, sectionName(elf, target, relSec.sh_info), r.r_offset);
            };
            if (!rewrite || !ours || type != ELF::R_X86_64_GOTTPOFF || r.r_addend != -4)
                return refuse();
            // In a data section the bytes could look like the instruction by chance.
            if (!(target.sh_flags & ELF::SHF_EXECINSTR))
                return refuse();
            if (!haveContents) {
                auto c = elf.getSectionContents(target);
                if (!c)
                    return malformed(id, c.takeError());
                contents = *c;
                haveContents = true;
            }
            if (!isRipRelativeLoadOrAdd(contents, r.r_offset))
                return refuse();
            patches.push_back(relSec.sh_offset + index * sizeof(ELF64LE::Rela) + kRelaInfoOffset);
        }
    }
    // Thread-local variables defined in JIT code would need the ORC runtime, which the engine does not use.
    for (size_t i = 0; i < sections.size(); ++i) {
        const ELF64LE::Shdr &symtab = sections[i];
        if (symtab.sh_type != ELF::SHT_SYMTAB)
            continue;
        auto syms = elf.symbols(&symtab);
        if (!syms)
            return malformed(id, syms.takeError());
        auto strtab = elf.getStringTableForSymtab(symtab);
        if (!strtab)
            return malformed(id, strtab.takeError());
        for (const ELF64LE::Sym &sym : *syms) {
            auto name = sym.getName(*strtab);
            if (!name)
                return malformed(id, name.takeError());
            const bool ours = isInlineTlsName(*name);
            if (!ours && sym.getType() != ELF::STT_TLS)
                continue;
            if (ours && sym.isUndefined() && rewrite)
                continue;
            if (ours && sym.isUndefined())
                return refusal(id, "undefined symbol (this engine has no host TLS offsets, CGEN_104)",
                               *name, "undefined", 0);
            if (!ours && sym.isUndefined())
                return refusal(id, "undefined thread-local symbol", *name, "undefined", 0);
            std::string where = "absolute";
            if (sym.st_shndx < sections.size())
                where = sectionName(elf, sections[sym.st_shndx], sym.st_shndx);
            return refusal(id, "definition", *name, where, sym.st_value);
        }
    }

    for (size_t i = 0; i < sections.size(); ++i)
        if (sections[i].sh_flags & ELF::SHF_TLS)
            return refusal(id, "thread-local section", sectionName(elf, sections[i], i),
                           sectionName(elf, sections[i], i), 0);

    if (patches.empty())
        return std::move(object);

    std::unique_ptr<WritableMemoryBuffer> copy =
        WritableMemoryBuffer::getNewUninitMemBuffer(bytes.size(), id);
    if (!copy)
        return createStringError("object '" + id.str() + "': no memory for the TLS rewrite");
    std::memcpy(copy->getBufferStart(), bytes.data(), bytes.size());
    for (uint64_t at : patches)   // the low half of `r_info` is the type
        support::endian::write32le(copy->getBufferStart() + at, ELF::R_X86_64_GOTPCREL);
    return std::unique_ptr<MemoryBuffer>(std::move(copy));
}

} // namespace

Expected<std::unique_ptr<MemoryBuffer>>
rewriteInlineTlsRelocations(std::unique_ptr<MemoryBuffer> object) {
    return scanInlineTls(std::move(object), /*rewrite=*/true);
}

Expected<std::unique_ptr<MemoryBuffer>>
refuseInlineTlsRelocations(std::unique_ptr<MemoryBuffer> object) {
    return scanInlineTls(std::move(object), /*rewrite=*/false);
}

Error checkInlineTlsAgreement(bool jitInlineTls, const std::optional<HostTlsOffsets> &hostTls) {
    if (jitInlineTls != hostTls.has_value())
        return createStringError("jitInlineTls and EcoJITOptions::hostTls disagree");
    return Error::success();
}

namespace {

/// What the host offers any engine that links with JITLink: the offsets, or the reason there are none.
struct HostDecision {
    std::optional<HostTlsOffsets> offsets;
    std::string reason;
};

/// Returns the host's offsets after checking them on the calling thread. The work is done by the first call, and later
/// calls return the same object, which lasts until the process exits.
const HostDecision &hostDecision() {
    static const HostDecision decision = [] {
        HostDecision d;
        std::optional<HostTlsOffsets> o = hostTlsOffsets();
        if (!o) {
            d.reason = "not supported on this host";
            return d;
        }
        if (Error err = checkHostTlsOffsets(*o)) {
            d.reason = toString(std::move(err));
            return d;
        }
        d.offsets = o;
        return d;
    }();
    return decision;
}

} // namespace

std::optional<HostTlsOffsets> decideHostTlsWith(const eco::EcoJITOptions &engine,
                                                const char *ecoJitTls, std::string *offReason) {
    auto off = [&](std::string reason) -> std::optional<HostTlsOffsets> {
        if (offReason)
            *offReason = std::move(reason);
        return std::nullopt;
    };
    if (ecoJitTls && std::strcmp(ecoJitTls, "0") == 0)
        return off("ECO_JIT_TLS=0");
    Expected<JITLinkerKind> linker = selectJITLinker(engine.linker);
    if (!linker)
        return off(toString(linker.takeError()));
    if (*linker != JITLinkerKind::JITLink)
        return off("linker is RuntimeDyld");
    const HostDecision &host = hostDecision();
    if (!host.offsets)
        return off(host.reason);
    return host.offsets;
}

std::optional<HostTlsOffsets> decideHostTls(const eco::EcoJITOptions &engine,
                                            std::string *offReason) {
    // Kept, so that every caller acts on one value even if the environment changes.
    static const std::optional<std::string> value = []() -> std::optional<std::string> {
        const char *v = std::getenv("ECO_JIT_TLS");
        return v ? std::optional<std::string>(v) : std::nullopt;
    }();
    return decideHostTlsWith(engine, value ? value->c_str() : nullptr, offReason);
}

} // namespace eco::jit
