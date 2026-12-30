// Tests of `rewriteInlineTlsRelocations` and `refuseInlineTlsRelocations`, which prepare an object for the JIT linker.
// The first edits relocations in the bytes of an object file. If it accepted a reference that it should refuse, JIT
// code could read or write something other than the runtime's thread-local word.
//
// Compiled code may refer directly to two thread-local words of the runtime, `eco_tl_bump_state` and `eco_tl_root_sp`.
// In the *initial-exec* form it loads the word's offset from the thread pointer out of an entry of the global offset
// table (GOT), and the relocation for that load is `R_X86_64_GOTTPOFF`. The rewrite changes the type of the relocation
// to `R_X86_64_GOTPCREL`, an ordinary GOT reference, and leaves the instruction alone. `EcoJitTls.h` says why.
//
// The objects are compiled in memory from the LLVM IR in this file, for the target that eco compiles for. Where a test
// needs a form that this IR does not produce, it patches bytes of the object, at places given by
// `TlsTestSupport::relocations` or found in the section headers. No object is linked and none of the code is run. The
// tests are registered only in x86-64 ELF builds, and elsewhere the suite is empty.
//
// What the tests establish about the rewrite:
//
// - `accepted`: an object that uses both words, compiled at -O0 and at -O2, comes back as a copy with the same
//   identifier. Each `R_X86_64_GOTTPOFF` has become `R_X86_64_GOTPCREL` with the same symbol and addend, and no byte
//   outside those type fields differs.
// - `highRegister`: the same change is made when the REX prefix of each load is switched between 0x48 and 0x4C.
// - `addFormAccepted`: an object with an `addq` from the GOT is accepted, and no `R_X86_64_GOTTPOFF` is left in it.
// - `unchanged`: an object without thread-local references, and a buffer that is not an object, come back as the same
//   buffer.
// - `localExecRefused`, `nonTlsReferenceRefused`, `code4Refused`, `tlsdescRefused`: a relocation of another type is
//   refused, with an error that gives its type and symbol.
// - `generalAndLocalDynamicRefused`, `otherTlsRefused`: the general-dynamic and local-dynamic forms, and an
//   initial-exec reference to another variable, are refused with an error that gives the symbol.
// - `otherInstructionRefused`, `otherAddendRefused`, `shortOffsetRefused`, `nonTextSectionRefused`: an object that
//   would be accepted is refused after one kind of patch: to the opcode, the addend, the relocation's offset, or the
//   flag that makes its section executable.
// - `definitionRefused`, `threadLocalSectionRefused`, `undefinedOtherTlsSymbolRefused`: a definition of one of the two
//   words, a definition of another thread-local variable, and an undefined thread-local symbol that no relocation
//   uses are refused.
// - `relSectionRefused`: an object whose `SHT_RELA` headers were changed to `SHT_REL` gives an error of some kind.
//
// About the scan that only refuses, `refuseOnly` shows that it returns an error for the object that `accepted` uses,
// and returns an object without thread-local references as the same buffer.
//
// Among what is not tested: that a rewritten object links and reads the right word; the rule for thread-local
// relocations in a well-formed `SHT_REL` section; the rule for a thread-local section that has no thread-local symbol;
// the refusal-only scan on an undefined symbol that no relocation uses; and ELF objects for another machine.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"
#include "TlsTestSupport.hpp"

#include "../../runtime/src/jit/EcoJitTls.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstring>
#include <set>
#include <string>
#include <vector>

using JitTestSupport::compileIR;
using JitTestSupport::objectBuffer;
using TlsTestSupport::Reloc;
using TlsTestSupport::relocations;

namespace {

/// LLVM IR for one function that loads `eco_tl_bump_state` and one that stores to `eco_tl_root_sp`, both declared
/// initial-exec. Most tests start from the object it compiles to.
const char *kBoth = R"ir(
@eco_tl_bump_state = external thread_local(initialexec) global ptr, align 8
@eco_tl_root_sp = external thread_local(initialexec) global ptr, align 8
define ptr @get_bump() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_bump_state)
  %v = load ptr, ptr %a
  ret ptr %v
}
define void @set_root(ptr %p) {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_root_sp)
  store ptr %p, ptr %a
  ret void
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir";

