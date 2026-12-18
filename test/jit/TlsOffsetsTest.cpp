// TlsOffsets (T1, plans/eco-run-jit-12-tls-fast-paths.md, CGEN_104): the host's thread-pointer
// offsets of eco_tl_bump_state and eco_tl_root_sp, their check on a plain thread and on a 64 MiB
// stack thread (how the program thread is made), and the decision's rules 1 and 2.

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

#if defined(__x86_64__) && defined(__GLIBC__)
constexpr bool kInlineHost = true;
#else
constexpr bool kInlineHost = false;
#endif

// On the calling thread (which has no heap): the offsets check, and a value written to each word
// reads back through %fs:offset. Returns an empty string or what failed.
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

void testHostOffsets() {
    auto o = eco::jit::hostTlsOffsets();
    if (!kInlineHost) {
        if (o) return;   // a host with a form but no glibc: nothing more to say here
        if (!eco::jit::checkHostTlsOffsets({})) TEST_FAIL("checkHostTlsOffsets succeeded with no form");
        return;
    }
    if (!o) TEST_FAIL("hostTlsOffsets() is empty on Linux x86-64 glibc");
#if defined(__x86_64__) && defined(__ELF__)
    // Main thread: read only.
    const uintptr_t tp = TlsTestSupport::threadPointer();
    TEST_ASSERT(static_cast<int64_t>(reinterpret_cast<uintptr_t>(&eco_tl_bump_state) - tp) == o->bumpState);
    TEST_ASSERT(static_cast<int64_t>(reinterpret_cast<uintptr_t>(&Elm::eco_tl_root_sp) - tp) == o->rootSp);
    TEST_ASSERT(o->bumpState < 0 && o->rootSp < 0);   // variant II: below the thread pointer
#endif
}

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
struct BigStackArgs {
    eco::jit::HostTlsOffsets offsets;
    std::string failure = "not run";
};

void *bigStackBody(void *p) {
    auto *a = static_cast<BigStackArgs *>(p);
    a->failure = checkOnThisThread(a->offsets);
    return nullptr;
}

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
void testBigStackThread() {}   // kInlineHost is false on Windows, and there is no pthread_attr_setstacksize
#endif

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
    // A reason is optional.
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

// The 12 review's T3: offsets that are wrong for a thread fail the check on that thread.
void testWrongOffsetsFail() {
    auto host = eco::jit::hostTlsOffsets();
    if (!host) return;   // no form here: hostOffsets covers it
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

// The 12 review's T6: lowering and linking must agree on inline TLS (loadProgram's refusal).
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
