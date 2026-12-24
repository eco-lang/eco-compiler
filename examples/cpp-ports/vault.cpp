// An example of a C++ program that runs an Elm program inside itself and does file work for it on threads of its own.
// It writes a sealed copy of `notes.txt`, in which every byte is XORed with a fixed key, to `notes.txt.sealed`:
//
//     make vault && ./vault        (in a directory with a notes.txt)
//
// The Elm program is `src/Vault.elm`, built as a shared library. It runs on a thread of its own, the eco thread, and
// decides what happens next. It asks this host to read the file (`readFile`), to seal the contents (`seal`) and to
// write the result (`writeFile`). The host answers the first two on the ports `fileRead` and `sealed`. It stops the
// program after the third, or if the file to read cannot be opened.
//
// The subscribers here are made before the program starts, so each call of one is on the eco thread while the program
// waits for it, and the payload it is given can be read only during the call. Slow work therefore belongs on another
// thread, which needs the data in a form that outlasts the call. The example shows three ways for `Bytes` to cross a
// port:
//
//   - In, nested in a record, from a thread of the host: a snapshot builder makes the record outside the program's
//     heap, which any thread may do, and the file is read straight into the `Bytes` being built.
//   - Out and back in, inside one call: the subscriber of `seal` reads the payload in place and emits the answer, which
//     means that it supplies a function that writes the new `Bytes`. If the memory can be had without a garbage
//     collection, that function writes straight into the program's heap.
//   - Out, nested in a record, for a thread of the host: `retain` gives an owned value, an immutable copy outside the
//     program's heap that any thread may read, and that stays valid after the subscriber has returned.
//
// `eco/eco_embed.h` gives the full rules.

#include <eco/eco_embed.hpp>

#include <cstdio>
#include <future>
#include <span>
#include <string>
#include <thread>

namespace {

/// The program's ports. `readFile`, `seal` and `writeFile` carry its requests, `fileRead` and `sealed` the answers.
eco::Port readFile{"readFile"}, fileRead{"fileRead"}, seal{"seal"}, sealed{"sealed"}, writeFile{"writeFile"};
/// The key that sealing XORs with each byte. Sealing sealed bytes again therefore gives back the original ones.
constexpr uint8_t kKey = 0x5A;
/// The signal to `main` that the work is over: the attempt to write the sealed file has ended, or the file to read
/// could not be opened. It may be set only once, which holds because the program asks for one read, and for a write
/// only after that read has been answered. After some failures, such as an answer that is refused, nothing sets it, and
/// `main` waits for ever.
std::promise<void> written;

}  // namespace

/// Runs the Elm program until the work is over. Returns 1 if the program could not be started, and its exit code once
/// the work is over. It waits for that without a time limit, so it does not return after a failure that leaves
/// `written` unset. A file that cannot be opened is reported on standard error and does not change the result. Later
/// calls that read or write a file are not checked for errors.
int main(int argc, char** argv) {
    // The path is copied for the thread, because the cursor `path` is valid only during the call.
    eco::Subscription onRead = readFile.subscribe([](const eco::Value& path) {
        std::thread([p = path.asString()] {
            std::FILE* f = std::fopen(p.c_str(), "rb");
            if (!f) { std::perror(p.c_str()); written.set_value(); return; }   // nothing to seal, so end the run
            std::fseek(f, 0, SEEK_END);
            const size_t size = static_cast<size_t>(std::ftell(f));
            std::fseek(f, 0, SEEK_SET);
            eco::Builder file{fileRead};
            file.record([&](eco::Builder& r) {
                r.field("path", p);
                r.field("contents", [&](eco::Builder& c) {
                    c.putBytesFill(size, [&](std::span<uint8_t> out) {
                        return std::fread(out.data(), 1, out.size(), f);   // a short read gives a shorter `Bytes`
                    });
                });
            });
            std::fclose(f);
            if (eco::SendResult sent = fileRead.send(std::move(file)); !sent)
                std::fprintf(stderr, "fileRead refused: %s\n", sent.message.c_str());
        }).detach();
    });

    // `in` is the payload's own memory, not a copy. It stays valid inside the fill function because `emit` never runs a
    // garbage collection, which could move the payload.
    eco::Subscription onSeal = seal.subscribe([](const eco::Value& plain) {
        std::span<const uint8_t> in = plain.asBytes();
        eco::EmitResult r = sealed.emit(in.size(), [&](std::span<uint8_t> out) {
            for (size_t i = 0; i < in.size(); ++i) out[i] = in[i] ^ kKey;
            return in.size();
        });
        if (r != eco::EmitResult::Queued) std::fprintf(stderr, "seal: emit failed\n");
    });

    // The record is retained here, during the call, and the thread then owns it.
    eco::Subscription onWrite = writeFile.subscribe([](const eco::Value& file) {
        std::thread([owned = file.retain()]() mutable {
            {
                const eco::Value v = owned.root();
                const std::string path = v["path"].asString();
                std::span<const uint8_t> data = v["contents"].asBytes();   // valid while `owned` holds the value
                if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
                    std::fwrite(data.data(), 1, data.size(), f);
                    std::fclose(f);
                } else {
                    std::perror(path.c_str());
                }
            }
            // The value is dropped before the signal, because `main` may stop the program and exit as soon as it is
            // given, without waiting for this thread.
            owned = eco::Owned{};
            written.set_value();
        }).detach();
    });

    if (eco::start(argc, argv) != 0) {
        std::fprintf(stderr, "start failed: %s\n", eco::lastError());
        return 1;
    }
    written.get_future().wait();
    eco::stop();
    return eco::join();
}