/// The outcome of one call of `rewriteInlineTlsRelocations`.
struct Rewritten {
    std::unique_ptr<llvm::MemoryBuffer> buffer;   ///< The buffer returned, or null after an error.
    std::string error;                            ///< The text of the error, or empty if there was none.
    /// The address of the buffer passed in, for comparing with `buffer`. It must not be dereferenced, because that
    /// buffer has been destroyed unless it is also the one returned.
    const llvm::MemoryBuffer *given = nullptr;
};

/// Runs `rewriteInlineTlsRelocations` on a copy of `bytes` whose buffer identifier is `name`, and returns the outcome.
Rewritten rewrite(const std::string &bytes, const std::string &name = "t.o") {
    Rewritten out;
    auto in = objectBuffer(bytes, name);
    out.given = in.get();
    auto r = eco::jit::rewriteInlineTlsRelocations(std::move(in));
    if (r)
        out.buffer = std::move(*r);
    else
        out.error = llvm::toString(r.takeError());
    return out;
}

/// Returns the `R_X86_64_GOTTPOFF` relocations of the object `bytes`, whatever symbol each names. Fails the test unless
/// both `eco_tl_bump_state` and `eco_tl_root_sp` are among the symbols.
std::vector<Reloc> tlsLoads(const std::string &bytes) {
    std::vector<Reloc> out;
    std::set<std::string> seen;
    for (const Reloc &r : relocations(bytes))
        if (r.type == llvm::ELF::R_X86_64_GOTTPOFF) {
            out.push_back(r);
            seen.insert(r.symbol);
        }
    if (!seen.count("eco_tl_bump_state") || !seen.count("eco_tl_root_sp"))
        TEST_FAIL("the test object lacks a GOTTPOFF load of each name");
    return out;
}

/// Checks that the object in `afterBuf` is `before` with the type of each `R_X86_64_GOTTPOFF` relocation changed to
/// `R_X86_64_GOTPCREL`, the same symbol and addend, and no other byte changed. `before` must refer to both words in
/// that form, or the test fails.
void expectRewritten(const std::string &before, const llvm::MemoryBuffer &afterBuf) {
    const std::string after = afterBuf.getBuffer().str();
    TEST_ASSERT(after.size() == before.size());
    std::vector<Reloc> loads = tlsLoads(before);
    std::set<uint64_t> allowed;   // file offsets of the relocations' type fields, the low half of `r_info`
    for (const Reloc &r : loads)
        for (uint64_t i = 0; i < 4; ++i) allowed.insert(r.infoAt + i);
    for (size_t i = 0; i < before.size(); ++i)
        if (before[i] != after[i] && !allowed.count(i))
            TEST_FAIL("byte " + std::to_string(i) + " changed outside a relocation type");
    for (const Reloc &r : relocations(after))
        TEST_ASSERT(r.type != llvm::ELF::R_X86_64_GOTTPOFF);
    std::vector<Reloc> now = relocations(after);
    for (const Reloc &old : loads) {
        bool found = false;
        for (const Reloc &r : now)
            if (r.infoAt == old.infoAt) {
                found = true;
                TEST_ASSERT(r.type == llvm::ELF::R_X86_64_GOTPCREL);
                TEST_ASSERT(r.symbol == old.symbol);
                TEST_ASSERT(r.addend == old.addend);
            }
        TEST_ASSERT(found);
    }
}

/// Checks that the rewrite refuses the object `bytes`, given the name `bad.o`, with an error text that has the wording
/// of a thread-local refusal for that name and contains `needle`.
void expectRefused(const std::string &bytes, const std::string &needle) {
    Rewritten r = rewrite(bytes, "bad.o");
    if (r.error.empty()) TEST_FAIL("the rewrite accepted an object it must refuse (" + needle + ")");
    if (r.error.find("object 'bad.o': unsupported thread-local reference: ") == std::string::npos ||
        r.error.find(needle) == std::string::npos)
        TEST_FAIL("unexpected refusal text: " + r.error + " (expected " + needle + ")");
}

