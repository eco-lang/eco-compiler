// Two of the kernel's rules can be broken without the output of an Elm program showing it, so these tests call the
// kernel directly. One is that when the regex engine gives up part-way, `replaceAtMost` returns its subject, and
// `splitAtMost` a list holding only its subject, by the subject's current heap word. A collection may have moved the
// subject since the call began, and the word it was passed as may then name memory that has been reused. The other is
// that a pattern that has compiled once is not compiled again for the same options: its compiled engine is reused.
// Compiled engines are never freed, so a kernel that compiled anew each time would leak one per call.
//
// The failure cases use the pattern `,|(a+)+b` on a subject of many `x,` followed by 30 `a`. Each comma matches, and
// gives the kernel something to do for which a collection can run. On the run of `a`, which no `b` follows,
// `(a+)+b` backtracks until the regex engine, SRELL, gives up and throws, and the kernel takes its failure path. These
// cases use the legacy semi-space nursery, where a minor collection moves every live object in the nursery, and they
// hold the subject in a root. After the call the root has the subject's current word, to compare with the one returned.
//
// The tests establish that:
//
// - `replaceAtMost`, when the engine gives up after 50 calls of the replacer, the first of which ran a collection,
//   returns the subject's current word.
// - `replaceAtMost` lets a `std::runtime_error` thrown by the replacer reach the caller.
// - `splitAtMost`, when the engine gives up after a collection run by its own allocations, returns a one-element list
//   that holds the subject's current word.
// - Compiling a pattern twice with the same options gives one id, and another pattern or `caseInsensitive` gives
//   another id. Two calls of `never` give one id.
//
// Among what is not tested: the results of ordinary matching, `contains`, `findAtMost`, limits on the number of
// matches, the `multiline` option, and patterns that do not compile.

#include "RegexKernelTest.hpp"

#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/StringOps.hpp"

#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;
namespace Export = Elm::Kernel::Export;

