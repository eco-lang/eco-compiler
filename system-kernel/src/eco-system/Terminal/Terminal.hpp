//===- Terminal.hpp - eco/system kernel module Terminal (internal) --------===//
//
// A program that draws on a terminal needs to know how big the terminal is and how many colours it shows, to read
// keys as they are pressed, and to name its window. This component is the C++ side of `Eco.Kernel.Terminal`, which
// provides those things and also says whether a given standard stream is a terminal.
//
// A standard stream may be a terminal, a file or a pipe, so each operation first asks whether its own stream is a
// terminal: standard output for the configuration and the window title, standard input for raw mode. When it is not,
// the operation does nothing, or reports that there is no terminal. In particular, the title's escape sequence is not
// written to redirected output.
//
// Raw mode is the operation that has to be undone, and most of the machinery in the source file is there to undo it.
// In raw mode the terminal on standard input delivers each byte as soon as it is typed, without echo or line editing,
// and Ctrl-C arrives as input instead of raising SIGINT. The terminal would stay that way after the program ended.
// The *original mode* is the one in force just before raw mode was last switched on. It is put back:
//   * when raw mode is switched off;
//   * when the process exits through `std::exit` or by returning from `main`;
//   * when `Elm::Platform::reportFatal` ends the process;
//   * when SIGINT or SIGTERM arrives and `SignalService` has no other listener for that signal. The signal then takes
//     the effect it would have had without this component, and raw mode is switched on again if the process survives.
//     This happens on the eco thread (the one thread that runs Elm code) when it next delivers signals, so a signal
//     waits while Elm code is running, and has no effect if by then raw mode is off and nothing else listens for it.
//     If there is another listener, the program is taken to be handling the signal itself, and raw mode stays on. In
//     embed mode `SignalService` accepts no listeners, so signals keep the effect the host gave them and the original
//     mode is not put back for them.
// Any other ending, such as another fatal signal or a direct call of `std::abort`, leaves the terminal in raw mode.
//
// The functions ending in `Body` are binding bodies: each runs when its Task is run, not when the kernel export that
// made the Task is called. They must run on the eco thread. Their Tasks never fail: an exception thrown inside one
// ends the process, as `ECO_SYSTEM_BODY_GUARD` does for the `Never` shape. On Windows all of them except
// `terminalIsTerminalBody` end the process with `Eco::Kernel::reportFatal`. The other three functions are plain C++
// helpers that do not touch the Elm heap.
//
// The `Terminal` effect manager, which reports resizes, is in TerminalManager.{hpp,cpp}.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_TERMINAL_TERMINAL_HPP
#define ECO_SYSTEM_TERMINAL_TERMINAL_HPP

#include "eco-system/Core/Core.hpp"

#include <string>

namespace Eco::System {

/// Returns a Task that succeeds with `Nothing` when standard output is not a terminal, and otherwise with
/// `Just ( colorDepth, columns, rows )`: the result of `terminalColorDepth` and the size from `terminalSize`, or 0
/// columns and 0 rows when that finds none. `captured` is unused.
HPointer terminalGetConfigurationBody(HPointer captured);
/// Returns a Task that succeeds with `True` when the file descriptor `captured` is a terminal, and with `False`
/// otherwise. `captured` is the raw Int itself, not a heap word. Works on Windows too, but there the answer is `True`
/// for any character device, `NUL` included, as `_isatty` gives it.
HPointer terminalIsTerminalBody(uint64_t captured);
/// Switches raw mode on standard input on when `captured` is the Bool `True`, and off otherwise, and returns a Task
/// that succeeds with `()`.
///
/// Switching it on saves the terminal's mode at that moment as the original mode, and switching it off puts that mode
/// back; the file comment lists what else does. Does nothing when this component already counts raw mode as being in
/// the state asked for. It counts raw mode as off until it has switched it on, even if the terminal was raw before.
/// Does nothing either when standard input is not a terminal. A failure is not reported: raw mode stays off when the
/// terminal's mode cannot be read or set, and counts as off after a failed attempt to put the original mode back.
///
/// Waits until output already written to the terminal has been sent before changing the mode.
HPointer terminalSetStdInRawModeBody(HPointer captured);
/// Sets the terminal window title to the String `captured`, by writing its `terminalTitleSequence` to standard output,
/// and returns a Task that succeeds with `()`. Writes nothing when standard output is not a terminal.
///
/// The bytes go straight to file descriptor 1, so they can overtake output still held in a C or C++ stream buffer. The
/// first write that fails, other than by being interrupted, ends the attempt without being reported, and part of the
/// sequence may then have been written.
HPointer terminalSetTitleBody(HPointer captured);

/// Writes the size of the terminal in character cells to `columns` and `rows`, and returns true; returns false,
/// leaving both alone, when no size is known.
///
/// The size is asked for (`TIOCGWINSZ`) on standard output, then standard input, then standard error, and the first
/// answer with a non-zero column count is used; its row count may be 0. Always returns false on Windows.
bool terminalSize(int& columns, int& rows);

/// Returns how many bits of colour the terminal is taken to show: 1 for no colour, 4, 8 or 24. The terminal itself is
/// not asked. The first of these rules that applies to the environment decides:
///   * a non-empty `NO_COLOR`, or `TERM` equal to `dumb`, gives 1;
///   * `FORCE_COLOR` equal to `0`, `1`, `2` or `3` gives 1, 4, 8 or 24, and any other value is ignored;
///   * `COLORTERM` equal to `truecolor` or `24bit` gives 24;
///   * a `TERM` that ends in `256color` gives 8;
///   * otherwise it is 4.
int terminalColorDepth();

/// Returns the escape sequence that sets the terminal window title to `title`, which is UTF-8: ESC `]2;`, the title,
/// then BEL (the sequence known as OSC 2). Bytes below 0x20, the byte 0x7F and the C1 control characters U+0080 to
/// U+009F (the byte pairs C2 80 to C2 9F) are left out of the title, so that none can end the sequence early. Every
/// other byte is kept as it is, and invalid UTF-8 is not repaired.
std::string terminalTitleSequence(const std::string& title);

} // namespace Eco::System

#endif // ECO_SYSTEM_TERMINAL_TERMINAL_HPP
