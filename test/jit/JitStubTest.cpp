// The stub block and the resolver (plans/eco-run-jit-05-lazy-engine.md, Design 7 and 8, step 9),
// without MLIR: an EcoJIT, a stub block for f, g and h, a scheduler whose Work compiles g's unit
// from LLVM IR in process and links it, and a test ResolveTarget in place of the lazy engine.
// See JitTests.hpp.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../ForkedChild.hpp"
#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/allocator/StackUnwind.hpp"
#include "../../runtime/src/allocator/StackUnwindCapture.hpp"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoJitResolver.h"
#include "../../runtime/src/jit/EcoStubBlock.h"
#include "../../runtime/src/jit/EcoUnitScheduler.h"

#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/DebugInfo/DWARF/DWARFDataExtractor.h"
#include "llvm/DebugInfo/DWARF/DWARFDebugFrame.h"
#include "llvm/TargetParser/Triple.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include <string>

namespace {

using JitTestSupport::compileIR;
using JitTestSupport::objectBuffer;

// f(x) calls g with 8 integer and 10 double arguments: two of each on the stack.
const char *kUnitF = R"ir(
declare hidden i64 @g(i64, i64, i64, i64, i64, i64, i64, i64, double, double, double, double,
                      double, double, double, double, double, double)
define i64 @__eco_body.f(i64 %x) {
  %r = call i64 @g(i64 %x, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, double 1.5,
                   double 2.5, double 3.5, double 4.5, double 5.5, double 6.5, double 7.5,
                   double 8.5, double 9.5, double 10.5)
  ret i64 %r
}
)ir";

// g(a1..a8, d1..d10) = sum a_i * 7^i, times 1000, plus sum d_j * 4j (all exact).
std::string unitG() {
    std::string ir = "define i64 @__eco_body.g(";
    for (int i = 1; i <= 8; ++i) ir += "i64 %a" + std::to_string(i) + ", ";
    for (int j = 1; j <= 10; ++j) ir += std::string("double %d") + std::to_string(j) + (j < 10 ? ", " : "");
    ir += ") {\n  %s0 = add i64 0, 0\n";
    long long m = 1;
    for (int i = 1; i <= 8; ++i) {
        m *= 7;
        ir += "  %m" + std::to_string(i) + " = mul i64 %a" + std::to_string(i) + ", " + std::to_string(m) + "\n";
        ir += "  %s" + std::to_string(i) + " = add i64 %s" + std::to_string(i - 1) + ", %m" + std::to_string(i) + "\n";
    }
    ir += "  %t0 = fadd double 0.0, 0.0\n";
    for (int j = 1; j <= 10; ++j) {
        ir += "  %w" + std::to_string(j) + " = fmul double %d" + std::to_string(j) + ", " + std::to_string(4 * j) + ".0\n";
        ir += "  %t" + std::to_string(j) + " = fadd double %t" + std::to_string(j - 1) + ", %w" + std::to_string(j) + "\n";
    }
    ir += "  %ti = fptosi double %t10 to i64\n  %k = mul i64 %s8, 1000\n  %r = add i64 %k, %ti\n  ret i64 %r\n}\n";
    return ir;
}

int64_t expectedG(int64_t x) {
    int64_t a[8] = {x, 2, 3, 4, 5, 6, 7, 8};
    int64_t s = 0, m = 1;
    for (int i = 0; i < 8; ++i) {
        m *= 7;
        s += a[i] * m;
    }
    double t = 0;
    for (int j = 1; j <= 10; ++j) t += (j + 0.5) * (4.0 * j);
    return s * 1000 + (int64_t)t;
}

const char *kUnitH = R"ir(
define i64 @__eco_body.h(i64 %x) {
  %r = mul i64 %x, 3
  ret i64 %r
}
)ir";

/**
 * The lazy engine's stand-in: functions f, g, h in units 0, 1, 2; resolve demands the unit
 * from the scheduler and checks the stack walk while the mutator is parked.
 */
struct TestTarget : eco::jit::ResolveTarget {
    eco::jit::StubBlock *stubs = nullptr;
    eco::jit::UnitScheduler *scheduler = nullptr;
    std::atomic<int> resolves{0};
    std::pair<uint64_t, uint64_t> callerRange{0, 0};   // f's body
    std::string walkError = "the walk did not run";
    bool recordWalkFrame = false;