namespace {

/// Returns a new options record for `compileRegex`, `{ caseInsensitive : Bool, multiline : Bool }`, with its fields in
/// that order. A GC point.
HPointer regexOptions(bool caseInsensitive, bool multiline) {
    std::vector<Unboxable> fields(2);
    fields[0].p = Export::decode(Export::encodeBoxedBool(caseInsensitive));
    fields[1].p = Export::decode(Export::encodeBoxedBool(multiline));
    return alloc::record(fields, /*unboxed_mask=*/0);
}

/// Returns the word of the Regex in `maybe`, which must be a result of `fromStringWith`, or 0 if it is Nothing.
///
/// A `Custom` is taken for a `Just` without a look at its constructor. Any other object gives 0.
uint64_t unwrapJustRegex(HPtr maybe) {
    void* p = Export::toPtr(maybe.toBits());
    if (!p) return 0;
    Custom* just = static_cast<Custom*>(p);
    if (just->header.tag != Tag_Custom) return 0;
    return Export::encode(just->values[0].p);
}

/// Compiles `pattern`, given in UTF-8, with the given options, and returns the word of the new Regex, or 0 if the
/// pattern does not compile. A GC point. The word is not rooted, so it is good only until the next one.
uint64_t compileRegex(const std::string& pattern, bool caseInsensitive = false, bool multiline = false) {
    HPointer opts = regexOptions(caseInsensitive, multiline);
    StackRootGuard optsRoot(&opts);
    HPointer pat = alloc::allocStringFromUTF8(pattern);
    HPtr optsW = HPtr::fromBits(Export::encode(opts));
    HPtr patW = HPtr::fromBits(Export::encode(pat));
    return unwrapJustRegex(Elm_Kernel_Regex_fromStringWith(optsW, patW));
}

/// Returns the id by which the Regex `regexEnc` names its compiled pattern in the kernel's table, or -1 if the word has
/// no object behind it or the object's constructor tag is not that of a Regex. An object must be a `Custom`, which is
/// not checked.
int64_t regexId(uint64_t regexEnc) {
    void* p = Export::toPtr(regexEnc);
    if (!p) return -1;
    Custom* c = static_cast<Custom*>(p);
    if (c->ctor != 0xFF00) return -1;
    return c->values[0].i;
}

/// Returns the text of the Elm String `enc` in UTF-8. The Empty constant, and any other embedded constant, gives "".
/// Does not allocate on the Elm heap.
std::string elmText(uint64_t enc) {
    HPointer hp = Export::decode(enc);
    if (alloc::isEmptyString(hp)) return "";
    void* p = Export::toPtr(enc);
    if (!p) return "";
    return StringOps::toStdString(p);
}

/// Returns `w` in hexadecimal with a `0x` prefix, for failure messages.
std::string hex(uint64_t w) {
    std::ostringstream o;
    o << "0x" << std::hex << w;
    return o.str();
}

/// How many times a replacer has been called since the running test set this to 0.
int g_replacerCalls = 0;

/// Returns the String "R" for any match, after running a minor collection if `g_replacerCalls` was 0. It is the
/// evaluator of a closure that takes one `Regex.Match`, which it does not read.
void* replacerGcOnce(void* args[]) {
    (void)args;
    ++g_replacerCalls;
    if (g_replacerCalls == 1) {
        Allocator::instance().minorGC();
    }
    HPointer r = alloc::allocStringFromUTF8("R");
    return reinterpret_cast<void*>(Export::encode(r));
}

/// Throws `std::runtime_error` on every call, after counting it. It is the evaluator of a closure that takes one
/// `Regex.Match`.
void* replacerThrows(void* args[]) {
    (void)args;
    ++g_replacerCalls;
    throw std::runtime_error("replacer throws");
}

/// Checks that `replaceAtMost` returns the subject's current word when the engine gives up after a collection has moved
/// the subject.
///
/// It first checks what the comparison depends on: that the replacer was called 50 times, that the subject moved with
/// its text unchanged, and that the result is the subject and not a text with replacements.
void testReplaceCatchUnrooted() {
    initLegacyAllocator();
    g_replacerCalls = 0;

    uint64_t reEnc = compileRegex(",|(a+)+b");
    TEST_ASSERT(reEnc != 0);
    HPointer reHP = Export::decode(reEnc);
    StackRootGuard reRoot(&reHP);

    std::string subject;
    for (int i = 0; i < 50; ++i) subject += "x,";
    subject += std::string(30, 'a');

    HPointer sRoot = alloc::allocStringFromUTF8(subject);
    StackRootGuard sGuard(&sRoot);
    HPtr cl = eco_alloc_closure_fn(reinterpret_cast<void*>(&replacerGcOnce), 1, /*K=*/PK_Boxed);
    HPointer clHP = Export::decode(cl.toBits());
    StackRootGuard clGuard(&clHP);

    // Nothing allocates between here and the call, so the words taken from the roots are current when it begins.
    const uint64_t sBefore = Export::encode(sRoot);
    HPtr ret = Elm_Kernel_Regex_replaceAtMost(-1, HPtr::fromBits(Export::encode(reHP)),
                                              HPtr::fromBits(Export::encode(clHP)),
                                              HPtr::fromBits(sBefore));
    const uint64_t sAfter = Export::encode(sRoot);

    if (g_replacerCalls != 50) TEST_FAIL("replacer called " + std::to_string(g_replacerCalls) + " times, want 50");
    if (sAfter == sBefore) TEST_FAIL("the minor GC did not move the subject string; check is vacuous");
    TEST_ASSERT(elmText(sAfter) == subject);
    // The subject's old word is let through here, because reading a stale word may give any text. The comparison at the
    // end reports it.
    if (elmText(ret.toBits()) != subject && ret.toBits() != sBefore)
        TEST_FAIL("replaceAtMost did not take its error path (srell did not throw): got \"" +
                  elmText(ret.toBits()).substr(0, 20) + "...\"");

    if (ret.toBits() != sAfter)
        TEST_FAIL("replaceAtMost error path returned " + hex(ret.toBits()) + " (pre-GC word " + hex(sBefore) +
                  "), not the forwarded subject " + hex(sAfter));
}

/// Checks that an exception thrown by the replacer leaves `replaceAtMost`, which catches only the regex engine's own
/// errors, and that the replacer was called once, for the subject's only match.
void testReplacerExceptionPropagates() {
    initAllocator();
    g_replacerCalls = 0;

    uint64_t reEnc = compileRegex(",");
    TEST_ASSERT(reEnc != 0);
    HPointer reHP = Export::decode(reEnc);
    StackRootGuard reRoot(&reHP);
    HPointer sRoot = alloc::allocStringFromUTF8("a,b");
    StackRootGuard sGuard(&sRoot);
    HPtr cl = eco_alloc_closure_fn(reinterpret_cast<void*>(&replacerThrows), 1, /*K=*/PK_Boxed);
    HPointer clHP = Export::decode(cl.toBits());
    StackRootGuard clGuard(&clHP);

    bool propagated = false;
    try {
        (void)Elm_Kernel_Regex_replaceAtMost(-1, HPtr::fromBits(Export::encode(reHP)),
                                             HPtr::fromBits(Export::encode(clHP)),
                                             HPtr::fromBits(Export::encode(sRoot)));
    } catch (const std::runtime_error&) {
        propagated = true;
    }
    if (g_replacerCalls != 1) TEST_FAIL("replacer called " + std::to_string(g_replacerCalls) + " times, want 1");
    if (!propagated) TEST_FAIL("replaceAtMost swallowed the replacer's exception");
}

/// Checks that `splitAtMost` returns a list of one element, the subject's current word, when the engine gives up after
/// a collection has moved the subject.
///
/// It first checks what the comparison depends on: that the list has one element, so that the split did not succeed,
/// and that the subject moved with its text unchanged.
void testSplitCatchUnrooted() {
    // With so small a nursery, the Strings that the kernel makes for the parts are enough to run a collection.
    HeapConfig cfg;
    cfg.nursery_block_count = 2;  // The fewest allowed: one block for each semi-space.
    initLegacyAllocator(cfg);

    uint64_t reEnc = compileRegex(",|(a+)+b");
    TEST_ASSERT(reEnc != 0);
    HPointer reHP = Export::decode(reEnc);
    StackRootGuard reRoot(&reHP);

    // Each `x` becomes a String of 16 bytes, so the parts take 640,000 bytes, more than the 512 KiB of one block.
    std::string subject;
    for (int i = 0; i < 40000; ++i) subject += "x,";
    subject += std::string(30, 'a');

    HPointer sRoot = alloc::allocStringFromUTF8(subject);
    StackRootGuard sGuard(&sRoot);

    const uint64_t sBefore = Export::encode(sRoot);
    HPtr ret = Elm_Kernel_Regex_splitAtMost(-1, HPtr::fromBits(Export::encode(reHP)), HPtr::fromBits(sBefore));
    const uint64_t sAfter = Export::encode(sRoot);

    void* lp = Export::toPtr(ret.toBits());
    if (!lp) TEST_FAIL("splitAtMost returned a non-pointer " + hex(ret.toBits()));
    Cons* cell = static_cast<Cons*>(lp);
    if (cell->header.tag != Tag_Cons) TEST_FAIL("splitAtMost result is not a cons cell");
    const uint64_t tailEnc = Export::encode(cell->tail);
    const bool singleton = Export::toPtr(tailEnc) == nullptr;
    if (!singleton) TEST_FAIL("splitAtMost did not take its catch path (more than one part): srell did not throw");
    if (sAfter == sBefore) TEST_FAIL("no GC moved the subject string inside splitAtMost; check is vacuous");
    TEST_ASSERT(elmText(sAfter) == subject);

    const uint64_t head = Export::encode(cell->head.p);
    if (head != sAfter)
        TEST_FAIL("splitAtMost error path's element is " + hex(head) + " (pre-GC word " + hex(sBefore) +
                  "), not the forwarded subject " + hex(sAfter));
}

/// Checks that compiling a pattern again with the same options gives the same id, that a different pattern or
/// `caseInsensitive` gives a different one, and that `never` gives the same id twice.
void testRegexNotInterned() {
    initAllocator();

    const int64_t a1 = regexId(compileRegex("ab+"));
    const int64_t a2 = regexId(compileRegex("ab+"));
    const int64_t ci = regexId(compileRegex("ab+", /*caseInsensitive=*/true));
    const int64_t other = regexId(compileRegex("cd+"));
    const int64_t n1 = regexId(Elm_Kernel_Regex_never().toBits());
    const int64_t n2 = regexId(Elm_Kernel_Regex_never().toBits());

    TEST_ASSERT(a1 > 0 && a2 > 0 && ci > 0 && other > 0 && n1 > 0 && n2 > 0);
    TEST_ASSERT(ci != a1);
    TEST_ASSERT(other != a1);
    TEST_ASSERT(other != ci);

    if (a1 != a2 || n1 != n2)
        TEST_FAIL("same pattern+flags compiled twice gave ids " + std::to_string(a1) + " and " +
                  std::to_string(a2) + "; never twice gave " + std::to_string(n1) + " and " +
                  std::to_string(n2) + " (one new leaked engine per call)");
}

}  // namespace

void registerRegexKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("regex-kernel/replace-at-most-error-path-returns-rooted-subject", testReplaceCatchUnrooted));
    suite.add(Testing::TestCase("regex-kernel/replace-at-most-propagates-replacer-exception", testReplacerExceptionPropagates));
    suite.add(Testing::TestCase("regex-kernel/split-at-most-error-path-returns-rooted-subject", testSplitCatchUnrooted));
    suite.add(Testing::TestCase("regex-kernel/equal-pattern-and-flags-intern-to-one-id", testRegexNotInterned));
}
