// Tests that closing a file does not leak its fd when the close cannot be handed to the worker pool.
//
// A program names an open file by a handle, and `fsPoolSubmit` keeps a table that maps each handle to its fd. To close
// a file, it marks the handle as closing, parks the closure that resumes the Task, and submits the close to
// `SysWorkPool`. If the parking or the submit throws, as on running out of memory, no worker will close the fd. The
// handle must then still be in the table and accept another close. If it does not, the program has no way left to
// close the fd, and the fd stays open unnoticed.
//
// The one test runs a scenario in a child process, because the scenario parks and resumes Tasks through the Scheduler
// and the pool, which must not affect the tests that run in the parent. The child opens /dev/null, arms
// `SysWorkPool::failNextSubmitForTest`, and closes the handle, so that the submit throws `std::bad_alloc`. It then
// closes the handle again. It looks at the fd itself with `fcntl`, before and after the second close.
//
// What the test establishes:
//
//   * The first close fails with a message that contains "out of memory".
//   * If the fd is still open after that failure, the second close succeeds and the fd is then closed.
//
// The parent decides by the "FS-03 verdict:" line that the child prints. `FS-03` is only a label in the messages.
//
// Among what is not tested: a failure while the closure is being parked, the code of the first close's error, and the
// same failure in an operation other than a close. If the failed close had closed the fd, the test would pass whatever
// the second close did. The scenario needs the hooks of `ECO_TEST_HOOKS`, and the test fails in a build without them.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/FileSystem/FileSystem.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace Eco::System;
using namespace Eco::System::Fs;

namespace {

/// How each Task given to `recordResume12` ended, in order, since `runFs` last cleared it: "ok:<n>" or
/// "err:<code>:<message>".
std::vector<std::string> g_resumed12;

/// Evaluates the resume closure of `runFs`: adds to `g_resumed12` how the Task in `args[0]` ended, and returns `()`.
///
/// The Task must have succeeded, or failed with an FErr, `( code, message )`. The number recorded for a success is the
/// value's bits read as an Int. It is the handle for an `open`, and means nothing for a `close`, which succeeds with
/// `()`.
void* recordResume12(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    if (t->ctor == Elm::alloc::Task_Succeed) {
        g_resumed12.push_back("ok:" + std::to_string(t->value.i));
    } else {
        Tuple2* tup = asTuple2(t->value.p);
        g_resumed12.push_back("err:" + toStdString(tup->a.p) + ":" + toStdString(tup->b.p));
    }
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Submits `op` with the payload `captured`, and drains the pool until the Task has been resumed or 5 s have passed.
/// Returns how the Task ended, in the form `g_resumed12` describes, or "timeout".
std::string runFs(FsOp op, FsKind kind, HPointer captured) {
    g_resumed12.clear();
    HPointer resume = alloc::listNil();
    Elm::StackRootGuard g({&captured, &resume});
    resume = alloc::allocClosureK(&recordResume12, 1, PK_Boxed);
    fsPoolSubmit(op, kind, captured, resume);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (g_resumed12.empty() && std::chrono::steady_clock::now() < deadline) {
        poolDrain();
        if (g_resumed12.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return g_resumed12.empty() ? std::string("timeout") : g_resumed12.back();
}

/// Builds the payload with which `opOpen` opens `path` with `flags`, one of the flag strings `opOpen` accepts. Both
/// are UTF-8 and must not be null. Allocates on the Elm heap, and the caller must root the result across a later
/// allocation.
HPointer openArgs(const char* path, const char* flags) {
    HPointer p = alloc::allocStringFromUTF8(path);
    HPointer f = alloc::listNil();
    Elm::StackRootGuard g({&p, &f});
    f = alloc::allocStringFromUTF8(flags);
    return packFsArgs(enc(p), enc(f));
}

/// Runs the scenario that the file comment describes, printing what each step gave.
///
/// Returns 0 when it reached its verdict, whichever that is, after printing it as "FS-03 verdict: leaked" or
/// "FS-03 verdict: ok". Returns 2, with no verdict, when it could not make the close fail as intended: the build has no
/// test hooks, the open did not succeed, the handle has no fd, or the first close did not report "out of memory".
int scenarioCloseSubmitFails() {
    initCoreRuntime();
#if !ECO_TEST_HOOKS
    std::printf("FS-03 precondition: built without ECO_TEST_HOOKS\n");
    return 2;
#else
    std::string opened = runFs(&opOpen, FsKind::Open, openArgs("/dev/null", "r"));
    std::printf("FS-03 open: %s\n", opened.c_str());
    if (opened.rfind("ok:", 0) != 0) return 2;
    const int64_t handle = std::stoll(opened.substr(3));
    const int fd = fdOfHandleForTest(handle);
    std::printf("FS-03 handle %lld has fd %d\n", static_cast<long long>(handle), fd);
    if (fd < 0) return 2;

    SysWorkPool::failNextSubmitForTest();
    std::string closed = runFs(&opClose, FsKind::Close, packFsArgs(0, 0, handle));
    std::printf("FS-03 close with failing submit: %s\n", closed.c_str());
    if (closed.find("out of memory") == std::string::npos) {
        std::printf("FS-03 precondition: the injected submit failure did not reach the close\n");
        return 2;
    }

    errno = 0;
    const bool stillOpen = ::fcntl(fd, F_GETFD) != -1;
    std::string retried = runFs(&opClose, FsKind::Close, packFsArgs(0, 0, handle));
    errno = 0;
    const bool openAfterRetry = ::fcntl(fd, F_GETFD) != -1;
    std::printf("FS-03 fd still open: %d, retried close: %s, open after it: %d\n", stillOpen ? 1 : 0,
                retried.c_str(), openAfterRetry ? 1 : 0);
    const bool tracked = retried.rfind("ok:", 0) == 0 && !openAfterRetry;
    // An fd that the failed close had already closed is not a leak, whatever the second close reported.
    const bool leaked = stillOpen && !tracked;
    if (leaked) ::close(fd);
    std::printf("FS-03 verdict: %s\n", leaked ? "leaked" : "ok");
    return 0;
#endif
}

/// Runs the scenario in a child process, limited to 20 s, and checks that it exited with 0 after printing a verdict,
/// and that the verdict is not "leaked".
void testCloseSubmitFails() {
    std::printf("filesystem/close-whose-submit-throws-keeps-the-fd-tracked\n");
    auto r = ChildScenario::runChildScenario("filesystem/close-submit-fails", {}, 20000);
    const bool ran = r.ok() && r.out.find("FS-03 verdict: ") != std::string::npos;
    CHECK_MSG(ran, ("FS-03 scenario did not reach its verdict: " + r.describe() + "; stdout: " + r.out +
                    "; stderr: " + r.err).c_str());
    if (!ran) return;
    const bool defect = r.out.find("FS-03 verdict: leaked") != std::string::npos;
    CHECK_MSG(!defect, "FS-03 child stdout: " + r.out);
}

}  // namespace

void runFileSystemTests() {
    testCloseSubmitFails();
}

void registerFileSystemScenarios() {
    ChildScenario::add("filesystem/close-submit-fails", scenarioCloseSubmitFails);
}