    void *resolve(uint32_t i) override {
        ++resolves;
        checkWalk();
        scheduler->demand(i, i);
        eco::jit::serializeInstructionStream();
        return reinterpret_cast<void *>(stubs->slotValue(i));
    }
    [[noreturn]] void failFromInitialiser(uint32_t) override { std::abort(); }

    // The GC's walk (libunwind over the registered FDEs) steps from here through
    // eco_jit_resolve and the resolver into f's body; at the resolver's frame, [rbp+8] is the
    // return address into f (the frame rule).
    void checkWalk() {
        Elm::StackUnwind::Context ctx(Elm::StackUnwind::NoCapture{});
        Elm::StackUnwind::captureHere(ctx);
        Elm::StackUnwind::Cursor c(ctx);
        const uint64_t rlo = reinterpret_cast<uint64_t>(&__eco_jit_resolver);
        const uint64_t rhi = reinterpret_cast<uint64_t>(&__eco_jit_resolver_end);
        bool sawResolver = false;
        for (int k = 0; k < 16 && c.step(); ++k) {
            uint64_t ip = c.ip();
            if (ip >= rlo && ip < rhi) {
                sawResolver = true;
#if defined(__x86_64__)
                uintptr_t rbp = 0;
                if (!c.getRegister(6, rbp)) {
                    walkError = "no rbp at the resolver frame";
                    return;
                }
                uint64_t ret = *reinterpret_cast<uint64_t *>(rbp + 8);
                if (ret < callerRange.first || ret >= callerRange.second) {
                    walkError = "[rbp+8] at the resolver frame is not a return address into f";
                    return;
                }
#endif
                continue;
            }
            if (sawResolver) {
                walkError = (ip > callerRange.first && ip <= callerRange.second)
                                ? ""
                                : "the frame after the resolver is not f's body";
                return;
            }
        }
        walkError = sawResolver ? "the walk ended after the resolver" : "the walk never met the resolver";
    }
};

