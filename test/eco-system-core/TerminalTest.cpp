// A program that switches the terminal to raw mode and ends without undoing it leaves the user in a shell that neither
// echoes nor edits what is typed. A window title that carries the wrong control character ends its own escape sequence
// early, and the terminal takes the rest of the title as ordinary output. These tests guard the Terminal component of
// eco/system (system-kernel/src/eco-system/Terminal/) against faults of both kinds. They are the "terminal" area of
// `eco-system-core-test`.
//
// The title tests call `terminalTitleSequence` directly. The raw mode tests need a terminal on standard input and a
// process that ends, so each run uses a new pseudo-terminal and a child scenario. The test process opens both ends of
// the pseudo-terminal, passes the path of the slave end to the child in `ECO_CORE_TEST_PTY`, and keeps its own ends
// open until it has read the mode the child left behind. The child opens the slave as file descriptor 0, runs
// `terminalSetStdInRawModeBody`, and ends. Here a terminal counts as *raw* when its ECHO and ICANON flags are both
// clear, and as *cooked* when both are set.
//
// What the tests establish:
//   * A title loses ESC, DEL and the C1 control characters U+0080, U+009B (which starts a control sequence) and U+009C
//     (which ends an escape sequence such as the title's). It keeps U+00A0, the first character after the C1 range, and
//     U+011C, whose second UTF-8 byte is 0x9C, as in U+009C.
//   * When the child ends through `Eco::Kernel::reportFatal` with raw mode on, it dies of SIGABRT and the terminal is
//     not left raw.
//   * Asking for raw mode to be off when it has never been on does not save the terminal's mode. A change made to the
//     mode after that request is still there when raw mode has been switched on and the child has ended with
//     `std::exit`, and the terminal is cooked again.
//
// Two more endings with raw mode on, `std::abort` and SIGHUP, are run only to print whether the terminal is still raw.
// It is expected to be, because the component installs no handler for either signal, but nothing checks it.
//
// Among what is not tested here: the other control characters in a title; putting the mode back on SIGINT or SIGTERM,
// or when raw mode is switched off after being on; whether flags other than ECHO, ICANON and ECHOE are put back; the
// terminal's size and colour depth; and what happens when standard input is not a terminal.
//
// `eco-system-core-test` is not built on Windows, so the `_WIN32` conditions in this file exclude nothing at present.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Terminal/Terminal.hpp"
#include "allocator/HeapHelpers.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>

