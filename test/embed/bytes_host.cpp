// Checks that a C++ program can be built against the installed header `eco/eco_embed.hpp` and exchange `Bytes` values
// with an Elm program compiled as a shared library. It guards against a bundle whose C++ header does not
// compile, or does not work with the library the bundle's compiler makes.
//
// This is a host: a program that starts the Elm program and talks to it through its ports. The Elm program is
// `BytesEchoService.elm`, in this directory. At start it sends four `Bytes` values on the port `bytesOut`: an empty
// one, the single byte 7, 100,000 bytes in which byte `i` is `i` mod 251, and 50,000 of those starting at byte 10.
// After that it sends each value that arrives on `bytesIn` back out on `bytesOut`.
//
// The host takes the first four values it receives as the program's own and emits each one back reversed. It takes
// later values as the echoes of those, and stops the program once it has four. For each value it prints the length,
// the sum of the bytes and, for an echo, the first byte, or -1 if there is none. Reversing keeps the sum and brings
// the last byte to the front. The run exercises:
//   - `eco::Port` handles made, and a subscription taken, before the program starts and registers its ports;
//   - an outgoing payload read in place through the cursor given to the callback;
//   - `eco::Port::emit` called inside the callback that received the payload, and what it sent received again.
//
// The host compares nothing itself. It exits with 1 if the program does not start, and otherwise with the program's
// exit code. A failed emit is only printed, and then the host waits for ever for the missing echo, so whoever runs it
// must set a time limit and check the output. The release build's smoke test, in `docker/static-build.Dockerfile`,
// does both. It is not one of the tests that CMake runs.
//
// Build:
//   c++ -std=c++20 bytes_host.cpp -I<eco>/include -L<dir> -l:libbytes.so -lm -o bytes_host -Wl,-rpath,<dir>
//   (<eco> is the directory above bin/eco; in the source tree, -I runtime/include)
//
// A correct run prints these lines. `HOST done` and `HOST exit: 0` come last, and the order of the others is not
// checked. The smoke test looks for the ones marked *.
//   HOST got 0 0                    * HOST back 0 0 -1
//   HOST got 1 7                    * HOST back 1 7 7
// * HOST got 100000 12492401        * HOST back 100000 12492401 101
//   HOST got 50000 6245410          * HOST back 50000 6245410 60
//   HOST done
// * HOST exit: 0
//
// Among what is not tested: `eco::Port::send` and `eco::Port::sendBuffer`, emits from a thread other than the eco
// thread (the one that runs the Elm program), payloads of other types, and program flags.

#include <eco/eco_embed.hpp>

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace {

/// Guards `got` and `back`. The callback uses both, on the eco thread, and `main` waits on `back`.
std::mutex mutex;
/// Notified at the end of each callback.
std::condition_variable changed;
/// How many of the program's own four values have arrived. Guarded by `mutex`.
int got = 0;
/// How many echoes have arrived. Guarded by `mutex`.
int back = 0;

/// Returns the sum of `bytes`, 0 if there are none.
std::uint64_t sum(std::span<const std::uint8_t> bytes) {
    std::uint64_t total = 0;
    for (std::uint8_t b : bytes) total += b;
    return total;
}

}  // namespace

/// Runs the exchange the file comment describes. Returns 1 if the program does not start, and otherwise its exit code.
int main(int argc, char** argv) {
    const eco::Port out("bytesOut");
    const eco::Port in("bytesIn");

    eco::Subscription subscription = out.subscribe([&in](const eco::Value& bytes) {
        const std::span<const std::uint8_t> view = bytes.asBytes();
        std::lock_guard<std::mutex> lock(mutex);
        if (got < 4) {
            ++got;
            std::printf("HOST got %zu %llu\n", view.size(), static_cast<unsigned long long>(sum(view)));
            // Inside a delivery, `dst` is normally the new Bytes value itself, in the program's heap. An emit runs no
            // garbage collection, so `view`, which may point into that heap, stays valid while `dst` is filled.
            const eco::EmitResult rc = in.emit(view.size(), [view](std::span<std::byte> dst) {
                for (std::size_t i = 0; i < view.size(); ++i) dst[i] = std::byte{view[view.size() - 1 - i]};
                return view.size();
            });
            if (rc != eco::EmitResult::Queued) std::printf("HOST emit failed: %d\n", static_cast<int>(rc));
        } else {
            ++back;
            const int first = view.empty() ? -1 : static_cast<int>(view[0]);
            std::printf("HOST back %zu %llu %d\n", view.size(), static_cast<unsigned long long>(sum(view)), first);
        }
        std::fflush(stdout);
        changed.notify_all();
    });

    if (int rc = eco::start(argc, argv); rc != 0) {
        std::printf("HOST start failed: %d\n", rc);
        return 1;
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [] { return back >= 4; });
    }
    std::printf("HOST done\n");
    eco::stop();
    const int code = eco::join();
    subscription.cancel();
    std::printf("HOST exit: %d\n", code);
    return code;
}