// The spike's call: f(1) calls g, not yet lowered, with 18 arguments through its stub, lazy
// entry and the resolver; the result is exact. The second call does not enter resolve. The walk
// inside resolve steps through the resolver into f. The stub object lists every slot.
#if !defined(_WIN32)   // no Win64 resolver (M33c): a lazy entry there ends the process with 125
void testLazyCallThroughResolver() {
    JitTestSupport::initNativeTarget();
    Elm::StackMap map;
    eco::EcoJITOptions o;
    o.codeSlabBytes = 64u << 20;
    o.stackMap = &map;
    auto jitOr = eco::EcoJIT::create(o);
    if (!jitOr) TEST_FAIL("EcoJIT::create: " + llvm::toString(jitOr.takeError()));
    std::unique_ptr<eco::EcoJIT> jit = std::move(*jitOr);

    std::vector<eco::IndexedFunction> fns(3);
    fns[0].name = "f";
    fns[1].name = "g";
    fns[2].name = "h";
    for (uint32_t i = 0; i < 3; ++i) fns[i].unit = i;
    auto stubsOr = eco::jit::StubBlock::create(jit->codeSlab(), fns, 0, 3,
                                              reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubsOr) TEST_FAIL("StubBlock::create: " + llvm::toString(stubsOr.takeError()));
    std::unique_ptr<eco::jit::StubBlock> stubs = std::move(*stubsOr);
    std::vector<std::pair<std::string, uint64_t>> stubSyms, slotSyms;
    for (uint32_t i = 0; i < 3; ++i) {
        stubSyms.push_back({fns[i].name, stubs->stubAddress(i)});
        slotSyms.push_back({"__eco_slot." + fns[i].name, stubs->slotAddress(i)});
    }
    if (auto err = jit->defineAbsolute(stubSyms, true)) TEST_FAIL(llvm::toString(std::move(err)));
    if (auto err = jit->defineAbsolute(slotSyms, false)) TEST_FAIL(llvm::toString(std::move(err)));

    eco::jit::JitObject stubObject = stubs->describe(fns);
    TEST_ASSERT(stubObject.name == "<eco stub object>");
    int slotsListed = 0;
    for (const auto &s : stubObject.symbols) slotsListed += s.name.rfind("__eco_slot.", 0) == 0;
    TEST_ASSERT(slotsListed == 3);
    jit->announceObject(stubObject);

    std::mutex linkMutex;
    std::vector<std::string> unitIR = {kUnitF, unitG(), kUnitH};
    auto makeUnit = [&](uint32_t u) -> bool {
        std::lock_guard<std::mutex> lock(linkMutex);
        std::string body = "__eco_body." + fns[u].name;
        auto obj = jit->linkObject(objectBuffer(compileIR(unitIR[u]), "unit-" + fns[u].name), {body});
        if (!obj) {
            std::fprintf(stderr, "unit %u: %s\n", u, llvm::toString(obj.takeError()).c_str());
            return false;
        }
        auto addr = jit->lookupAll({body});
        if (!addr) {
            llvm::consumeError(addr.takeError());
            return false;
        }
        stubs->publish(u, (*addr)[0]);
        return true;
    };
    TestTarget target;
    eco::jit::UnitScheduler scheduler(
        3, 2, eco::jit::kCompileThreadStackBytes, {},
        [](uint32_t, uint32_t, eco::jit::LowerReason, const std::atomic<bool> *) {
            return eco::jit::LowerOutcome{eco::jit::LowerResult::Lowered, 0};
        },
        [&](uint32_t u, uint32_t) {
            eco::jit::setOnCompileThread(true);
            bool ok = makeUnit(u);
            eco::jit::setOnCompileThread(false);
            return ok;
        });
    target.stubs = stubs.get();
    target.scheduler = &scheduler;
    // Unit f up front, as a start-up unit.
    std::vector<uint32_t> startUp{0};
    TEST_ASSERT(scheduler.runAll(startUp));
    eco::jit::serializeInstructionStream();
    auto fBody = jit->lookupAll({"__eco_body.f"});
    if (!fBody) TEST_FAIL(llvm::toString(fBody.takeError()));
    target.callerRange = {(*fBody)[0], (*fBody)[0] + 4096};
    if (!eco::jit::setResolveTarget(&target)) TEST_FAIL("another resolve target is set");
    struct Clear {
        ~Clear() { eco::jit::setResolveTarget(nullptr); }
    } clear;

    TEST_ASSERT(stubs->slotValue(1) == stubs->lazyEntryAddress(1));
    auto f = reinterpret_cast<int64_t (*)(int64_t)>(stubs->stubAddress(0));
    const int64_t first = f(1);
    if (first != expectedG(1))
        TEST_FAIL("f(1) through the resolver returned " + std::to_string(first) + ", not " +
                  std::to_string(expectedG(1)));
    TEST_ASSERT(target.resolves == 1);
    if (!target.walkError.empty()) TEST_FAIL("stack walk inside resolve: " + target.walkError);
    TEST_ASSERT(stubs->slotValue(1) != stubs->lazyEntryAddress(1));
    TEST_ASSERT(f(2) == expectedG(2));
    TEST_ASSERT(target.resolves == 1);   // the second call does not enter resolve
    // h is called straight through its stub from C++: its unit is lowered on that first call.
    auto h = reinterpret_cast<int64_t (*)(int64_t)>(stubs->stubAddress(2));
    target.callerRange = {0, 0};
    TEST_ASSERT(h(14) == 42);
    TEST_ASSERT(target.resolves == 2);
    TEST_ASSERT(scheduler.state(2) == eco::jit::UnitState::Published);
}
#endif

