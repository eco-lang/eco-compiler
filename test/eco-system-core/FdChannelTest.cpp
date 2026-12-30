// `FdChannel` reads and writes a file descriptor from a thread of its own, the *channel thread*. These regression tests
// guard against two faults. In the first, something else closes the fd, and the channel later closes the same number
// again, when it may name an unrelated file. In the second, the channel thread blocks inside `write`, so that
// `shutdown` cannot cancel the write. The tests form the `fd-channel` area of eco-system-core-test. The basic tests of
// `FdChannel` are in `EcoSystemCoreTest.cpp`.
//
// The fixtures are a new pipe that is never written to, and a new pseudo-terminal whose master end is not read while
// the channel is under test. The second test needs a terminal because one can poll writable with less room than the
// channel's next write needs, so waiting until the fd is ready does not keep `write` from blocking. The tests pop
// results straight from the channel-results queue, without the scheduler's event loop.
//
// What the tests establish:
// - After the fd is closed behind the channel's back, both pending reads fail with `EBADF`. The channel's own close is
//   then answered, and a file opened since under the same number is still open.
// - Linux only: a 1 MiB write to a pseudo-terminal that nobody reads is answered within 2 seconds of `shutdown`, when
//   the channel was told that the open file description is its own (`FdChannelOptions::nonBlocking`).
//
// Among what is not tested: a terminal whose description the channel does not own, where `write` can still block; and
// an fd that is open but that `poll` rejects, as macOS does for some character devices, which the channel tries to wait
// on with `select`.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/FdChannel.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

using namespace Eco::System;