/// Checks that the object made from `kBoth` is rewritten into a copy with the same identifier, at -O0 and at -O2.
void testAccepted() {
    for (unsigned level : {0u, 2u}) {
        const std::string obj = compileIR(kBoth, level);
        Rewritten r = rewrite(obj);
        if (!r.error.empty()) TEST_FAIL("refused: " + r.error);
        TEST_ASSERT(r.buffer.get() != r.given);
        TEST_ASSERT(r.buffer->getBufferIdentifier() == "t.o");
        expectRewritten(obj, *r.buffer);
    }
}

/// Checks that the rewrite accepts either REX prefix, by switching the prefix of each load between 0x48 and 0x4C. With
/// 0x4C the destination is one of `r8` to `r15`. The -O2 object that is patched here is accepted as it is in
/// `testAccepted`.
void testHighRegister() {
    std::string obj = compileIR(kBoth, 2);
    for (const Reloc &r : tlsLoads(obj)) {
        char &rex = obj[r.targetFileOffset + r.offset - 3];
        TEST_ASSERT(static_cast<uint8_t>(rex) == 0x48 || static_cast<uint8_t>(rex) == 0x4C);
        rex = static_cast<char>(static_cast<uint8_t>(rex) == 0x48 ? 0x4C : 0x48);
    }
    Rewritten r = rewrite(obj);
    if (!r.error.empty()) TEST_FAIL("refused: " + r.error);
    expectRewritten(obj, *r.buffer);
}

/// Checks that an object without thread-local references, and a buffer that is not an object, come back as the same
/// buffer.
void testUnchanged() {
    const std::string plain = compileIR("define i64 @f(i64 %x) {\n  ret i64 %x\n}\n", 2);
    Rewritten a = rewrite(plain);
    TEST_ASSERT(a.error.empty() && a.buffer.get() == a.given);
    Rewritten b = rewrite("not an object");
    TEST_ASSERT(b.error.empty() && b.buffer.get() == b.given);
}