// The stub block's CIE and FDE parse with DWARFDebugFrame (EH frame mode, at their real address)
// to Design 7's program: the CFA is the caller's call frame, and the FDE covers the code part.
void testStubUnwindBytesParse() {
#if defined(__x86_64__)
    JitTestSupport::initNativeTarget();
    auto slab = eco::jit::CodeSlab::create(16u << 20);
    if (!slab) TEST_FAIL(llvm::toString(slab.takeError()));
    std::vector<eco::IndexedFunction> fns(5);
    for (int i = 0; i < 5; ++i) fns[i].name = "fn" + std::to_string(i);
    auto stubs = eco::jit::StubBlock::create(**slab, fns, 0, 5,
                                             reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubs) TEST_FAIL(llvm::toString(stubs.takeError()));
    auto [ulo, uhi] = (*stubs)->unwindRange();
    auto [clo, chi] = (*stubs)->codeRange();
    llvm::StringRef bytes(reinterpret_cast<const char *>(ulo), uhi - ulo);
    llvm::DWARFDataExtractor data(bytes, /*IsLittleEndian=*/true, /*AddressSize=*/8);
    llvm::DWARFDebugFrame frame(llvm::Triple::x86_64, /*IsEH=*/true, ulo);
    if (auto err = frame.parse(data)) TEST_FAIL("DWARFDebugFrame: " + llvm::toString(std::move(err)));
    int cies = 0, fdes = 0;
    for (const llvm::dwarf::FrameEntry &e : frame.entries()) {
        if (e.getLength() == 0)
            continue;   // the terminator
        if (const auto *cie = llvm::dyn_cast<llvm::dwarf::CIE>(&e)) {
            ++cies;
            if (cie->getCodeAlignmentFactor() != 1)
                TEST_FAIL("CIE code alignment " + std::to_string(cie->getCodeAlignmentFactor()) +
                          " data " + std::to_string(cie->getDataAlignmentFactor()) + " ra " +
                          std::to_string(cie->getReturnAddressRegister()) + " aug '" +
                          cie->getAugmentationString().str() + "'");
            TEST_ASSERT(cie->getDataAlignmentFactor() == -8);
            TEST_ASSERT(cie->getReturnAddressRegister() == 16);
            std::vector<std::pair<uint8_t, std::vector<uint64_t>>> prog;
            for (const auto &inst : cie->cfis())
                if (inst.Opcode != llvm::dwarf::DW_CFA_nop)
                    prog.push_back({inst.Opcode, std::vector<uint64_t>(inst.Ops.begin(), inst.Ops.end())});
            if (prog.size() != 2) TEST_FAIL("the CIE program has " + std::to_string(prog.size()) + " instructions");
            TEST_ASSERT(prog[0].first == llvm::dwarf::DW_CFA_def_cfa);
            TEST_ASSERT(prog[0].second.size() >= 2 && prog[0].second[0] == 7 && prog[0].second[1] == 8);
            TEST_ASSERT(prog[1].first == llvm::dwarf::DW_CFA_offset);
            TEST_ASSERT(prog[1].second.size() >= 2 && prog[1].second[0] == 16);
        } else if (const auto *fde = llvm::dyn_cast<llvm::dwarf::FDE>(&e)) {
            ++fdes;
            TEST_ASSERT(fde->getInitialLocation() == clo);
            TEST_ASSERT(fde->getAddressRange() == chi - clo);
            for (const auto &inst : fde->cfis()) TEST_ASSERT(inst.Opcode == llvm::dwarf::DW_CFA_nop);
        }
    }
    TEST_ASSERT(cies == 1 && fdes == 1);
    // Each stub jumps through its slot; each slot starts at its lazy entry.
    for (uint32_t i = 0; i < 5; ++i) {
        const auto *s = reinterpret_cast<const uint8_t *>((*stubs)->stubAddress(i));
        TEST_ASSERT(s[0] == 0xff && s[1] == 0x25);
        int32_t disp;
        std::memcpy(&disp, s + 2, 4);
        TEST_ASSERT((*stubs)->stubAddress(i) + 6 + disp == (*stubs)->slotAddress(i));
        TEST_ASSERT((*stubs)->slotValue(i) == (*stubs)->lazyEntryAddress(i));
        const auto *e = reinterpret_cast<const uint8_t *>((*stubs)->lazyEntryAddress(i));
        uint32_t idx;
        std::memcpy(&idx, e + 2, 4);
        TEST_ASSERT(e[0] == 0x41 && e[1] == 0xbb && idx == i);
    }
#endif
}

#if defined(__x86_64__) && defined(__ELF__)
// The callee returns rax + 2 * r10 as it found them; the caller sets rax = 0x1234 and
// r10 = 0x77 and calls through the stub in rdi, so the call passes through the lazy entry and the
// resolver, which must keep both (the variadic vector count and the static chain).
__asm__(R"(
    .pushsection .text
    .globl  eco_test_rax_r10_body
    .type   eco_test_rax_r10_body,@function
eco_test_rax_r10_body:
    leaq    (%rax,%r10,2), %rax
    retq
    .globl  eco_test_call_rax_r10
    .type   eco_test_call_rax_r10,@function
eco_test_call_rax_r10:
    pushq   %rbp
    movq    %rsp, %rbp
    movl    $0x1234, %eax
    movl    $0x77, %r10d
    callq   *%rdi
    popq    %rbp
    retq
    .popsection
)");
extern "C" int64_t eco_test_rax_r10_body();
extern "C" int64_t eco_test_call_rax_r10(uint64_t stub);

