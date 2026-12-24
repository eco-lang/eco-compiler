// An example of a C++ program that runs an Elm program inside itself and exchanges raw bytes with it through ports. A
// port is a named channel that carries values one way, into the program or out of it. The example copies standard input
// to standard output with the ASCII letters in upper case:
//
//     ./upcase < some.txt > SOME.TXT
//
// The Elm program is `src/Upcase.elm`, built as a shared library. It runs on a thread of its own, the eco thread. It
// asks this host to convert each chunk of input, counts the bytes and lines of the answers, and sends them out again.
// When the input has ended and every answer is back, it sends its counts. The host then stops it and prints the counts
// to standard error.
//
// The example shows three ways for `Bytes` to cross a port. To emit is to supply a function that writes the payload.
//
//   - In, from a thread of the host: a reader thread emits each chunk of standard input on `input`. The chunk is
//     written to a buffer outside the program's heap. The program reads a large chunk (8 KiB or more by default) there
//     in place, and a smaller one is copied into the heap.
//   - Out and back in, inside one call: the subscriber of `upcase` reads the chunk in place and emits the answer on
//     `upcased`. An emit made there writes straight into a new `Bytes` value in the program's heap, if the memory can
//     be had without a garbage collection. The round trip then needs no further copy.
//   - Out: the subscriber of `output` writes each chunk to standard output, also reading it in place.
//
// The other two ports carry ordinary Elm values. `inputEnded` takes an `Int`, sent with a builder, which makes a value
// from its parts. `summary` sends a record, read field by field through a cursor, which is a position in a value.
//
// The subscribers run on the eco thread while the program waits for them, so they do little; a slow reader of standard
// output still holds the program up. `eco/eco_embed.h` gives the full rules.

#include <eco/eco_embed.hpp>

#include <cerrno>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>

#include <unistd.h>

namespace {

/// The largest number of bytes that one emit on `input` carries, and so the most that one read asks for.
constexpr std::size_t kChunk = 64 * 1024;

/// Returns `c` in upper case if it is an ASCII lower-case letter, and unchanged otherwise.
std::byte upper(std::uint8_t c) {
    return static_cast<std::byte>(c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c);
}

/// The fields of the record sent on `summary`. Each remembers where it was in the last record type it was used with, so
/// its name is not looked up at every read.
const eco::Field kBytes{"bytes"}, kChunks{"chunks"}, kHostBytes{"hostBytes"}, kLines{"lines"};

}  // namespace

/// Runs the program on standard input until it has sent its summary, then stops it and prints the summary to standard
/// error. Returns 1 if the program did not start, and otherwise the program's exit code.
///
/// An emit or send that is refused is not tried again. The program may then never send its summary, and the wait for it
/// does not end.
int main(int argc, char** argv) {
    // Each port is looked up by name once, here. A handle may be made before the program has started.
    const eco::Port input{"input"};
    const eco::Port inputEnded{"inputEnded"};
    const eco::Port upcase{"upcase"};
    const eco::Port upcased{"upcased"};
    const eco::Port output{"output"};
    const eco::Port summary{"summary"};

    std::mutex mutex;
    std::condition_variable done;
    // The summary as JSON text, empty until it arrives. Guarded by `mutex` until the eco thread has been joined.
    std::string result;

    // The subscriptions are made before the start, so that every value is delivered on the eco thread and none is kept
    // for a later subscriber. The callables of `onUpcase` and `onSummary` refer to locals of `main`. Once the program
    // has started, `main` returns only after joining the eco thread, and if the start fails nothing is delivered.

    // `in` is valid until the subscriber returns, and `out` only during the fill. An emit runs no garbage collection,
    // so `in` can still be read inside the fill.
    const eco::Subscription onUpcase = upcase.subscribe([&upcased](const eco::Value& chunk) {
        const std::span<const std::uint8_t> in = chunk.asBytes();
        const eco::EmitResult rc = upcased.emit(in.size(), [in](std::span<std::byte> out) {
            for (std::size_t i = 0; i < in.size(); ++i) out[i] = upper(in[i]);
            return in.size();
        });
        if (rc != eco::EmitResult::Queued) std::fprintf(stderr, "upcase: emit failed (%d)\n", static_cast<int>(rc));
    });

    const eco::Subscription onOutput = output.subscribe([](const eco::Value& chunk) {
        const std::span<const std::uint8_t> bytes = chunk.asBytes();
        std::fwrite(bytes.data(), 1, bytes.size(), stdout);
    });

    // `s` is valid only during the call, so the numbers are copied out as text.
    const eco::Subscription onSummary = summary.subscribe([&](const eco::Value& s) {
        std::string text = "{\"bytes\":" + std::to_string(s[kBytes].asInt()) +
                           ",\"chunks\":" + std::to_string(s[kChunks].asInt()) +
                           ",\"hostBytes\":" + std::to_string(s[kHostBytes].asInt()) +
                           ",\"lines\":" + std::to_string(s[kLines].asInt()) + "}";
        {
            std::lock_guard<std::mutex> lock(mutex);
            result = std::move(text);
        }
        done.notify_one();
    });

    if (const int rc = eco::start(argc, argv); rc != 0) {
        std::fprintf(stderr, "upcase: the program did not start (%d)\n", rc);
        return 1;
    }

    // `sent` says whether the fill read anything. At the end of the input the fill returns `std::nullopt`, which sends
    // nothing. A read error, other than an interrupted read, which is retried, is treated as the end, and so is an emit
    // refused before its fill is called. The thread refers to `input` and `inputEnded`, which outlive it because `main`
    // joins it before returning.
    std::thread reader([&input, &inputEnded] {
        std::uint64_t total = 0;
        for (;;) {
            bool sent = false;
            const eco::EmitResult rc = input.emit(kChunk, [&](std::span<std::byte> out) -> std::optional<std::size_t> {
                ssize_t n;
                do n = ::read(STDIN_FILENO, out.data(), out.size());
                while (n < 0 && errno == EINTR);
                if (n <= 0) return std::nullopt;
                sent = true;
                total += static_cast<std::uint64_t>(n);
                return static_cast<std::size_t>(n);
            });
            if (!sent) break;
            if (rc != eco::EmitResult::Queued) {
                std::fprintf(stderr, "upcase: emit failed (%d)\n", static_cast<int>(rc));
                break;
            }
        }
        // Queued behind the chunks, so the program sees it after all of them. It can still come before the last answers
        // on `upcased`, which are queued only when the program has asked for them.
        eco::Builder ended{inputEnded};
        ended.put(total);
        if (const eco::SendResult r = inputEnded.send(std::move(ended)); !r)
            std::fprintf(stderr, "upcase: inputEnded refused: %s\n", r.message.c_str());
    });

    {
        std::unique_lock<std::mutex> lock(mutex);
        done.wait(lock, [&] { return !result.empty(); });
    }
    reader.join();
    eco::stop();
    const int code = eco::join();
    // The eco thread has ended, so no subscriber is still writing to `stdout`.
    std::fflush(stdout);
    std::fprintf(stderr, "summary: %s\n", result.c_str());
    return code;
}
