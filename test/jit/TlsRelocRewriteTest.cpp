// TlsRelocRewrite (T2, plans/eco-run-jit-12-tls-fast-paths.md, CGEN_104): the rewrite of
// initial-exec references to the runtime's two TLS words into GOT loads, on objects the eco target
// emits in-process, and its refusal of every other thread-local reference.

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

// One initial-exec load of each name, as the backend declares them.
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

// Runs the rewrite on a copy of `bytes`; returns the result or its error text.
struct Rewritten {
    std::unique_ptr<llvm::MemoryBuffer> buffer;
    std::string error;
    const llvm::MemoryBuffer *given = nullptr;
};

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

// The GOTTPOFF relocations of `bytes` against the two names; at least one of each.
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

// Checks that `after` is `before` with each GOTTPOFF turned into GOTPCREL (same symbol and
// addend) and no other byte changed.
void expectRewritten(const std::string &before, const llvm::MemoryBuffer &afterBuf) {
    const std::string after = afterBuf.getBuffer().str();
    TEST_ASSERT(after.size() == before.size());
    std::vector<Reloc> loads = tlsLoads(before);
    std::set<uint64_t> allowed;   // bytes of the r_info type words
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

void expectRefused(const std::string &bytes, const std::string &needle) {
    Rewritten r = rewrite(bytes, "bad.o");
    if (r.error.empty()) TEST_FAIL("the rewrite accepted an object it must refuse (" + needle + ")");
    if (r.error.find("object 'bad.o': unsupported thread-local reference: ") == std::string::npos ||
        r.error.find(needle) == std::string::npos)
        TEST_FAIL("unexpected refusal text: " + r.error + " (expected " + needle + ")");
}

// (i) at -O0 and -O2.
void testAccepted() {
    for (unsigned level : {0u, 2u}) {
        const std::string obj = compileIR(kBoth, level);
        Rewritten r = rewrite(obj);
        if (!r.error.empty()) TEST_FAIL("refused: " + r.error);
        TEST_ASSERT(r.buffer.get() != r.given);   // a copy
        TEST_ASSERT(r.buffer->getBufferIdentifier() == "t.o");
        expectRewritten(obj, *r.buffer);
    }
}

// (i-b) the destination register r8-r15 (REX 0x4C) is accepted the same way.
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

// (ii) no TLS and (iii) not an object: the same buffer comes back.
void testUnchanged() {
    const std::string plain = compileIR("define i64 @f(i64 %x) {\n  ret i64 %x\n}\n", 2);
    Rewritten a = rewrite(plain);
    TEST_ASSERT(a.error.empty() && a.buffer.get() == a.given);
    Rewritten b = rewrite("not an object");
    TEST_ASSERT(b.error.empty() && b.buffer.get() == b.given);
}

// (iv) local-exec TPOFF32.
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

// (v) GOTTPOFF against another thread-local name.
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

// (vi) a plain (not thread-local) reference to one of the names.
void testNonTlsReferenceRefused() {
    expectRefused(compileIR(R"ir(
@eco_tl_root_sp = external global ptr, align 8
define ptr @f() {
  %v = load ptr, ptr @eco_tl_root_sp
  ret ptr %v
}
)ir", 2), "R_X86_64_REX_GOTPCRELX against 'eco_tl_root_sp'");
}

// (vii) a definition of one of the names.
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

// (viii) the instruction is neither movq nor addq: the opcode byte patched to 0x2B (sub).
// (Until the 12 review, T1, this case patched it to 0x03, the add form LLVM really emits, which
// is now accepted: testAddFormAccepted.)
void testOtherInstructionRefused() {
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    obj[r.targetFileOffset + r.offset - 2] = 0x2B;
    expectRefused(obj, "R_X86_64_GOTTPOFF against '" + r.symbol + "'");
}

// The 12 review's T1: a function whose TLS address is itself a value (passed to a call) compiles
// at -O2 to `movq %fs:0, %reg; addq eco_tl_bump_state@GOTTPOFF(%rip), %reg` (REX.W 03 /r). The
// rewrite accepts it: under the GOTPCREL retyping the add adds the offset the GOT slot holds.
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

// Patches the 32-bit relocation type of `r` in `obj`.
void setType(std::string &obj, const Reloc &r, uint32_t type) {
    std::memcpy(&obj[r.infoAt], &type, sizeof type);
}

// The 12 review's T6: forms the rewrite refuses, each pinned.
void testCode4Refused() {   // APX R_X86_64_CODE_4_GOTTPOFF
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    setType(obj, r, llvm::ELF::R_X86_64_CODE_4_GOTTPOFF);
    expectRefused(obj, "R_X86_64_CODE_4_GOTTPOFF against '" + r.symbol + "'");
}

void testTlsdescRefused() {   // GOTPC32_TLSDESC against one of the names
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    setType(obj, r, llvm::ELF::R_X86_64_GOTPC32_TLSDESC);
    expectRefused(obj, "R_X86_64_GOTPC32_TLSDESC against '" + r.symbol + "'");
}

void testGeneralAndLocalDynamicRefused() {   // TLSGD and TLSLD (PIC objects)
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

void testRelSectionRefused() {   // a TLS relocation in an SHT_REL section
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
            std::memcpy(&obj[shoff + i * sizeof(ELFT::Shdr) + 56], &entsize, sizeof entsize);
            patched = true;
        }
    TEST_ASSERT(patched);
    Rewritten r = rewrite(obj, "bad.o");
    if (r.error.empty()) TEST_FAIL("a TLS relocation in an SHT_REL section was accepted");
}

void testThreadLocalSectionRefused() {   // a thread-local definition and section, no relocation
    expectRefused(compileIR("@t = thread_local global i64 0, align 8\n", 2), "against 't'");
}

void testUndefinedOtherTlsSymbolRefused() {   // an undefined thread-local symbol, no relocation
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
            const uint32_t none = 0;   // the symbol index (high word of r_info) cleared
            std::memcpy(&obj[r.infoAt + 4], &none, sizeof none);
        }
    expectRefused(obj, "undefined thread-local symbol against 'other_tls'");
}

void testShortOffsetRefused() {   // r_offset < 3: no room for the instruction's prefix
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    const uint64_t one = 1;
    std::memcpy(&obj[r.infoAt - 8], &one, sizeof one);   // r_offset
    expectRefused(obj, "R_X86_64_GOTTPOFF against '" + r.symbol + "'");
}

void testNonTextSectionRefused() {   // the 12 review's T5: the patched section is not executable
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
            std::memcpy(&obj[shoff + s.sh_info * sizeof(ELFT::Shdr) + 8], &flags, sizeof flags);
        }
    }
    expectRefused(obj, "against 'eco_tl_");
}

// The 12 review's T2: the refuse-only scan an engine without host TLS offsets runs.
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

// (ix) an addend other than -4.
void testOtherAddendRefused() {
    std::string obj = compileIR(kBoth, 2);
    const Reloc r = tlsLoads(obj).front();
    const int64_t zero = 0;
    std::memcpy(&obj[r.addendAt], &zero, sizeof zero);
    expectRefused(obj, "R_X86_64_GOTTPOFF against '" + r.symbol + "'");
}

}  // namespace

void registerTlsRelocRewriteTests(Testing::TestSuite& suite) {
#if defined(__x86_64__) && defined(__ELF__)   // the cases compile for the host and parse ELF (Windows emits COFF)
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