/**
 * Serves every function with eco_test_rax_r10_body.
 */
struct RaxTarget : eco::jit::ResolveTarget {
    int resolves = 0;
    void *resolve(uint32_t) override {
        ++resolves;
        return reinterpret_cast<void *>(&eco_test_rax_r10_body);
    }
    [[noreturn]] void failFromInitialiser(uint32_t) override { std::abort(); }
};
#endif

// rax and r10 reach the callee through the stub, the lazy entry and the resolver unchanged (the
// review's test gap: only the 8 integer and 10 vector argument registers were checked).
void testResolverKeepsRaxR10() {
#if defined(__x86_64__) && defined(__ELF__)
    auto slab = eco::jit::CodeSlab::create(16u << 20);
    if (!slab) TEST_FAIL(llvm::toString(slab.takeError()));
    std::vector<eco::IndexedFunction> fns(1);
    fns[0].name = "rax_r10";
    auto stubs = eco::jit::StubBlock::create(**slab, fns, 0, 1,
                                             reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubs) TEST_FAIL(llvm::toString(stubs.takeError()));
    RaxTarget target;
    if (!eco::jit::setResolveTarget(&target)) TEST_FAIL("another resolve target is set");
    const int64_t r = eco_test_call_rax_r10((*stubs)->stubAddress(0));
    eco::jit::setResolveTarget(nullptr);
    TEST_ASSERT(target.resolves == 1);
    if (r != 0x1234 + 2 * 0x77)
        TEST_FAIL("rax/r10 through the resolver gave " + std::to_string(r) + ", not " +
                  std::to_string(0x1234 + 2 * 0x77));
#endif
}

// Returns the 32-bit word at `p`.
uint32_t word(const uint8_t *p) {
    uint32_t w;
    std::memcpy(&w, p, 4);
    return w;
}

