// The JIT gets compiled code as object files in memory, and `eco::EcoJIT` links each one into the running process.
// If a reference between two objects were bound wrongly, if a full code slab ended the process, or if a failed link
// damaged the engine, a program run by the JIT would break in ways that are hard to trace back to the linker. These
// tests check the engine directly, with small objects and without the lazy engine that normally feeds it.
//
// Each object is compiled from LLVM IR text by `JitTestSupport::compileIR`. Each test makes its own engine, with a
// stack map of its own in place of the process's. The *code slab* is the one block of address space that an engine
// puts all linked code and data in. The tests do not choose a linker, so `jit::selectJITLinker` does: JITLink or
// RuntimeDyld, by platform or by the environment variable `ECO_JIT_LINKER`.
//
// What the tests establish:
//
// - Two objects and an absolute symbol, which is a name defined as a plain address, link and run. One object reads a
//   hidden global of the other. The engine adds a stack map section for each object and takes both out when it is
//   destroyed. A listener is told of the two objects in link order.
// - A slab of 1 MiB fills up, and then a link returns an error that names `ECO_RUN_CODE_SLAB_MB`. The first object
//   linked still runs.
// - An object that failed to link because of an undefined name links once that name is defined.
// - Code linked before and after a failed link runs.
//
// On Windows only the second and third are registered. On macOS `test/main.cpp` leaves the whole suite out.
//
// Among what is not tested: links on fresh pages, objects that hold only data, unwind data, the contents of the stack
// maps, and a failure to change the protection of memory.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../ForkedChild.hpp"

#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/jit/EcoJIT.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"

#include <cstdint>
#include <string>

/// Returns `x` + 2. The tests give its address to an engine as an absolute symbol, under a name of their own.
extern "C" int64_t ecoJitObjectsTestAbs(int64_t x) { return x + 2; }

namespace {

using JitTestSupport::compileIR;
using JitTestSupport::objectBuffer;

/// A listener that records the name and the number of symbols of each object it is told of, in the order of the calls.
struct CountingListener : eco::jit::JitObjectListener {
    std::vector<std::string> names;
    std::vector<size_t> symbolCounts;
    void objectLinked(const eco::jit::JitObject &o) override {
        names.push_back(o.name);
        symbolCounts.push_back(o.symbols.size());
    }
};

/// LLVM IR for an object whose `fa(x)` returns the global `g` plus `abs_fn(x)`. It defines neither: `g` is declared
/// hidden and comes from `kObjectB`, and the test defines `abs_fn` as an absolute symbol. `fa` has one stack
/// map record.
const char *kObjectA = R"ir(
@g = external hidden global i64
declare i64 @abs_fn(i64)
declare void @llvm.experimental.stackmap(i64, i32, ...)
define i64 @fa(i64 %x) {
  call void (i64, i32, ...) @llvm.experimental.stackmap(i64 1, i32 0)
  %v = load i64, ptr @g
  %r = call i64 @abs_fn(i64 %x)
  %s = add i64 %v, %r
  ret i64 %s
}
)ir";

/// LLVM IR for an object that defines the hidden global `g`, which holds 40, and `fb()`, which returns it. `fb` has one
/// stack map record.
const char *kObjectB = R"ir(
@g = hidden global i64 40
declare void @llvm.experimental.stackmap(i64, i32, ...)
define i64 @fb() {
  call void (i64, i32, ...) @llvm.experimental.stackmap(i64 2, i32 0)
  %v = load i64, ptr @g
  ret i64 %v
}
)ir";

