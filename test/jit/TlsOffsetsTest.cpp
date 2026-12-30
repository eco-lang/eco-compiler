// JIT code may reach two thread-local words of the runtime, `eco_tl_bump_state` and `eco_tl_root_sp`, by adding a
// fixed offset to the thread pointer (inline TLS, which `EcoJitTls.h` describes). The offsets are read on one thread
// and may be used on another. Where they do not hold, the code would read and write some other memory, so
// `LazyEngine::stackMapsComplete`, which a host calls on the program's thread before the program runs, checks them
// there and ends the process if they fail. These tests check the offsets, the function that checks them, the choice
// between inline TLS and calls, and the check that the lowering and the engine made the same choice.
//
// The offsets are those of the test program itself, from `hostTlsOffsets`. The two words are written only on a new
// thread that has no heap, and are restored before it ends.
//
// What the tests establish:
//
// - `hostOffsets`: on x86-64 with glibc there are offsets, they lead to the two words on the thread that runs the test,
//   and they are negative. In a build that does not support inline TLS, `checkHostTlsOffsets` returns an error.
// - `plainThread` and `bigStackThread`: on x86-64 with glibc, the offsets pass `checkHostTlsOffsets` on a `std::thread`
//   and on a thread made with a 64 MiB stack, the size asked for a program's own thread. On each, a value written to a
//   word by name is read back through its offset.
// - `decision`: `decideHostTlsWith` gives no offsets for RuntimeDyld. On Linux it gives none for JITLink with
//   `ECO_JIT_TLS` "0". On x86-64 with glibc it gives the host's offsets for "1", an empty value and no value.
// - `wrongOffsetsFail`: `checkHostTlsOffsets` returns an error on a new thread if the offset of `eco_tl_bump_state` is
//   8 too large.
// - `agreement`: `checkInlineTlsAgreement` returns an error when only one side uses inline TLS, and none when
//   both or neither do.
//
// Some of the tests pass without checking anything. `plainThread` and `bigStackThread` do so on any host but x86-64
// with glibc, `wrongOffsetsFail` where there are no offsets, and `hostOffsets` in a static musl build that has them.
//
// Among what is not tested: a wrong offset of `eco_tl_root_sp` alone, the choice when the host's own offsets fail their
// check, `decideHostTls` with the real environment variable, whether the 64 MiB stack size was accepted, and JIT code
// that uses the offsets.

#include "JitTests.hpp"
#include "TlsTestSupport.hpp"

#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoJitTls.h"

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include <cstdint>
#include <string>
#include <thread>

using TlsTestSupport::TlsWordGuard;

namespace {

/// Whether these tests require the host to have the offsets. It is false in a static musl build, even one configured
/// with `ECO_JIT_TLS_MUSL`, where `hostTlsOffsets` does return them.
#if defined(__x86_64__) && defined(__GLIBC__)
constexpr bool kInlineHost = true;
#else
constexpr bool kInlineHost = false;
#endif

/// Checks `o` on the calling thread, and returns an empty string or what failed.
///
/// `checkHostTlsOffsets` must accept `o`. On x86-64 ELF, a value written to each word by name must also be read back at
/// its offset from the thread pointer. The words are restored before the function returns, but the calling thread must
/// have no heap, because they hold false values in between.
std::string checkOnThisThread(const eco::jit::HostTlsOffsets &o) {
    if (llvm::Error err = eco::jit::checkHostTlsOffsets(o))
        return "checkHostTlsOffsets: " + llvm::toString(std::move(err));
#if defined(__x86_64__) && defined(__ELF__)
    TlsWordGuard guard;
    int x = 0, y = 0;
    eco_tl_bump_state = &x;
    Elm::eco_tl_root_sp = reinterpret_cast<Elm::StackRootRangeRec *>(&y);
    if (TlsTestSupport::readFsWord(o.bumpState) != reinterpret_cast<uint64_t>(&x))
        return "eco_tl_bump_state does not read back through %fs:offset";
    if (TlsTestSupport::readFsWord(o.rootSp) != reinterpret_cast<uint64_t>(&y))
        return "eco_tl_root_sp does not read back through %fs:offset";
#endif
    return "";
}

/// Checks the host's offsets against the addresses of the two words on the calling thread, on x86-64 with glibc. On any
/// other host it checks only that `checkHostTlsOffsets` returns an error, and only if there are no offsets.
void testHostOffsets() {
    auto o = eco::jit::hostTlsOffsets();
    if (!kInlineHost) {
        if (o) return;   // A static musl build that supports inline TLS: not checked here.
        if (!eco::jit::checkHostTlsOffsets({})) TEST_FAIL("checkHostTlsOffsets succeeded with no form");
        return;
    }
    if (!o) TEST_FAIL("hostTlsOffsets() is empty on Linux x86-64 glibc");
#if defined(__x86_64__) && defined(__ELF__)
    // This thread may have a heap, so the words are located but not written.
    const uintptr_t tp = TlsTestSupport::threadPointer();
    TEST_ASSERT(static_cast<int64_t>(reinterpret_cast<uintptr_t>(&eco_tl_bump_state) - tp) == o->bumpState);
    TEST_ASSERT(static_cast<int64_t>(reinterpret_cast<uintptr_t>(&Elm::eco_tl_root_sp) - tp) == o->rootSp);
    TEST_ASSERT(o->bumpState < 0 && o->rootSp < 0);   // x86-64 ELF puts this storage below the thread pointer.
#endif
}

/// Checks the host's offsets on a `std::thread`. Does nothing if `kInlineHost` is false.
void testPlainThread() {
    if (!kInlineHost) return;
    auto o = eco::jit::hostTlsOffsets();
    if (!o) TEST_FAIL("hostTlsOffsets() is empty");
    std::string failure = "not run";
    std::thread t([&] { failure = checkOnThisThread(*o); });
    t.join();
    if (!failure.empty()) TEST_FAIL("std::thread: " + failure);
}

#if !defined(_WIN32)
/// What `testBigStackThread` shares with its thread: the offsets to check, and the result, which may be read once the
/// thread has been joined.
struct BigStackArgs {
    eco::jit::HostTlsOffsets offsets;
    std::string failure = "not run";   ///< Empty if the check passed.
};

/// Runs `checkOnThisThread` as the body of a pthread. `p` must point to a `BigStackArgs` that outlives the thread, and
/// its `failure` receives the result. Always returns null.
void *bigStackBody(void *p) {
    auto *a = static_cast<BigStackArgs *>(p);
    a->failure = checkOnThisThread(a->offsets);
    return nullptr;
}

/// Checks the host's offsets on a pthread that asks for a 64 MiB stack. Does nothing if `kInlineHost` is false.
void testBigStackThread() {
    if (!kInlineHost) return;
    auto o = eco::jit::hostTlsOffsets();
    if (!o) TEST_FAIL("hostTlsOffsets() is empty");
    BigStackArgs args;
    args.offsets = *o;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(64) << 20);
    pthread_t th;
    const int rc = pthread_create(&th, &attr, bigStackBody, &args);
    pthread_attr_destroy(&attr);
    if (rc != 0) TEST_FAIL("pthread_create failed");
    pthread_join(th, nullptr);
    if (!args.failure.empty()) TEST_FAIL("64 MiB stack thread: " + args.failure);
}
#else
/// Does nothing. `kInlineHost` is false on Windows, and there is no `pthread_attr_setstacksize`.
void testBigStackThread() {}
#endif

