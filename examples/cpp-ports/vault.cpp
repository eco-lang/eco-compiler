// A C++ program that runs src/Vault.elm (plans/native-port-values.md, Appendix B): it reads `notes.txt` for the
// program on a thread of its own, seals bytes the program sends inside the callback, and writes the sealed file.
//
//     make vault && ./vault        (in a directory with a notes.txt)
//
// Bytes come in three ways here: nested in an incoming record and filled by a worker thread (a snapshot builder);
// whole, read in place and answered by an emit straight into the program's heap; and nested in an outgoing
// record, kept with retain() so that a worker thread can write them after the callback has returned.

#include <eco/eco_embed.hpp>

#include <cstdio>
#include <future>
#include <span>
#include <string>
#include <thread>

namespace {

eco::Port readFile{"readFile"}, fileRead{"fileRead"}, seal{"seal"}, sealed{"sealed"}, writeFile{"writeFile"};
constexpr uint8_t kKey = 0x5A;
std::promise<void> written;

}  // namespace

int main(int argc, char** argv) {
    // Bytes nested in an incoming record, built on a worker thread: the disk writes into snapshot memory;
    // the eco thread copies it into the heap once.
    eco::Subscription onRead = readFile.subscribe([](const eco::Value& path) {
        std::thread([p = path.asString()] {
            std::FILE* f = std::fopen(p.c_str(), "rb");
            if (!f) { std::perror(p.c_str()); written.set_value(); return; }   // end the run: nothing to seal
            std::fseek(f, 0, SEEK_END);
            const size_t size = static_cast<size_t>(std::ftell(f));
            std::fseek(f, 0, SEEK_SET);
            eco::Builder file{fileRead};
            file.record([&](eco::Builder& r) {
                r.field("path", p);
                r.field("contents", [&](eco::Builder& c) {
                    c.putBytesFill(size, [&](std::span<uint8_t> out) {
                        return std::fread(out.data(), 1, out.size(), f);   // a short read gives a shorter Bytes
                    });
                });
            });
            std::fclose(f);
            if (eco::SendResult sent = fileRead.send(std::move(file)); !sent)
                std::fprintf(stderr, "fileRead refused: %s\n", sent.message.c_str());
        }).detach();
    });

    // Whole Bytes out and in: read the Elm value in place, write the result straight into a new Elm Bytes.
    // emit never collects, so `in` stays valid inside the fill.
    eco::Subscription onSeal = seal.subscribe([](const eco::Value& plain) {
        std::span<const uint8_t> in = plain.asBytes();
        eco::EmitResult r = sealed.emit(in.size(), [&](std::span<uint8_t> out) {
            for (size_t i = 0; i < in.size(); ++i) out[i] = in[i] ^ kKey;
            return in.size();
        });
        if (r != eco::EmitResult::Queued) std::fprintf(stderr, "seal: emit failed\n");
    });

    // Bytes nested in an outgoing record. retain() copies the value into snapshot space once, so a worker thread
    // can write it after the delivery has returned.
    eco::Subscription onWrite = writeFile.subscribe([](const eco::Value& file) {
        std::thread([owned = file.retain()]() mutable {
            {
                const eco::Value v = owned.root();
                const std::string path = v["path"].asString();
                std::span<const uint8_t> data = v["contents"].asBytes();   // valid while `owned` lives
                if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
                    std::fwrite(data.data(), 1, data.size(), f);
                    std::fclose(f);
                } else {
                    std::perror(path.c_str());
                }
            }
            owned = eco::Owned{};   // drop the snapshot before signalling, so nothing races eco::stop / exit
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