#ifndef _WIN32
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {

// ---- Control characters in the window title -----------------------------------------------------

/// Checks which characters `terminalTitleSequence` strips from a title and which it keeps, as the file comment lists. A
/// failure for the C1 controls names the UTF-8 bytes of each character whose result was wrong.
void testTitleKeepsC1Controls() {
    std::printf("terminal/title-sequence-strips-c1-controls\n");
    using Eco::System::terminalTitleSequence;
    // The literals are split because a `b` directly after a hex escape would be read as part of it.
    CHECK_MSG(terminalTitleSequence("a\x1b" "b") == "\x1b]2;ab\x07", "ESC is stripped");
    CHECK_MSG(terminalTitleSequence("a\x7f" "b") == "\x1b]2;ab\x07", "DEL is stripped");
    CHECK_MSG(terminalTitleSequence("a\xC4\x9C" "b") == "\x1b]2;a\xC4\x9C" "b\x07",
              "U+011C (continuation byte 0x9C) is kept");
    CHECK_MSG(terminalTitleSequence("a\xC2\xA0" "b") == "\x1b]2;a\xC2\xA0" "b\x07", "U+00A0 is kept");
    // U+009C, U+009B and U+0080, in UTF-8.
    std::string seen;
    bool defect = false;
    for (const char* c1 : {"\xC2\x9C", "\xC2\x9B", "\xC2\x80"}) {
        const std::string got = terminalTitleSequence(std::string("a") + c1 + "b");
        if (got != "\x1b]2;ab\x07") {
            defect = true;
            char buf[16];
            std::snprintf(buf, sizeof buf, "C2 %02X", static_cast<unsigned char>(c1[1]));
            seen += std::string(seen.empty() ? "" : ", ") + buf + " kept";
        }
    }
    CHECK_MSG(!defect, "TERM-05 terminalTitleSequence: " + seen);
}

#ifndef _WIN32

// ---- Pseudo-terminals ---------------------------------------------------------------------------

/// Both ends of a pseudo-terminal, as `openPty` fills them in. The destructor closes the ends that are open. The struct
/// can be copied, but must not be, because both copies would close the same descriptors.
struct Pty {
    int master = -1;
    int slave = -1;
    std::string slaveName;  ///< The path at which another process can open the slave end.
    /// Returns whether both ends are open.
    bool ok() const { return master >= 0 && slave >= 0; }
    ~Pty() {
        if (slave >= 0) ::close(slave);
        if (master >= 0) ::close(master);
    }
};

/// Opens a new pseudo-terminal in `p`, which must hold none yet. On failure `p.ok()` is false, and `p` may hold the
/// master end alone. Neither end becomes the controlling terminal of the process.
void openPty(Pty& p) {
    p.master = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (p.master < 0 || ::grantpt(p.master) != 0 || ::unlockpt(p.master) != 0) return;
    const char* name = ::ptsname(p.master);
    if (!name) return;
    p.slaveName = name;
    p.slave = ::open(name, O_RDWR | O_NOCTTY);
}

/// Opens the slave end named in `ECO_CORE_TEST_PTY` as file descriptor 0, in place of what was there, and returns
/// whether descriptor 0 is then a terminal. Returns false too when the variable is unset. Called in the child.
bool ptyAsStdin() {
    const char* name = std::getenv("ECO_CORE_TEST_PTY");
    if (!name) return false;
    const int fd = ::open(name, O_RDWR | O_NOCTTY);
    if (fd < 0) return false;
    if (::dup2(fd, 0) < 0) return false;
    ::close(fd);
    return ::isatty(0) == 1;
}

/// Switches raw mode on standard input on or off with `terminalSetStdInRawModeBody`. The Task that returns is dropped,
/// because the switch has already been made by then. The runtime must be set up.
void setRawMode(bool on) {
    (void)Eco::System::terminalSetStdInRawModeBody(on ? Elm::alloc::elmTrue() : Elm::alloc::elmFalse());
}

/// Returns whether the terminal on standard input has ECHO and ICANON both clear, and false when its mode cannot be
/// read.
bool stdinIsRaw() {
    struct termios t {};
    return ::tcgetattr(0, &t) == 0 && (t.c_lflag & (ECHO | ICANON)) == 0;
}

// ---- Raw mode and a fatal end -------------------------------------------------------------------

/// The child scenario "terminal/raw-then-fatal". Switches raw mode on, prints `raw-on 1` if the terminal is then raw
/// and `raw-on 0` if not, and ends the process as `ECO_CORE_TEST_END` says: `abort` calls `std::abort`, `sighup` raises
/// SIGHUP, and anything else, or no value, calls `reportFatal`.
///
/// It returns only on failure: 3 when there is no pseudo-terminal, and 4 when the process survives SIGHUP.
int scenarioRawThenFatal() {
    if (!ptyAsStdin()) {
        std::printf("no pty on stdin\n");
        return 3;
    }
    initCoreRuntime();
    setRawMode(true);
    std::printf("raw-on %d\n", stdinIsRaw() ? 1 : 0);
    std::fflush(stdout);
    const char* end = std::getenv("ECO_CORE_TEST_END");
    const std::string how = end ? end : "reportFatal";
    if (how == "abort") std::abort();
    if (how == "sighup") {
        std::raise(SIGHUP);
        return 4;   // Reached only if SIGHUP is ignored, which a child inherits from its parent.
    }
    Eco::Kernel::reportFatal("TERM-04 test");
}

/// Runs "terminal/raw-then-fatal" on a new pseudo-terminal, with `end` as `ECO_CORE_TEST_END`, and returns whether the
/// terminal was left raw.
///
/// Writes how the child ended to `r`, and to `precondition` whether the child reported that raw mode was on. The result
/// means nothing when `precondition` is false. When the pseudo-terminal cannot be opened or does not start out cooked,
/// this records a failed check, runs no child, leaves `r` alone, and sets `precondition` to false.
bool runRawThenEnd(const char* end, ChildScenario::ChildRun& r, bool& precondition) {
    Pty p;
    openPty(p);
    precondition = false;
    if (!p.ok()) {
        CHECK_MSG(false, "TERM-04: could not open a pseudo-terminal");
        return false;
    }
    struct termios before {};
    ::tcgetattr(p.slave, &before);
    if ((before.c_lflag & (ECHO | ICANON)) != (ECHO | ICANON)) {
        CHECK_MSG(false, "TERM-04: the fresh pty is not in cooked mode");
        return false;
    }
    r = ChildScenario::runChildScenario("terminal/raw-then-fatal",
                                        {{"ECO_CORE_TEST_PTY", p.slaveName}, {"ECO_CORE_TEST_END", end}}, 30000);
    precondition = r.out.find("raw-on 1") != std::string::npos;
    struct termios after {};
    ::tcgetattr(p.slave, &after);
    return (after.c_lflag & (ECHO | ICANON)) == 0;
}

/// Checks that `reportFatal` kills the child with SIGABRT and does not leave the terminal raw. It would pass if only
/// one of ECHO and ICANON had been put back.
///
/// Then runs the `abort` and `sighup` endings and prints how each left the terminal. In those two runs only the opening
/// of the pseudo-terminal and its first mode are checked.
void testRawModeRestoredOnFatal() {
    std::printf("terminal/raw-mode-restored-on-a-fatal-end\n");
    ChildScenario::ChildRun r;
    bool pre = false;
    const bool leftRaw = runRawThenEnd("reportFatal", r, pre);
    CHECK_MSG(pre, "TERM-04: the child did not turn raw mode on; " + r.describe() + "; stdout: " + r.out +
                       "; stderr: " + r.err);
    CHECK_MSG(r.signaled && r.signal == SIGABRT, "TERM-04: reportFatal did not abort; " + r.describe());
    if (!pre) return;
    CHECK_MSG(!leftRaw, std::string("TERM-04: after reportFatal (") + r.describe() + ") the pty is " +
                            (leftRaw ? "still raw (ECHO|ICANON clear)" : "restored"));
    for (const char* end : {"abort", "sighup"}) {
        ChildScenario::ChildRun r2;
        bool pre2 = false;
        const bool raw2 = runRawThenEnd(end, r2, pre2);
        std::printf("  TERM-04 info: after %s (%s, raw-on %s) the pty is %s\n", end, r2.describe().c_str(),
                    pre2 ? "seen" : "NOT seen", raw2 ? "still raw" : "restored");
    }
}

// ---- Which mode is put back at exit -------------------------------------------------------------

/// The child scenario "terminal/false-then-stty". Asks for raw mode to be off, clears the terminal's ECHOE flag as
/// `stty -echoe` would, switches raw mode on, and prints `raw-on 1` if the terminal is then raw and `raw-on 0` if not.
///
/// It ends with `std::exit(0)`, because the mode is put back by an `atexit` handler, and `ChildScenario::dispatch`
/// skips those when a scenario returns. It returns only on failure: 3 when there is no pseudo-terminal, 5 when the
/// terminal's mode cannot be read, and 6 when ECHOE cannot be cleared.
int scenarioFalseThenStty() {
    if (!ptyAsStdin()) {
        std::printf("no pty on stdin\n");
        return 3;
    }
    initCoreRuntime();
    setRawMode(false);
    struct termios t {};
    if (::tcgetattr(0, &t) != 0) return 5;
    t.c_lflag &= ~static_cast<tcflag_t>(ECHOE);
    if (::tcsetattr(0, TCSANOW, &t) != 0) return 6;
    setRawMode(true);
    std::printf("raw-on %d\n", stdinIsRaw() ? 1 : 0);
    std::fflush(stdout);
    std::exit(0);
}

/// Checks that the mode put back at exit is the one in force just before raw mode was switched on, and not one saved by
/// an earlier request to switch raw mode off, which would undo any change the user made in between.
///
/// ECHOE tells the two apart. It is set on the new pseudo-terminal, the child clears it between the two requests, and
/// raw mode itself leaves it alone. After the child has exited, ECHO and ICANON must be set and ECHOE clear.
void testFirstFalseSavesMode() {
    std::printf("terminal/raw-mode-false-first-does-not-save-the-mode\n");
    Pty p;
    openPty(p);
    if (!p.ok()) {
        CHECK_MSG(false, "TERM-06: could not open a pseudo-terminal");
        return;
    }
    struct termios before {};
    ::tcgetattr(p.slave, &before);
    CHECK_MSG((before.c_lflag & ECHOE) != 0, "TERM-06: the fresh pty has ECHOE clear already");
    auto r = ChildScenario::runChildScenario("terminal/false-then-stty", {{"ECO_CORE_TEST_PTY", p.slaveName}}, 30000);
    const bool pre = r.ok() && r.out.find("raw-on 1") != std::string::npos;
    CHECK_MSG(pre, "TERM-06: the child did not run to the end with raw mode on; " + r.describe() +
                       "; stdout: " + r.out + "; stderr: " + r.err);
    if (!pre) return;
    struct termios after {};
    ::tcgetattr(p.slave, &after);
    const bool cooked = (after.c_lflag & (ECHO | ICANON)) == (ECHO | ICANON);
    CHECK_MSG(cooked, "TERM-06: exit did not restore cooked mode at all");
    const bool echoeBack = (after.c_lflag & ECHOE) != 0;   // Set only in the mode before the child's change.
    CHECK_MSG(!echoeBack, std::string("TERM-06: after exit ECHOE is ") +
                          (echoeBack ? "set again (restored the mode saved at the first False call)"
                                     : "clear (the mode in force just before going raw)"));
}

#endif  // !_WIN32

}  // namespace

void runTerminalTests() {
    testTitleKeepsC1Controls();
#ifndef _WIN32
    testRawModeRestoredOnFatal();
    testFirstFalseSavesMode();
#endif
}

void registerTerminalScenarios() {
#ifndef _WIN32
    ChildScenario::add("terminal/raw-then-fatal", scenarioRawThenFatal);
    ChildScenario::add("terminal/false-then-stty", scenarioFalseThenStty);
#endif
}