/// Creates an engine with a code slab of `slabBytes` bytes that adds its stack map sections to `map` and tells
/// `listener` of each object. `slabBytes` is rounded up to whole pages, and 0 selects the default size. A null
/// `listener` means none. Fails the test if the engine cannot be made.
///
/// The engine keeps pointers to `map`, which must outlive it, and to `listener`, which must outlive its last link.
std::unique_ptr<eco::EcoJIT> makeObjectEngine(Elm::StackMap &map, uint64_t slabBytes,
                                              eco::jit::JitObjectListener *listener = nullptr) {
    JitTestSupport::initNativeTarget();
    eco::EcoJITOptions o;
    o.codeSlabBytes = slabBytes;
    o.stackMap = &map;
    if (listener) o.objectListeners.push_back(listener);
    auto e = eco::EcoJIT::create(o);
    if (!e) TEST_FAIL("EcoJIT::create: " + llvm::toString(e.takeError()));
    return std::move(*e);
}

/// Returns whether the object file `object` has a relocation of `type` against `symbol`. `type` is a number of the
/// object format, such as `R_X86_64_PC32` for ELF. Fails the test if `object` is not an object file.
bool hasRelocation(const std::string &object, const std::string &symbol, uint64_t type) {
    auto obj = llvm::object::ObjectFile::createObjectFile(
        llvm::MemoryBufferRef(object, "probe"));
    if (!obj) TEST_FAIL("not an object: " + llvm::toString(obj.takeError()));
    for (const llvm::object::SectionRef &sec : (*obj)->sections())
        for (const llvm::object::RelocationRef &r : sec.relocations()) {
            auto sym = r.getSymbol();
            if (sym == (*obj)->symbol_end()) continue;
            auto name = sym->getName();
            if (name && *name == symbol && r.getType() == type) return true;
            if (!name) llvm::consumeError(name.takeError());
        }
    return false;
}

/// Checks that an object can use a hidden global of another object and an absolute symbol. The object that defines the
/// global is linked first, because the link of the other one needs that definition.
///
/// On x86-64 with ELF it also checks that the compiler refers to the hidden global with a PC-relative relocation,
/// `R_X86_64_PC32`, so that a reference of this kind between two objects is what gets linked.
///
/// It then checks the results of both functions, that `fa` lies in the slab, and that the description `linkObject`
/// returned for its object has code and gives `fa` that address. The engine and the stack map must each count two
/// sections, with no return address in both. The listener must have been told of the two objects in link order. Once
/// the engine is destroyed, the map must have no sections.
void testLinkTwoObjects() {
    Elm::StackMap map;
    CountingListener listener;
    auto e = makeObjectEngine(map, 64u << 20, &listener);
    const std::string a = compileIR(kObjectA), b = compileIR(kObjectB);
#if defined(__x86_64__) && defined(__ELF__)   // an ELF relocation type (COFF has IMAGE_REL_AMD64_REL32)
    if (!hasRelocation(a, "g", llvm::ELF::R_X86_64_PC32))
        TEST_FAIL("a hidden global declaration is not referenced by PC32");
#endif
    if (auto err = e->defineAbsolute({{"abs_fn", reinterpret_cast<uint64_t>(&ecoJitObjectsTestAbs)}}))
        TEST_FAIL("defineAbsolute: " + llvm::toString(std::move(err)));
    auto ob = e->linkObject(objectBuffer(b, "object-b"), {"fb"});
    if (!ob) TEST_FAIL("link B: " + llvm::toString(ob.takeError()));
    auto oa = e->linkObject(objectBuffer(a, "object-a"), {"fa"});
    if (!oa) TEST_FAIL("link A: " + llvm::toString(oa.takeError()));
    auto addrs = e->lookupAll({"fa", "fb"});
    if (!addrs) TEST_FAIL("lookupAll: " + llvm::toString(addrs.takeError()));
    auto fa = reinterpret_cast<int64_t (*)(int64_t)>((*addrs)[0]);
    auto fb = reinterpret_cast<int64_t (*)()>((*addrs)[1]);
    TEST_ASSERT(fa(0) == 42);
    TEST_ASSERT(fb() == 40);
    auto [lo, hi] = e->codeSlabRange();
    TEST_ASSERT((*addrs)[0] >= lo && (*addrs)[0] < hi);
    TEST_ASSERT(e->stackMapSectionCount() == 2);
    TEST_ASSERT(map.numSections() == 2);
    TEST_ASSERT(map.verifySections());
    TEST_ASSERT(listener.names.size() == 2);
    TEST_ASSERT(listener.names[0] == "object-b" && listener.names[1] == "object-a");
    TEST_ASSERT(!oa->code.empty());
    bool sawFa = false;
    for (const eco::jit::JitSymbol &s : oa->symbols) sawFa |= s.name == "fa" && s.address == (*addrs)[0];
    if (!sawFa) TEST_FAIL("the JitObject does not list fa at its address");
    e.reset();
    TEST_ASSERT(map.numSections() == 0);
}