namespace {

/// The clock of the tests' deadlines and measured times.
using Clock = std::chrono::steady_clock;

/// Pops results from the channel-results queue until it has `n` of channel `chanId` or about `timeoutMs` milliseconds
/// have passed, and returns those it has, oldest first. Results of other channels that it meets are discarded.
std::vector<ChannelResult> popFor(uint64_t chanId, size_t n, int timeoutMs) {
    std::vector<ChannelResult> out;
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (out.size() < n && Clock::now() < deadline) {
        ChannelResult r;
        if (tryPopChannelResult(r)) {
            if (r.channelId == chanId) out.push_back(std::move(r));
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return out;
}

/// Checks that a channel whose fd was closed by someone else fails both its reads with `EBADF`, and that closing the
/// channel then leaves open an unrelated file that has taken the fd's number.
///
/// The Close result must arrive, but its error is not checked.
void testFdChannelReusedFdNotClosed() {
    std::printf("fd-channel/does-not-close-a-reused-fd-number-after-pollnval\n");
    int p[2];
    CHECK(makeCloexecPipe(p, false) == 0);
    const int oldFd = p[0];
    auto* r = new FdChannel(oldFd);
    const uint64_t cid = r->id();
    r->requestRead(70, 10);   // the pipe stays empty, so this read stays pending
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    ::close(oldFd);           // behind the channel's back
    r->requestRead(71, 10);   // if the channel thread is still waiting, this wakes it to find the fd closed
    auto failed = popFor(cid, 2, 2000);
    CHECK_MSG(failed.size() == 2, "FD-01 precondition: both reads fail after the close, got " +
                                      std::to_string(failed.size()));
    for (auto& x : failed) CHECK_MSG(x.err == EBADF, "FD-01 read err " + std::to_string(x.err));

    // Make `oldFd` name an unrelated file. `open` takes the lowest free number, which may be `oldFd` already; closing
    // `dn` would then close the very file the test is about.
    int dn = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    CHECK(dn >= 0);
    if (dn != oldFd) {
        CHECK(::dup2(dn, oldFd) == oldFd);
        ::close(dn);
    }

    r->close(72);
    auto closed = popFor(cid, 1, 2000);
    CHECK_MSG(closed.size() == 1 && closed[0].op == ChannelResult::Op::Close,
              "FD-01 precondition: the Close result arrives");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    errno = 0;
    const bool stillOpen = ::fcntl(oldFd, F_GETFD) != -1;
    CHECK_MSG(stillOpen, std::string("FD-01: after the channel's close, fd ") + std::to_string(oldFd) +
                             " (reused for /dev/null) is closed (errno " + std::to_string(errno) + ")");
    if (stillOpen) ::close(oldFd);
    ::close(p[1]);
    delete r;
}

#if defined(__linux__)
/// Checks that `shutdown` ends a 1 MiB write to a pseudo-terminal that nobody reads: the write's result must arrive
/// within 2 seconds. What the result says is not checked.
///
/// The channel has an open file description of its own and is told so, which lets it make the description non-blocking.
/// If the result does not come in time, the test fails and drains the terminal to free the channel thread. If no result
/// comes then either, it leaks the channel and the terminal's fds.
void testFdChannelTtyWriteDoesNotStall() {
    std::printf("fd-channel/write-to-a-full-blocking-pty-shutdown-still-cancels\n");
    int master = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    CHECK(master >= 0);
    if (master < 0) return;
    CHECK(::grantpt(master) == 0 && ::unlockpt(master) == 0);
    const char* name = ::ptsname(master);
    CHECK(name != nullptr);
    if (name == nullptr) { ::close(master); return; }
    int slave = ::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    CHECK(slave >= 0);
    if (slave < 0) { ::close(master); return; }
    struct termios tio;
    if (::tcgetattr(slave, &tio) == 0) {
        ::cfmakeraw(&tio);
        ::tcsetattr(slave, TCSANOW, &tio);
    }

    // Opened again by name, not duplicated from `slave`: a duplicate would share the description of `slave`, and the
    // channel would make that non-blocking too.
    FdChannelOptions own;
    own.nonBlocking = true;
    auto* w = new FdChannel(::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC), own);
    const uint64_t cid = w->id();
    w->requestWrite(80, std::string(1 << 20, 'x'));   // nobody reads the master
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // Precondition: the write started (the master has data) and has not finished.
    struct pollfd mp{master, POLLIN, 0};
    CHECK_MSG(::poll(&mp, 1, 0) == 1 && (mp.revents & POLLIN), "FD-03 precondition: data reached the pty");
    ChannelResult early;
    bool earlyDone = false;
    while (tryPopChannelResult(early)) {
        if (early.channelId == cid) earlyDone = true;
    }
    CHECK_MSG(!earlyDone, "FD-03 precondition: the 1 MiB write cannot complete unread");

    auto t0 = Clock::now();
    w->shutdown();
    auto res = popFor(cid, 1, 2000);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    const bool defect = res.empty();
    CHECK_MSG(!defect, defect ? std::string("FD-03: no result 2000 ms after shutdown(): the channel thread is "
                                            "blocked in write() on the full pty")
                              : "write result (err " + std::to_string(res[0].err) + ", written " +
                                    std::to_string(res[0].written) + ") after " + std::to_string(ms) + " ms");

    // The channel thread is probably blocked in `write`, and reading the master makes room for it to return.
    if (defect) {
        std::atomic<bool> stopDrain{false};
        std::thread drain([&] {
            char buf[65536];
            while (!stopDrain.load()) {
                struct pollfd d{master, POLLIN, 0};
                if (::poll(&d, 1, 20) == 1 && (d.revents & POLLIN)) {
                    if (::read(master, buf, sizeof buf) <= 0) break;
                }
            }
        });
        auto late = popFor(cid, 1, 20000);
        stopDrain = true;
        drain.join();
        CHECK_MSG(late.size() == 1, "FD-03: the write result arrives once the pty is drained");
        if (late.empty()) {
            std::fprintf(stderr, "FD-03: channel thread still blocked; leaking the channel\n");
            return;
        }
    }
    delete w;
    ::close(slave);
    ::close(master);
}
#endif

}  // namespace

// Must be called on the eco thread, because the tests construct channels.
void runFdChannelTests() {
    testFdChannelReusedFdNotClosed();
#if defined(__linux__)
    testFdChannelTtyWriteDoesNotStall();
#endif
}

// This area has no child scenarios.
void registerFdChannelScenarios() {}