/// Checks `decideHostTlsWith` for each linker and for several values of `ECO_JIT_TLS`, which are passed as arguments,
/// and the reason it gives for having no offsets. The JITLink cases run only on Linux, and those that expect offsets
/// only if `kInlineHost` is true.
void testDecision() {
    std::string r;
    eco::EcoJITOptions rtdyld;
    rtdyld.linker = eco::jit::JITLinkerKind::RuntimeDyld;
    TEST_ASSERT(!eco::jit::decideHostTlsWith(rtdyld, nullptr, &r));
    TEST_ASSERT(r == "linker is RuntimeDyld");

#if defined(__linux__)
    eco::EcoJITOptions jitlink;
    jitlink.linker = eco::jit::JITLinkerKind::JITLink;
    r.clear();
    TEST_ASSERT(!eco::jit::decideHostTlsWith(jitlink, "0", &r));
    TEST_ASSERT(r == "ECO_JIT_TLS=0");
    // The pointer that receives the reason may be null.
    TEST_ASSERT(!eco::jit::decideHostTlsWith(jitlink, "0", nullptr));
    if (kInlineHost) {
        auto host = eco::jit::hostTlsOffsets();
        for (const char *v : {"1", static_cast<const char *>(nullptr), ""}) {
            auto d = eco::jit::decideHostTlsWith(jitlink, v, &r);
            if (!d) TEST_FAIL(std::string("decideHostTlsWith(JITLink, ") + (v ? v : "null") +
                              ") is off: " + r);
            TEST_ASSERT(d->bumpState == host->bumpState && d->rootSp == host->rootSp);
        }
    }
#endif
}

/// Checks that `checkHostTlsOffsets` returns an error on a new thread when the offset of `eco_tl_bump_state` is 8 too
/// large. The error's text is not checked. Does nothing if the host has no offsets.
void testWrongOffsetsFail() {
    auto host = eco::jit::hostTlsOffsets();
    if (!host) return;   // `testHostOffsets` covers a host without offsets.
    std::string failure = "not run";
    std::thread t([&] {
        eco::jit::HostTlsOffsets bad = *host;
        bad.bumpState += 8;
        if (llvm::Error err = eco::jit::checkHostTlsOffsets(bad)) {
            llvm::consumeError(std::move(err));
            failure.clear();
        } else {
            failure = "wrong offsets passed the check";
        }
    });
    t.join();
    if (!failure.empty()) TEST_FAIL(failure);
}

/// Checks `checkInlineTlsAgreement` for all four combinations of its two sides, and the text of the error for code
/// lowered for inline TLS and an engine without the offsets. The offsets are made up, and are never used as offsets.
void testAgreement() {
    eco::jit::HostTlsOffsets some{-16, -8};
    TEST_ASSERT(!eco::jit::checkInlineTlsAgreement(true, some));
    TEST_ASSERT(!eco::jit::checkInlineTlsAgreement(false, std::nullopt));
    llvm::Error a = eco::jit::checkInlineTlsAgreement(true, std::nullopt);
    llvm::Error b = eco::jit::checkInlineTlsAgreement(false, some);
    TEST_ASSERT(a && b);
    const std::string text = llvm::toString(std::move(a));
    llvm::consumeError(std::move(b));
    TEST_ASSERT(text == "jitInlineTls and EcoJITOptions::hostTls disagree");
}

}  // namespace

void registerTlsOffsetsTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("TlsOffsets/hostOffsets", testHostOffsets));
    suite.add(Testing::TestCase("TlsOffsets/plainThread", testPlainThread));
    suite.add(Testing::TestCase("TlsOffsets/bigStackThread", testBigStackThread));
    suite.add(Testing::TestCase("TlsOffsets/decision", testDecision));
    suite.add(Testing::TestCase("TlsOffsets/wrongOffsetsFail", testWrongOffsetsFail));
    suite.add(Testing::TestCase("TlsOffsets/agreement", testAgreement));
}