/// Checks that a local-exec reference to a variable other than the two words is refused. That form has the offset from
/// the thread pointer in the instruction, with the relocation `R_X86_64_TPOFF32`.
void testLocalExecRefused() {
    expectRefused(compileIR(R"ir(
@x = external thread_local(localexec) global ptr, align 8
define ptr @f() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @x)
  %v = load ptr, ptr %a
  ret ptr %v
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir", 2), "R_X86_64_TPOFF32 against 'x'");
}

/// Checks that an initial-exec reference to a thread-local variable other than the two words is refused. The error is
/// checked only for the symbol, which the rule for undefined thread-local symbols would report too.
void testOtherTlsRefused() {
    expectRefused(compileIR(R"ir(
@other_tls = external thread_local(initialexec) global ptr, align 8
define ptr @f() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @other_tls)
  %v = load ptr, ptr %a
  ret ptr %v
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir", 2), "against 'other_tls'");
}

/// Checks that a reference to `eco_tl_root_sp` as an ordinary variable, not a thread-local one, is refused.
void testNonTlsReferenceRefused() {
    expectRefused(compileIR(R"ir(
@eco_tl_root_sp = external global ptr, align 8
define ptr @f() {
  %v = load ptr, ptr @eco_tl_root_sp
  ret ptr %v
}
)ir", 2), "R_X86_64_REX_GOTPCRELX against 'eco_tl_root_sp'");
}

/// Checks that an object that defines `eco_tl_bump_state` itself is refused.
void testDefinitionRefused() {
    expectRefused(compileIR(R"ir(
@eco_tl_bump_state = thread_local(initialexec) global ptr null, align 8
define ptr @f() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_bump_state)
  %v = load ptr, ptr %a
  ret ptr %v
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir", 2), "definition against 'eco_tl_bump_state'");
}

/// Checks that a relocation is refused when its instruction is neither `movq` nor `addq`. The opcode of one load is
/// patched to 0x2B, which is `subq`.
void testOtherInstructionRefused() {
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    obj[r.targetFileOffset + r.offset - 2] = 0x2B;
    expectRefused(obj, "R_X86_64_GOTTPOFF against '" + r.symbol + "'");
}

/// LLVM IR for a function that uses the address of `eco_tl_bump_state` as a value: it passes the address to a call and
/// returns it.
///
/// At -O2 this compiles to `movq %fs:0, %reg` and `addq eco_tl_bump_state@GOTTPOFF(%rip), %reg`. The `addq` adds the
/// offset held in the GOT entry, so it works after the rewrite as the `movq` form does.
const char *kAddForm = R"ir(
@eco_tl_bump_state = external thread_local(initialexec) global ptr, align 8
define void @g(ptr %p) noinline {
  ret void
}
define ptr @h() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_bump_state)
  call void @g(ptr %a)
  ret ptr %a
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir";

/// Checks that the rewrite accepts the `addq` form and leaves no `R_X86_64_GOTTPOFF` behind. It does not check what the
/// relocation became. The test fails if LLVM stops emitting that form for `kAddForm`.
void testAddFormAccepted() {
    const std::string obj = compileIR(kAddForm, 2);
    bool add = false;
    for (const Reloc &r : relocations(obj))
        if (r.type == llvm::ELF::R_X86_64_GOTTPOFF &&
            static_cast<uint8_t>(obj[r.targetFileOffset + r.offset - 2]) == 0x03)
            add = true;
    if (!add) TEST_FAIL("the test object has no add-form GOTTPOFF (LLVM changed its output)");
    Rewritten r = rewrite(obj);
    if (!r.error.empty()) TEST_FAIL("refused: " + r.error);
    for (const Reloc &x : relocations(r.buffer->getBuffer().str()))
        TEST_ASSERT(x.type != llvm::ELF::R_X86_64_GOTTPOFF);
}

/// Overwrites the type of the relocation `r` in the object `obj` with `type`. `r` must come from `obj`.
void setType(std::string &obj, const Reloc &r, uint32_t type) {
    std::memcpy(&obj[r.infoAt], &type, sizeof type);
}

/// Checks that `R_X86_64_CODE_4_GOTTPOFF`, an initial-exec relocation for instructions of the APX extension, is
/// refused against one of the two words. Only the type is patched, not the instruction.
void testCode4Refused() {
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    setType(obj, r, llvm::ELF::R_X86_64_CODE_4_GOTTPOFF);
    expectRefused(obj, "R_X86_64_CODE_4_GOTTPOFF against '" + r.symbol + "'");
}

/// Checks that `R_X86_64_GOTPC32_TLSDESC`, a relocation of the TLS descriptor form, is refused against one of the two
/// words. Only the type is patched, not the instruction.
void testTlsdescRefused() {
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    setType(obj, r, llvm::ELF::R_X86_64_GOTPC32_TLSDESC);
    expectRefused(obj, "R_X86_64_GOTPC32_TLSDESC against '" + r.symbol + "'");
}

/// Checks that a reference to `eco_tl_bump_state` is refused when the variable is declared general-dynamic (the empty
/// model) and when it is declared local-dynamic. In position-independent code, which is what is compiled here, those
/// forms use `R_X86_64_TLSGD` and `R_X86_64_TLSLD`. The error is checked for the symbol, not for the type.
void testGeneralAndLocalDynamicRefused() {
    for (const char *model : {"", "(localdynamic)"}) {
        const std::string ir = std::string("@eco_tl_bump_state = external thread_local") + model +
                               R"ir( global ptr, align 8
define ptr @f() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_bump_state)
  %v = load ptr, ptr %a
  ret ptr %v
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir";
        expectRefused(compileIR(ir, 2), "against 'eco_tl_bump_state'");
    }
}

/// Checks that the rewrite returns some error for an object whose `SHT_RELA` section headers were changed to `SHT_REL`.
///
/// Only the type and entry size in the headers are patched. The sections still hold 24-byte `Elf64_Rela` records, and
/// each function's section has one, so its size is not a multiple of the 16-byte `Elf64_Rel`. LLVM's reader reports
/// that, and the rewrite stops there, before it looks at a relocation. The error text is not checked, so this test
/// does not show that a thread-local relocation in a well-formed `SHT_REL` section is refused.
void testRelSectionRefused() {
    std::string obj = compileIR(kBoth, 2);
    using ELFT = llvm::object::ELF64LE;
    auto elf = llvm::object::ELFFile<ELFT>::create(llvm::StringRef(obj));
    if (!elf) TEST_FAIL(llvm::toString(elf.takeError()));
    auto sections = elf->sections();
    if (!sections) TEST_FAIL(llvm::toString(sections.takeError()));
    const uint64_t shoff = elf->getHeader().e_shoff;
    bool patched = false;
    for (size_t i = 0; i < sections->size(); ++i)
        if ((*sections)[i].sh_type == llvm::ELF::SHT_RELA) {
            const uint32_t rel = llvm::ELF::SHT_REL;
            std::memcpy(&obj[shoff + i * sizeof(ELFT::Shdr) + 4], &rel, sizeof rel);   // sh_type
            const uint64_t entsize = sizeof(ELFT::Rel);
            std::memcpy(&obj[shoff + i * sizeof(ELFT::Shdr) + 56], &entsize, sizeof entsize);   // sh_entsize
            patched = true;
        }
    TEST_ASSERT(patched);
    Rewritten r = rewrite(obj, "bad.o");
    if (r.error.empty()) TEST_FAIL("a TLS relocation in an SHT_REL section was accepted");
}

/// Checks that an object that defines a thread-local variable `t`, and has no relocation against it, is refused. The
/// symbol is what is reported. The scan looks at section flags only after the symbols, so the rule for a thread-local
/// section is not reached.
void testThreadLocalSectionRefused() {
    expectRefused(compileIR("@t = thread_local global i64 0, align 8\n", 2), "against 't'");
}

/// Checks that an undefined thread-local symbol other than the two words is refused even when no relocation refers to
/// it. The relocation that did is patched to refer to no symbol.
void testUndefinedOtherTlsSymbolRefused() {
    std::string obj = compileIR(R"ir(
@other_tls = external thread_local(initialexec) global ptr, align 8
define ptr @f() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @other_tls)
  %v = load ptr, ptr %a
  ret ptr %v
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir", 2);
    for (const Reloc &r : relocations(obj))
        if (r.symbol == "other_tls") {
            const uint32_t none = 0;   // the symbol index, the high half of `r_info`
            std::memcpy(&obj[r.infoAt + 4], &none, sizeof none);
        }
    expectRefused(obj, "undefined thread-local symbol against 'other_tls'");
}

/// Checks that a relocation at offset 1 of its section is refused. The three bytes of the instruction that come before
/// its displacement would have to start before the section.
void testShortOffsetRefused() {
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    const uint64_t one = 1;
    std::memcpy(&obj[r.infoAt - 8], &one, sizeof one);   // r_offset
    expectRefused(obj, "R_X86_64_GOTTPOFF against '" + r.symbol + "'");
}

/// Checks that the relocations are refused when the section they apply to is not marked executable. Its bytes are left
/// alone, so the instruction itself is still one that the rewrite accepts.
void testNonTextSectionRefused() {
    std::string obj = compileIR(kBoth, 2);
    using ELFT = llvm::object::ELF64LE;
    auto elf = llvm::object::ELFFile<ELFT>::create(llvm::StringRef(obj));
    if (!elf) TEST_FAIL(llvm::toString(elf.takeError()));
    auto sections = elf->sections();
    if (!sections) TEST_FAIL(llvm::toString(sections.takeError()));
    const uint64_t shoff = elf->getHeader().e_shoff;
    for (size_t i = 0; i < sections->size(); ++i) {
        const ELFT::Shdr &s = (*sections)[i];
        if (s.sh_type == llvm::ELF::SHT_RELA && s.sh_info < sections->size()) {
            uint64_t flags = (*sections)[s.sh_info].sh_flags & ~uint64_t(llvm::ELF::SHF_EXECINSTR);
            std::memcpy(&obj[shoff + s.sh_info * sizeof(ELFT::Shdr) + 8], &flags, sizeof flags);   // sh_flags
        }
    }
    expectRefused(obj, "against 'eco_tl_");
}

/// Checks `refuseInlineTlsRelocations`, the scan for an engine that does not have the host's thread-local offsets. It
/// returns an error for the object made from `kBoth`, whose text has the relocation type and the start of the words'
/// names, and returns an object without thread-local references as the same buffer.
void testRefuseOnly() {
    const std::string obj = compileIR(kBoth, 2);
    auto r = eco::jit::refuseInlineTlsRelocations(objectBuffer(obj, "bad.o"));
    if (r) TEST_FAIL("the refuse-only scan accepted a GOTTPOFF object");
    const std::string text = llvm::toString(r.takeError());
    if (text.find("R_X86_64_GOTTPOFF") == std::string::npos || text.find("eco_tl_") == std::string::npos)
        TEST_FAIL("unexpected text: " + text);
    const std::string plain = compileIR("define i64 @f(i64 %x) {\n  ret i64 %x\n}\n", 2);
    auto in = objectBuffer(plain, "ok.o");
    const llvm::MemoryBuffer *given = in.get();
    auto ok = eco::jit::refuseInlineTlsRelocations(std::move(in));
    if (!ok) TEST_FAIL("refused a plain object: " + llvm::toString(ok.takeError()));
    TEST_ASSERT(ok->get() == given);
}

/// Checks that a relocation with an addend other than -4 is refused. The addend is patched to 0.
void testOtherAddendRefused() {
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    const int64_t zero = 0;
    std::memcpy(&obj[r.addendAt], &zero, sizeof zero);
    expectRefused(obj, "R_X86_64_GOTTPOFF against '" + r.symbol + "'");
}

}  // namespace

void registerTlsRelocRewriteTests(Testing::TestSuite& suite) {
#if defined(__x86_64__) && defined(__ELF__)   // The cases compile for the host and read x86-64 ELF.
    suite.add(Testing::TestCase("TlsRelocRewrite/accepted", testAccepted));
    suite.add(Testing::TestCase("TlsRelocRewrite/highRegister", testHighRegister));
    suite.add(Testing::TestCase("TlsRelocRewrite/unchanged", testUnchanged));
    suite.add(Testing::TestCase("TlsRelocRewrite/localExecRefused", testLocalExecRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/otherTlsRefused", testOtherTlsRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/nonTlsReferenceRefused", testNonTlsReferenceRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/definitionRefused", testDefinitionRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/otherInstructionRefused", testOtherInstructionRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/otherAddendRefused", testOtherAddendRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/addFormAccepted", testAddFormAccepted));
    suite.add(Testing::TestCase("TlsRelocRewrite/code4Refused", testCode4Refused));
    suite.add(Testing::TestCase("TlsRelocRewrite/tlsdescRefused", testTlsdescRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/generalAndLocalDynamicRefused", testGeneralAndLocalDynamicRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/relSectionRefused", testRelSectionRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/threadLocalSectionRefused", testThreadLocalSectionRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/undefinedOtherTlsSymbolRefused", testUndefinedOtherTlsSymbolRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/shortOffsetRefused", testShortOffsetRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/nonTextSectionRefused", testNonTextSectionRefused));
    suite.add(Testing::TestCase("TlsRelocRewrite/refuseOnly", testRefuseOnly));
#else
    (void)suite;
#endif
}