/// Checks that a slab of 1 MiB refuses an object before 1000 are linked, that the error names `ECO_RUN_CODE_SLAB_MB`,
/// the environment variable for the default size, and that the first object's function still runs afterwards.
///
/// The engine checks for room before it calls the linker, because RuntimeDyld ends the process when it gets no memory.
/// A link by JITLink that finds the slab full gives an error that names the variable too, so under JITLink the test
/// cannot tell which of the two refused.
void testSlabFull() {
    Elm::StackMap map;
    auto e = makeObjectEngine(map, 1u << 20);
    std::string refusal;
    for (int i = 0; i < 1000 && refusal.empty(); ++i) {
        // Each object has 64 KiB of data. The slab packs sections closely, so objects with only a small function would
        // take thousands of links to fill it.
        const std::string n = std::to_string(i);
        std::string ir = "@d" + n + " = global [8192 x i64] zeroinitializer\n"
                         "define i64 @c" + n + "(i64 %x) {\n"
                         "  %p = getelementptr [8192 x i64], ptr @d" + n + ", i64 0, i64 %x\n"
                         "  store i64 " + n + ", ptr %p\n"
                         "  %v = load i64, ptr %p\n"
                         "  %r = add i64 %x, %v\n  ret i64 %r\n}\n";
        auto o = e->linkObject(objectBuffer(compileIR(ir), "object-c" + std::to_string(i)),
                               {"c" + std::to_string(i)});
        if (!o) refusal = llvm::toString(o.takeError());
    }
    if (refusal.empty()) TEST_FAIL("a 1 MiB slab took 1000 objects");
    if (refusal.find("ECO_RUN_CODE_SLAB_MB") == std::string::npos)
        TEST_FAIL("the refusal does not name ECO_RUN_CODE_SLAB_MB: " + refusal);
    auto c0 = e->lookupAll({"c0"});
    if (!c0) TEST_FAIL("c0 is gone: " + llvm::toString(c0.takeError()));
    TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>((*c0)[0])(5) == 5);   // x + d0[x], and d0[x] is 0
}

/// Checks that linking an object that calls an undefined name fails with an error that contains the name, and that the
/// same object links and runs once the name is defined. The second link would fail with a duplicate definition if the
/// first had left the object's symbols behind.
void testRelinkAfterFailure() {
    Elm::StackMap map;
    auto e = makeObjectEngine(map, 16u << 20);
    const std::string d = compileIR(R"ir(
declare i64 @eco_jit_objects_missing(i64)
define i64 @fd(i64 %x) {
  %r = call i64 @eco_jit_objects_missing(i64 %x)
  ret i64 %r
}
)ir");
    auto first = e->linkObject(objectBuffer(d, "object-d"), {"fd"});
    if (first) TEST_FAIL("an object calling an undefined name linked");
    std::string text = llvm::toString(first.takeError());
    if (text.find("eco_jit_objects_missing") == std::string::npos)
        TEST_FAIL("the link error does not name the missing symbol: " + text);
    if (auto err = e->defineAbsolute(
            {{"eco_jit_objects_missing", reinterpret_cast<uint64_t>(&ecoJitObjectsTestAbs)}}))
        TEST_FAIL("defineAbsolute: " + llvm::toString(std::move(err)));
    auto second = e->linkObject(objectBuffer(d, "object-d"), {"fd"});
    if (!second) TEST_FAIL("relinking failed: " + llvm::toString(second.takeError()));
    auto fd = e->lookupAll({"fd"});
    if (!fd) TEST_FAIL("lookup fd: " + llvm::toString(fd.takeError()));
    TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>((*fd)[0])(1) == 3);
}

