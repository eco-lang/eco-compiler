// Many kernels of elm/browser and elm/file need a browser, and a native program has none. A kernel that fails for that
// reason must do so in a way the program or its user can understand. One that aborted would leave a bare crash, and one
// that returned the word 0, which is not an Elm value, would leave the fault to appear somewhere else. These tests call
// a few of the kernels directly, as C++ functions.
//
// The kernels tested fail in one of two ways. The `Browser.Dom` ones return a Task that fails with the error
// `NotFound id`, where the id is the one asked for. The others print "<Elm function> is not supported natively" and end
// the process with status 1. A test of the second kind calls the kernel in a forked child and examines its exit
// status and output.
//
// What the tests establish:
//
// - The kernels behind `Browser.Navigation.load` and `File.Select.file` each end the process with status 1 after
//   printing the message with that name. These two tests are not registered on Windows.
// - `getElement`, `getViewportOf`, `setViewportOf`, and `call` given "focus" each return a Task that fails,
//   with an error that has the shape of `NotFound id` and holds the id passed in.
//
// Among what is not tested: every other kernel of the two packages, `call` given "blur", running the Tasks in the
// scheduler, and whether the shape expected of `NotFound` agrees with its declaration in Elm.

#include "BrowserKernelTest.hpp"

#include "../ForkedChild.hpp"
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

/// Returns the text of the Elm String whose word is `enc`, as UTF-8. The empty String, any other embedded constant and
/// the word 0 all give an empty result.
std::string elmText(uint64_t enc) {
    HPointer hp = Export::decode(enc);
    if (alloc::isEmptyString(hp)) return "";
    void* p = Export::toPtr(enc);
    if (!p) return "";
    return StringOps::toStdString(p);
}

/// Returns `w` in hexadecimal, with a leading `0x`.
std::string hex(uint64_t w) {
    std::ostringstream o;
    o << "0x" << std::hex << w;
    return o.str();
}

// ---------------------------------------------------------------------------
// Kernels that end the process
// ---------------------------------------------------------------------------

#if !defined(_WIN32)
/// Runs `call` in a forked child, and fails the test unless the child exits with status 1 and its output contains
/// "<elmName> is not supported natively".
///
/// The output is what the child writes to stdout and stderr together. If `call` returns, the child prints the word it
/// returned and exits with status 0, so the test fails. The failure message quotes at most 300 bytes of the output.
void checkStubExitsClearly(const char* elmName, HPtr (*call)()) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([call]() -> int {
        dup2(2, 1);
        HPtr w = call();
        std::fprintf(stderr, "stub returned word 0x%llx\n", static_cast<unsigned long long>(w.toBits()));
        return 0;
    });
    const std::string want = std::string(elmName) + " is not supported natively";
    const bool exited1 = WIFEXITED(r.status) && WEXITSTATUS(r.status) == 1;
    const bool message = r.stderrText.find(want) != std::string::npos;
    std::string how = WIFSIGNALED(r.status) ? "child killed by signal " + std::to_string(WTERMSIG(r.status))
                                            : "child exited " + std::to_string(WEXITSTATUS(r.status));
    std::string out = r.stderrText;
    if (out.size() > 300) out.resize(300);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    if (!(exited1 && message)) {
        TEST_FAIL("BROWSER-01: " + how + ", want exit 1 with \"" + want + "\"; output: " + out);
    }
}

/// Calls the kernel of `Browser.Navigation.load` with the empty String as the URL.
HPtr callBrowserLoad() { return Elm_Kernel_Browser_load(HPtr::fromBits(Export::encode(alloc::emptyString()))); }
/// Calls the kernel of `File.Select.file` with an empty list of MIME types.
HPtr callFileUploadOne() { return Elm_Kernel_File_uploadOne(HPtr::fromBits(Export::encode(alloc::listNil()))); }

/// Checks that the kernel of `Browser.Navigation.load` ends the process with status 1 and the message naming it.
void testBrowserLoadUnsupported() { checkStubExitsClearly("Browser.Navigation.load", callBrowserLoad); }
/// Checks that the kernel of `File.Select.file` ends the process with status 1 and the message naming it.
void testFileSelectUnsupported() { checkStubExitsClearly("File.Select.file", callFileUploadOne); }
#endif

// ---------------------------------------------------------------------------
// Kernels that return a failed Task
// ---------------------------------------------------------------------------

/// Fails the test unless `task` is a Task that fails with `NotFound id`.
///
/// `NotFound` is recognised by its shape, a `Custom` of constructor 0 with one boxed field, and the text of that field
/// must equal `id`. `what` names the kernel in some of the failure messages. `task` is not rooted, so nothing here may
/// allocate on the Elm heap.
void checkFailsNotFound(const char* what, HPtr task, const std::string& id) {
    HPointer hp = Export::decode(task.toBits());
    if (hp.ptr_ind != 0 || Export::toPtr(task.toBits()) == nullptr) {
        TEST_FAIL(std::string("BROWSER-01: ") + what + " returned a constant word " + hex(task.toBits()));
    }
    auto* t = static_cast<Task*>(Allocator::instance().resolve(hp));
    TEST_ASSERT(t->header.tag == Tag_Task);
    if (t->ctor != alloc::Task_Fail) {
        TEST_FAIL(std::string("BROWSER-01: ") + what + " returned a Task with ctor " + std::to_string(t->ctor) +
                  ", want Task_Fail");
    }
    auto* err = static_cast<Custom*>(Allocator::instance().resolve(t->value.p));
    TEST_ASSERT(err->header.tag == Tag_Custom && err->ctor == 0 && err->header.size == 1);
    TEST_ASSERT((err->unboxed & 3u) == 0);
    TEST_ASSERT(elmText(Export::encode(err->values[0].p)) == id);
}

/// Checks that `getElement`, `getViewportOf`, `setViewportOf`, and `call` with "focus" each return a Task that fails
/// with `NotFound` and the id given to that call.
///
/// The words passed to the kernels are not rooted. The test relies on its few allocations not filling the nursery that
/// `initAllocator` has just reset.
void testBrowserDomFailsNotFound() {
    initAllocator();
    auto str = [](const char* t) { return HPtr::fromBits(Export::encode(alloc::allocStringFromUTF8(t))); };
    checkFailsNotFound("getElement", Elm_Kernel_Browser_getElement(str("el")), "el");
    checkFailsNotFound("getViewportOf", Elm_Kernel_Browser_getViewportOf(str("vp")), "vp");
    checkFailsNotFound("setViewportOf", Elm_Kernel_Browser_setViewportOf(str("sv"), 1.0, 2.0), "sv");
    checkFailsNotFound("call (focus)", Elm_Kernel_Browser_call(str("focus"), str("fc")), "fc");
}

}  // namespace

void registerBrowserKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("browser-kernel/navigation-load-exits-1-natively", testBrowserLoadUnsupported));
    suite.add(Testing::TestCase("browser-kernel/file-select-file-exits-1-natively", testFileSelectUnsupported));
#endif
    suite.add(Testing::TestCase("browser-kernel/dom-tasks-that-can-fail-fail-with-not-found", testBrowserDomFailsNotFound));
}
