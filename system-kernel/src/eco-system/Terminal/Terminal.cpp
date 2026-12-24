//===- Terminal.cpp - eco/system kernel module Terminal -------------------===//
//
// Raw mode rests on one piece of process-wide state, `TtyState`: the original mode of file descriptor 0 and whether
// raw mode counts as on. The original mode is read again each time raw mode is switched on. Three paths put it back
// when the program ends, and each does so only while raw mode counts as on:
//   * `restoreAtExit`, registered with `std::atexit`;
//   * `restoreAtFatal`, a pre-fatal hook that `Elm::Platform::reportFatal` runs before it aborts;
//   * `rawModeSignal`, a `SignalService` listener on SIGINT and SIGTERM, present only while raw mode is on.
// The first two are registered once, the first time the original mode is saved, and stay registered.
//
// There is deliberately no handler for other fatal signals, SIGABRT included, so an abort that does not come from
// `reportFatal`, such as the allocator's when the heap is exhausted, leaves the terminal raw.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Terminal/Terminal.hpp"

#include "eco-system/Core/SignalService.hpp"
#include "platform/Fatal.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>

#ifndef _WIN32
#include <csignal>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#else
#include <io.h>
#endif

namespace Eco::System {

// ---------------------------------------------------------------------------
// Helpers that do not touch the Elm heap
// ---------------------------------------------------------------------------

bool terminalSize(int& columns, int& rows) {
#ifdef _WIN32
    (void)columns;
    (void)rows;
    return false;
#else
    for (int fd : {1, 0, 2}) {
        struct winsize ws {};
        if (::ioctl(fd, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
            columns = ws.ws_col;
            rows = ws.ws_row;
            return true;
        }
    }
    return false;
#endif
}

int terminalColorDepth() {
    auto env = [](const char* name) -> const char* { return std::getenv(name); };
    const char* term = env("TERM");
    std::string termS = term ? term : "";
    if (const char* nc = env("NO_COLOR"); nc && *nc) return 1;
    if (termS == "dumb") return 1;
    if (const char* fc = env("FORCE_COLOR")) {
        std::string f = fc;
        if (f == "0") return 1;
        if (f == "1") return 4;
        if (f == "2") return 8;
        if (f == "3") return 24;
    }
    if (const char* ct = env("COLORTERM")) {
        std::string c = ct;
        if (c == "truecolor" || c == "24bit") return 24;
    }
    const std::string suffix = "256color";
    if (termS.size() >= suffix.size() &&
        termS.compare(termS.size() - suffix.size(), suffix.size(), suffix) == 0)
        return 8;
    return 4;
}

std::string terminalTitleSequence(const std::string& title) {
    std::string out = "\x1b]2;";
    const size_t n = title.size();
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(title[i]);
        if (c < 0x20 || c == 0x7f) continue;
        // The C1 controls include ST (U+009C) and CSI (U+009B), which would end or corrupt the sequence on a
        // terminal that acts on C1 controls. A lone C2 at the end is kept.
        if (c == 0xC2 && i + 1 < n) {
            unsigned char d = static_cast<unsigned char>(title[i + 1]);
            if (d >= 0x80 && d <= 0x9F) {
                ++i;
                continue;
            }
        }
        out.push_back(static_cast<char>(c));
    }
    out.push_back('\x07');
    return out;
}

namespace {

#ifndef _WIN32

/// The raw-mode state of the terminal on file descriptor 0.
///
/// Written only on the eco thread. `restoreAtExit` reads it on the thread that exits, and `restoreAtFatal` on the
/// thread that reports the fatal error. No lock guards it, so a read on another thread can race with a switch of mode.
struct TtyState {
    /// Whether `original` has ever been filled in; never cleared. `original` is the mode most recently read
    /// in order to switch raw mode on.
    bool saved = false;
    struct termios original {};
    /// Whether raw mode counts as on. `setRaw` sets it once `applyRaw` has succeeded, and clears it after
    /// `restoreOriginal`, whether or not that worked. `rawModeSignal` leaves it set, although it puts the original mode
    /// back for a time.
    bool raw = false;
    /// The SIGINT and SIGTERM listeners while raw mode is on. 0 when it is off, or when `addListener` refused, as it
    /// does in embed mode.
    SignalService::ListenerId sigint = 0;
    SignalService::ListenerId sigterm = 0;
};

/// Returns the one `TtyState`, created on first use. It is never freed, so the reference stays valid for the life of
/// the process, and the exit handler can use it while static objects are being destroyed.
TtyState& tty() {
    static auto* t = new TtyState();
    return *t;
}

/// Puts file descriptor 0 in raw mode and returns whether `tcsetattr` succeeded. Waits for pending output to drain
/// first, and retries when interrupted. `tty().original` must have been filled in. Does not change `tty()`.
///
/// Raw mode is the original mode with these changes. The input flags BRKINT, ICRNL, INPCK, ISTRIP and IXON and the
/// local flags ECHO, ICANON, IEXTEN and ISIG are cleared. Characters are 8 bits wide. ONLCR is set, so that a newline
/// written by the program still starts a new line, provided the original mode has output processing (OPOST) on. A
/// blocking read waits, with no time limit, until there is at least one byte.
bool applyRaw() {
    struct termios t = tty().original;
    t.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    t.c_oflag |= ONLCR;
    t.c_cflag |= CS8;
    t.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    int rc;
    do { rc = ::tcsetattr(0, TCSADRAIN, &t); } while (rc != 0 && errno == EINTR);
    return rc == 0;
}

/// Puts the original mode back on file descriptor 0, whether or not raw mode is on. Waits for pending output to drain
/// first, and retries when interrupted. Does nothing when no mode has been saved, and ignores a failure. Does not
/// change `tty()`.
void restoreOriginal() {
    auto& s = tty();
    if (!s.saved) return;
    int rc;
    do { rc = ::tcsetattr(0, TCSADRAIN, &s.original); } while (rc != 0 && errno == EINTR);
}

/// Puts the original mode back if raw mode counts as on. This is the handler registered with `std::atexit`.
void restoreAtExit() {
    if (tty().raw) restoreOriginal();
}

/// Puts the original mode back if raw mode counts as on. This is the hook registered with `addPreFatalHook`, and it
/// keeps to what `PreFatalHook` allows, since it can run on any thread: it reads the state and makes one attempt.
///
/// It uses TCSANOW, unlike the other paths, so that output that cannot drain does not block a fatal end.
void restoreAtFatal() {
    auto& s = tty();
    if (s.raw && s.saved) (void)::tcsetattr(0, TCSANOW, &s.original);
}

/// Handles SIGINT or SIGTERM while raw mode is on. This is a `SignalService` listener, so it runs on the eco thread.
///
/// It puts the original mode back and gives `signo` its previous effect with `chainToPrevious`, which by default ends
/// the process. The process survives when the previous disposition ignored the signal or its handler returned, and
/// raw mode is then switched on again, from the same original mode. Does nothing when `signo` has any other listener,
/// which is taken to mean that the program handles the signal itself.
void rawModeSignal(int signo, void*) {
    auto& svc = SignalService::instance();
    if (svc.listenerCount(signo) > 1) return;
    restoreOriginal();
    svc.chainToPrevious(signo);
    if (tty().raw) applyRaw();
}

/// Switches raw mode on or off, as `terminalSetStdInRawModeBody` describes. Adds the signal listeners once raw mode is
/// on and removes them once it is off. The first save of the original mode also registers `restoreAtExit` and
/// `restoreAtFatal`; if either cannot be registered, raw mode is switched on without it.
void setRaw(bool on) {
    auto& s = tty();
    if (!::isatty(0)) return;
    // Without this test, switching on twice could save raw mode itself as the original, and switching off twice could
    // undo a change made to the mode in between.
    if (on == s.raw) return;
    if (on) {
        // Read every time, not only the first, so that a change made while raw mode was off (as `stty` makes)
        // is kept when the mode is put back.
        struct termios cur;
        if (::tcgetattr(0, &cur) != 0) return;
        s.original = cur;
        if (!s.saved) {
            s.saved = true;
            std::atexit(&restoreAtExit);
            (void)::Elm::Platform::addPreFatalHook(&restoreAtFatal);
        }
    }
    auto& svc = SignalService::instance();
    if (on) {
        if (!applyRaw()) return;
        s.raw = true;
        s.sigint = svc.addListener(SIGINT, &rawModeSignal, nullptr);
        s.sigterm = svc.addListener(SIGTERM, &rawModeSignal, nullptr);
    } else {
        restoreOriginal();
        s.raw = false;
        svc.removeListener(s.sigint);
        svc.removeListener(s.sigterm);
        s.sigint = s.sigterm = 0;
    }
}

#endif // !_WIN32

} // namespace

// ---------------------------------------------------------------------------
// Bodies
// ---------------------------------------------------------------------------

#ifdef _WIN32

HPointer terminalGetConfigurationBody(HPointer) {
    ::Eco::Kernel::reportFatal(
        "eco/system: Terminal.getConfiguration is not supported on Windows yet");
}

// Supported here, unlike its neighbours, because it needs only the C runtime, whose descriptors 0, 1 and 2 are the
// standard streams, as on POSIX. The compiler itself runs it to choose coloured output, so it must not be fatal.
HPointer terminalIsTerminalBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        int fd = static_cast<int>(
            static_cast<int64_t>(captured));
        return succeed(::_isatty(fd) ? alloc::elmTrue() : alloc::elmFalse());
    )
}