// The arm64 byte writers, checked on any host (the review's test gap; lazy mode is off on arm64
// until 05's Mac step): the CIE and FDE parse with DWARFDebugFrame for aarch64 to Design 7's
// program (CFA sp + 0, x30 same value); each stub's adrp/ldr reaches its slot and ends in
// `br x16`; each lazy entry loads its index into w17 and branches through a cell holding the
// resolver. This LLVM has no AArch64 target (targets built: X86, NVPTX, AMDGPU), so the
// instructions are decoded by hand, not by the AArch64 disassembler.
void testArm64BytesParse() {
    constexpr uint32_t kCount = 5, kFirst = 100;
    const uint64_t codeAddr = 0x7f0000100000ull, slotsAddr = 0x7f0000203000ull,
                   unwindAddr = 0x7f0000102000ull, resolver = 0x5500aabbccddull;
    const uint64_t lazyOffset = kCount * 16;
    std::vector<uint8_t> code(lazyOffset + eco::jit::stublayout::arm64LazyBytes(kCount), 0);
    eco::jit::stublayout::writeArm64Code(code.data(), codeAddr, lazyOffset, slotsAddr, kFirst,
                                         kCount, resolver);
    for (uint32_t k = 0; k < kCount; ++k) {
        const uint8_t *s = code.data() + 16 * k;
        const uint64_t sAddr = codeAddr + 16 * k, slot = slotsAddr + 8 + 8 * k;
        const uint32_t adrp = word(s), ldr = word(s + 4);
        TEST_ASSERT((adrp & 0x9f00001f) == 0x90000010);   // adrp x16
        int64_t imm = (int64_t)(((adrp >> 5) & 0x7ffff) << 2 | ((adrp >> 29) & 3));
        if (imm & (1 << 20)) imm -= 1 << 21;
        TEST_ASSERT((uint64_t)(((int64_t)(sAddr >> 12) + imm) << 12) == (slot & ~0xfffull));
        TEST_ASSERT((ldr & 0xffc003ff) == 0xf9400210);    // ldr x16, [x16, #imm]
        TEST_ASSERT(((ldr >> 10) & 0xfff) * 8 == (slot & 0xfff));
        TEST_ASSERT(word(s + 8) == 0xd61f0200);           // br x16
    }
    int entries = 0;
    for (uint64_t off = lazyOffset; off + 16 <= code.size(); off += 4) {
        const uint8_t *e = code.data() + off;
        if ((word(e) & 0xffe0001f) != 0x52800011) continue;   // movz w17, #imm
        const uint32_t movk = word(e + 4), ldr = word(e + 8);
        TEST_ASSERT((movk & 0xffe0001f) == 0x72a00011);       // movk w17, #imm, lsl 16
        const uint32_t index = ((word(e) >> 5) & 0xffff) | (((movk >> 5) & 0xffff) << 16);
        TEST_ASSERT(index == kFirst + (uint32_t)entries);
        TEST_ASSERT((ldr & 0xff00001f) == 0x58000010);        // ldr x16, literal
        int64_t words = (ldr >> 5) & 0x7ffff;
        if (words & (1 << 18)) words -= 1 << 19;
        const uint64_t cell = codeAddr + off + 8 + 4 * words;
        TEST_ASSERT(cell >= codeAddr && cell + 8 <= codeAddr + code.size());
        uint64_t target;
        std::memcpy(&target, code.data() + (cell - codeAddr), 8);
        TEST_ASSERT(target == resolver);
        TEST_ASSERT(word(e + 12) == 0xd61f0200);              // br x16
        ++entries;
        off += 12;
    }
    TEST_ASSERT(entries == (int)kCount);

    uint8_t unwind[56];
    eco::jit::stublayout::writeArm64Unwind(unwind, unwindAddr, codeAddr, code.size());
    llvm::StringRef bytes(reinterpret_cast<const char *>(unwind), sizeof unwind);
    llvm::DWARFDataExtractor data(bytes, /*IsLittleEndian=*/true, /*AddressSize=*/8);
    llvm::DWARFDebugFrame frame(llvm::Triple::aarch64, /*IsEH=*/true, unwindAddr);
    if (auto err = frame.parse(data)) TEST_FAIL("DWARFDebugFrame (aarch64): " + llvm::toString(std::move(err)));
    int cies = 0, fdes = 0;
    for (const llvm::dwarf::FrameEntry &e : frame.entries()) {
        if (e.getLength() == 0) continue;
        if (const auto *cie = llvm::dyn_cast<llvm::dwarf::CIE>(&e)) {
            ++cies;
            TEST_ASSERT(cie->getCodeAlignmentFactor() == 1);
            TEST_ASSERT(cie->getDataAlignmentFactor() == -8);
            TEST_ASSERT(cie->getReturnAddressRegister() == 30);
            std::vector<std::pair<uint8_t, std::vector<uint64_t>>> prog;
            for (const auto &inst : cie->cfis())
                if (inst.Opcode != llvm::dwarf::DW_CFA_nop)
                    prog.push_back({inst.Opcode, std::vector<uint64_t>(inst.Ops.begin(), inst.Ops.end())});
            TEST_ASSERT(prog.size() == 2);
            TEST_ASSERT(prog[0].first == llvm::dwarf::DW_CFA_def_cfa);
            TEST_ASSERT(prog[0].second.size() >= 2 && prog[0].second[0] == 31 && prog[0].second[1] == 0);
            TEST_ASSERT(prog[1].first == llvm::dwarf::DW_CFA_same_value);
            TEST_ASSERT(prog[1].second.size() >= 1 && prog[1].second[0] == 30);
        } else if (const auto *fde = llvm::dyn_cast<llvm::dwarf::FDE>(&e)) {
            ++fdes;
            TEST_ASSERT(fde->getInitialLocation() == codeAddr);
            TEST_ASSERT(fde->getAddressRange() == code.size());
        }
    }
    TEST_ASSERT(cies == 1 && fdes == 1);
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
// What a redirect scenario does after `publish`.
enum class RedirectCase { Published, LazyEntry, OutsideSlab, NotCovered };

// A stub block for three functions in a slab of its own; function 1 is published at a 16-byte
// `ret` in the slab, then redirected as `which` says. Returns 0 if the redirect returned and the
// slot holds the new body.
int redirectScenario(RedirectCase which) {
    auto slabOr = eco::jit::CodeSlab::create(16u << 20);
    if (!slabOr) {
        std::fprintf(stderr, "CodeSlab::create: %s\n", llvm::toString(slabOr.takeError()).c_str());
        return 1;
    }
    eco::jit::CodeSlab &slab = **slabOr;
    std::vector<eco::IndexedFunction> fns(3);
    for (uint32_t i = 0; i < 3; ++i) {
        fns[i].name = std::string(1, static_cast<char>('f' + i));
        fns[i].unit = i;
    }
    auto stubsOr = eco::jit::StubBlock::create(slab, fns, 0, 3,
                                              reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubsOr) {
        std::fprintf(stderr, "StubBlock::create: %s\n", llvm::toString(stubsOr.takeError()).c_str());
        return 1;
    }
    eco::jit::StubBlock &stubs = **stubsOr;
    uint64_t bodies[2];
    for (uint64_t &body : bodies) {
        if (!slab.prepareLink(4096).empty()) return 1;
        uint8_t *p = slab.allocateCode(16, 16);
        if (!p) return 1;
        p[0] = 0xC3;
        if (!slab.sealCode(p, 16) || !slab.endLink()) return 1;
        body = reinterpret_cast<uint64_t>(p);
    }
    static const uint8_t outside[16] = {0xC3};
    switch (which) {
    case RedirectCase::Published:
        stubs.publish(1, bodies[0]);
        stubs.redirect(1, bodies[1]);
        if (stubs.slotValue(1) != bodies[1]) return 1;
        // The other slots still hold their lazy entries.
        return stubs.slotValue(0) == stubs.lazyEntryAddress(0) &&
                       stubs.slotValue(2) == stubs.lazyEntryAddress(2)
                   ? 0
                   : 1;
    case RedirectCase::LazyEntry:
        stubs.redirect(1, bodies[1]);
        return 0;
    case RedirectCase::OutsideSlab:
        stubs.publish(1, bodies[0]);
        stubs.redirect(1, reinterpret_cast<uint64_t>(&outside[0]));
        return 0;
    case RedirectCase::NotCovered:
        stubs.redirect(3, bodies[1]);
        return 0;
    }
    return 1;
}

// RedirectNeedsPublishedSlot (HEAP_105): `redirect` stores the new body of a published function
// and leaves the other slots alone; it aborts, naming HEAP_105, for a slot that still holds its
// lazy entry, for a body outside the code slab and for a function the block does not cover.
void testRedirectNeedsPublishedSlot() {
    ForkedChild::ChildResult ok =
        ForkedChild::runInChild([] { return redirectScenario(RedirectCase::Published); });
    if (!WIFEXITED(ok.status) || WEXITSTATUS(ok.status) != 0)
        TEST_FAIL("redirect of a published slot failed (status " + std::to_string(ok.status) +
                  "): " + ok.stderrText);
    const std::pair<RedirectCase, const char *> refusals[] = {
        {RedirectCase::LazyEntry, "whose slot holds its lazy entry"},
        {RedirectCase::OutsideSlab, "to a body outside the code slab"},
        {RedirectCase::NotCovered, "which this stub block does not cover"},
    };
    for (const auto &[which, why] : refusals) {
        const RedirectCase w = which;
        ForkedChild::ChildResult r = ForkedChild::runInChild([w] { return redirectScenario(w); });
        if (!WIFSIGNALED(r.status) || WTERMSIG(r.status) != SIGABRT)
            TEST_FAIL(std::string("redirect ") + why + " did not abort (status " +
                      std::to_string(r.status) + "): " + r.stderrText);
        if (r.stderrText.find("HEAP_105") == std::string::npos ||
            r.stderrText.find(why) == std::string::npos)
            TEST_FAIL("wrong message: " + r.stderrText);
    }
}
#endif

}  // namespace

void registerJitStubTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitStub: an 18-argument call through stub, lazy entry and resolver",
                                testLazyCallThroughResolver));
#endif
    suite.add(Testing::TestCase("JitStub: the stub block's CIE and FDE parse to Design 7's program",
                                testStubUnwindBytesParse));
    suite.add(Testing::TestCase("JitStub: rax and r10 survive the resolver", testResolverKeepsRaxR10));
    suite.add(Testing::TestCase("JitStub: the arm64 stub, lazy entry and unwind bytes decode",
                                testArm64BytesParse));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitStub/RedirectNeedsPublishedSlot", testRedirectNeedsPublishedSlot));
#endif
}