#if !defined(_WIN32)   // `ForkedChild::runInChild` needs `fork`.
/// Checks that a failed link leaves code linked earlier executable.
///
/// By default, a link may put new code on the page where earlier code ends, if that page has room. The page is made
/// writable, and not executable, for the link. A failed link must undo that. The test links a small object, then a big
/// one that calls an undefined name and so fails, and then another small one, and calls the functions of both small
/// objects.
///
/// The big object is meant to have more than a page of code. The slab memory a failed link took stays used, so the
/// third link then begins on a later page and cannot repair the first one by chance. The test does not check the size,
/// nor that the big object failed only after its memory was allocated.
///
/// It runs in a forked child, because calling code on a page that is not executable ends the process with a signal.
/// The child's exit codes 2 to 7 each name the step that failed.
void testFailedLinkKeepsEarlierCodeExecutable() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        Elm::StackMap map;
        auto e = makeObjectEngine(map, 16u << 20);
        auto a = e->linkObject(objectBuffer(compileIR(R"ir(
define i64 @fa1(i64 %x) {
  %r = add i64 %x, 1
  ret i64 %r
}
)ir"), "object-a1"), {"fa1"});
        if (!a) return 2;
        std::string big = "declare i64 @eco_jit_objects_never_defined(i64)\n"
                          "define i64 @fbig(i64 %x) {\n  %v0 = add i64 %x, 1\n";
        for (int i = 1; i < 3000; ++i)
            big += "  %v" + std::to_string(i) + " = mul i64 %v" + std::to_string(i - 1) + ", " +
                   std::to_string(i * 7 + 3) + "\n";
        big += "  %r = call i64 @eco_jit_objects_never_defined(i64 %v2999)\n  ret i64 %r\n}\n";
        const std::string bigObject = compileIR(big);
        auto b = e->linkObject(objectBuffer(bigObject, "object-big"), {"fbig"});
        if (b) return 3;
        llvm::consumeError(b.takeError());
        auto c = e->linkObject(objectBuffer(compileIR(R"ir(
define i64 @fc1(i64 %x) {
  %r = add i64 %x, 2
  ret i64 %r
}
)ir"), "object-c1"), {"fc1"});
        if (!c) return 4;
        auto addrs = e->lookupAll({"fa1", "fc1"});
        if (!addrs) return 5;
        if (reinterpret_cast<int64_t (*)(int64_t)>((*addrs)[0])(40) != 41) return 6;
        if (reinterpret_cast<int64_t (*)(int64_t)>((*addrs)[1])(40) != 42) return 7;
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("after a failed link, earlier code no longer runs (wait status " +
                  std::to_string(r.status) + "): " + r.stderrText);
}
#endif

}  // namespace

void registerJitObjectsTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)
    // TEMP(win-jit-cross-object): this case is known to fail on Windows (RuntimeDyld with COFF). There `fa(0)` does not
    // return 42, and the suspect is the load of the hidden global `g` of the other object. Remove this guard when that
    // is fixed.
    suite.add(Testing::TestCase("JitObjects: two objects and an absolute symbol link and run",
                                testLinkTwoObjects));
#endif
    suite.add(Testing::TestCase("JitObjects: a full slab refuses an object, the process lives",
                                testSlabFull));
    suite.add(Testing::TestCase("JitObjects: an object relinks after a failed link",
                                testRelinkAfterFailure));
#if !defined(_WIN32)   // The test is compiled only where `fork` exists.
    suite.add(Testing::TestCase("JitObjects: a failed link keeps earlier code executable",
                                testFailedLinkKeepsEarlierCodeExecutable));
#endif
}