HPointer terminalSetStdInRawModeBody(HPointer) {
    ::Eco::Kernel::reportFatal(
        "eco/system: Terminal.setStdInRawMode is not supported on Windows yet");
}

HPointer terminalSetTitleBody(HPointer) {
    ::Eco::Kernel::reportFatal(
        "eco/system: Terminal.setTitle is not supported on Windows yet");
}

#else // POSIX

HPointer terminalGetConfigurationBody(HPointer /*captured*/) {
    ECO_SYSTEM_BODY_GUARD(Never,
        if (!::isatty(1)) return succeed(alloc::nothing());
        int columns = 0, rows = 0;
        (void)terminalSize(columns, rows);
        int depth = terminalColorDepth();
        // The tuple is passed straight to `just`, which roots its argument, so it needs no guard. Mask 0x15 gives
        // each of the three slots kind 1, a raw Int.
        return succeed(alloc::just(
            alloc::boxed(alloc::tuple3(alloc::unboxedInt(depth), alloc::unboxedInt(columns),
                                       alloc::unboxedInt(rows), 0x15)),
            /*is_boxed=*/true));
    )
}

HPointer terminalIsTerminalBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        int fd = static_cast<int>(
            static_cast<int64_t>(captured));
        return succeed(::isatty(fd) ? alloc::elmTrue() : alloc::elmFalse());
    )
}

HPointer terminalSetStdInRawModeBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        bool on = ::Elm::hpBits(captured) == ::Elm::hpBits(alloc::elmTrue());
        setRaw(on);
        return succeedUnit();
    )
}

HPointer terminalSetTitleBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        std::string title = toStdString(captured);
        if (::isatty(1)) {
            std::string seq = terminalTitleSequence(title);
            size_t done = 0;
            while (done < seq.size()) {
                ssize_t n = ::write(1, seq.data() + done, seq.size() - done);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                done += static_cast<size_t>(n);
            }
        }
        return succeedUnit();
    )
}

#endif // _WIN32

} // namespace Eco::System
