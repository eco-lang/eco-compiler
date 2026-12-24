// `Debug.todo` prints a message and ends the process. While output is captured, text written to the thread's print
// destination, as the C++ `Debug.log` kernel writes it, goes to an in-memory stream, and the process may exit without
// publishing that stream. A message written there would be lost, and the program would die with status 1 and no
// explanation. This test guards against that.
//
// The fixture is a forked child process with a fresh heap and a capture stream installed. The child calls the kernel
// function behind `Debug.todo` with the string "boom", and the parent reads the child's exit status and stderr.
//
// What the test establishes:
// - The child exits with status 1, rather than returning from the call or dying from a signal.
// - The child's stderr contains "Debug.todo: boom".
//
// On Windows the test is registered but checks nothing, and passes.
//
// Among what is not tested: that the capture stream stays empty, `Debug.todo` without capture, the variants of
// `Elm_Kernel_Debug_todo` that have a raw Int, Float or Char result, `Debug.log` and `Debug.toString`.

#include "DebugKernelTest.hpp"

#include "../ForkedChild.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../elm-kernel/src/KernelExports.h"

#include <sstream>
#include <string>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace Elm;

namespace {

/// Checks that `Debug.todo`, called while output is captured, exits with status 1 and writes its message to stderr. On
/// Windows it checks nothing.
void testDebugTodoMessageUnderCapture() {
#if !defined(_WIN32)
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        ::alarm(30);   // ends the child with a signal if it hangs, in `exit` for example
        initAllocator();
        // Never freed: the stream must stay valid for as long as it is this thread's print destination.
        eco_set_output_stream(new std::ostringstream);
        std::u16string msg = u"boom";
        HPointer s = alloc::allocString(reinterpret_cast<const u16*>(msg.data()), msg.size());
        Elm_Kernel_Debug_todo(HPtr::fromHPointer(s));
        return 42;   // unreachable, because the kernel is `[[noreturn]]`; gives the lambda its `int` result
    });
    if (!WIFEXITED(r.status)) {
        TEST_FAIL("DEBUG-01: child did not exit normally (status " + std::to_string(r.status) +
                  "), stderr: " + r.stderrText);
    }
    const int code = WEXITSTATUS(r.status);
    if (code == 42) TEST_FAIL("DEBUG-01: Debug.todo returned instead of exiting");
    TEST_ASSERT(code == 1);
    if (r.stderrText.find("Debug.todo: boom") == std::string::npos) {
        TEST_FAIL("DEBUG-01: exit " + std::to_string(code) + ", stderr \"" + r.stderrText +
                  "\" (the message stayed in the never-flushed capture stream)");
    }
#endif
}

}  // namespace

void registerDebugKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("debug-kernel/todo-message-reaches-stderr-under-output-capture",
                                testDebugTodoMessageUnderCapture));
}
