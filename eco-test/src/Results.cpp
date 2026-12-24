//===- Results.cpp - The run's result stream on disk ------------------------===//

#include "Results.hpp"

#include "JsonWrite.hpp"
#include "Report.hpp"

#include <bit>
#include <cerrno>
#include <cstring>
#include <fstream>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <fcntl.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Elm::EcoTest {

namespace fs = std::filesystem;
namespace Frames = ::EcoTest::Frames;

namespace {

/// The number of bytes `FrameReader::read` asks for at a time. It asks for more to complete a larger frame, and for
/// fewer near its limit.
constexpr std::size_t kReadChunk = 1024 * 1024;

/// Appends to `out` up to `n` bytes of the file `fd`, from position `offset` on. Returns the number appended, 0 at the
/// end of the file, or -1 on an error, which leaves `out` unchanged. Fewer than `n` does not mean the end of the file.
long preadAppend(int fd, uint64_t offset, std::size_t n, std::string& out) {
    const std::size_t old = out.size();
    out.resize(old + n);
#if defined(_WIN32)
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFull);
    ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    DWORD got = 0;
    if (!ReadFile(h, out.data() + old, static_cast<DWORD>(n), &got, &ov)) {
        out.resize(old);
        return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
    }
    out.resize(old + got);
    return static_cast<long>(got);
#else
    for (;;) {
        const ssize_t got = ::pread(fd, out.data() + old, n, static_cast<off_t>(offset));
        if (got < 0 && errno == EINTR) {
            continue;
        }
        out.resize(old + (got > 0 ? static_cast<std::size_t>(got) : 0));
        return static_cast<long>(got);
    }
#endif
}

} // namespace

// ========== FrameReader ==========

FrameReader::~FrameReader() { close(); }

bool FrameReader::open(const fs::path& path, std::string& error) {
    close();
#if defined(_WIN32)
    fd_ = ::_wopen(path.wstring().c_str(), _O_RDONLY | _O_BINARY);
#else
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
#endif
    if (fd_ < 0) {
        error = "cannot open " + path.string() + ": " + std::strerror(errno);
        return false;
    }
    offset_ = 0;
    buffer_.clear();
    return true;
}

void FrameReader::close() {
    if (fd_ >= 0) {
#if defined(_WIN32)
        ::_close(fd_);
#else
        ::close(fd_);
#endif
    }
    fd_ = -1;
    buffer_.clear();
}

bool FrameReader::read(uint64_t limit, bool exact, const std::function<void(const Frames::Frame&)>& onFrame,
                       std::string& error) {
    if (fd_ < 0) {
        error = "the result file is not open";
        return false;
    }
    for (;;) {
        std::size_t consumed = 0;
        const std::vector<Frames::Frame> frames = Frames::decodeFrames(buffer_, consumed);
        for (const Frames::Frame& f : frames) {
            onFrame(f);
        }
        offset_ += consumed;
        buffer_.erase(0, consumed);
        if (offset_ >= limit) {
            if (exact && offset_ != limit) {
                error = "the frames run past the promised " + std::to_string(limit) + " bytes";
                return false;
            }
            buffer_.clear();
            return true;
        }
        // `decodeFrames` does not say whether it stopped at a malformed frame or at one that needs more bytes, so its
        // test of the magic and the kind is repeated here.
        if (buffer_.size() >= Frames::kHeaderBytes) {
            const auto* p = reinterpret_cast<const unsigned char*>(buffer_.data());
            if (p[0] != Frames::kFrameMagic || p[1] < 1 || p[1] > 5) {
                if (exact) {
                    error = "a malformed frame at byte " + std::to_string(offset_);
                    return false;
                }
                return true;
            }
        }
        const uint64_t have = offset_ + buffer_.size();
        std::size_t want = kReadChunk;
        if (buffer_.size() >= Frames::kHeaderBytes) {
            const uint64_t frameBytes =
                Frames::kHeaderBytes + Frames::getU32(reinterpret_cast<const unsigned char*>(buffer_.data()) + 4);
            if (frameBytes > buffer_.size() + want) {
                want = static_cast<std::size_t>(frameBytes - buffer_.size());
            }
        }
        if (limit != UINT64_MAX && have + want > limit) {
            want = static_cast<std::size_t>(limit - have);
        }
        const long got = want == 0 ? 0 : preadAppend(fd_, have, want, buffer_);
        if (got < 0) {
            error = std::string("cannot read a result file: ") + std::strerror(errno);
            return false;
        }
        if (got == 0) {
            if (exact) {
                error = "the result file ends at byte " + std::to_string(have) + ", before the promised " +
                        std::to_string(limit);
                return false;
            }
            // `offset_` stays at the start of a frame that is cut off, so a later call reads it again.
            buffer_.clear();
            return true;
        }
    }
}

// ========== WorkerRecord ==========

bool WorkerRecord::parse(std::string_view payload, std::string& error) {
    if (!doc.parse(payload.data(), payload.size(), error)) {
        return false;
    }
    const JsonTape::Node& root = doc.root();
    if (root.type != JsonTape::Type::Object) {
        error = "a record is not an object";
        return false;
    }
    auto boolMember = [&](const char* name) {
        const uint32_t i = doc.member(root, name);
        return i != JsonTape::kNone && doc.at(i).type == JsonTape::Type::Bool && doc.at(i).boolean;
    };
    const uint32_t s = doc.member(root, "status");
    status = s != JsonTape::kNone ? doc.at(s).text : "";
    if (status != "pass" && status != "fail" && status != "todo") {
        error = "a record has no valid status";
        return false;
    }
    failed = boolMember("failed");
    todo = boolMember("todo");
    const uint32_t t = doc.member(root, "text");
    hasText = t != JsonTape::kNone && doc.at(t).type == JsonTape::Type::String;
    text = hasText ? doc.at(t).text : std::string();
    const uint32_t k = doc.member(root, "kind");
    if (k != JsonTape::kNone && doc.at(k).type == JsonTape::Type::String) {
        kind = doc.at(k).text;
    } else {
        kind.reset();
    }
    return true;
}

// ========== ResultStore ==========

ResultStore::~ResultStore() { close(); }

bool ResultStore::open(const fs::path& dir, uint64_t count, std::string& error) {
    close();
    count_ = count;
    if (count > 0 && !bitmap_.create(dir / "bitmap.bin", static_cast<std::size_t>((count + 7) / 8), error)) {
        return false;
    }
    recordsPath_ = dir / "records.jsonl";
    records_ = std::fopen(recordsPath_.string().c_str(), "wb");
    if (!records_) {
        error = "cannot create " + recordsPath_.string() + ": " + std::strerror(errno);
        return false;
    }
    std::setvbuf(records_, nullptr, _IOFBF, 1024 * 1024);
    writeFailed_ = false;
    return true;
}

void ResultStore::setBit(int64_t id) {
    if (id < 0 || static_cast<uint64_t>(id) >= count_) {
        return;
    }
    bitmap_.data()[id >> 3] |= static_cast<unsigned char>(1u << (id & 7));
}

void ResultStore::setRange(int64_t first, uint64_t n) {
    if (first < 0) {
        return;
    }
    uint64_t a = static_cast<uint64_t>(first);
    uint64_t b = a + n;
    if (b > count_) {
        b = count_;
    }
    unsigned char* bits = bitmap_.data();
    while (a < b && (a & 7) != 0) {
        bits[a >> 3] |= static_cast<unsigned char>(1u << (a & 7));
        ++a;
    }
    if (b - a >= 8) {
        const uint64_t bytes = (b - a) / 8;
        std::memset(bits + (a >> 3), 0xFF, static_cast<std::size_t>(bytes));
        a += bytes * 8;
    }
    while (a < b) {
        bits[a >> 3] |= static_cast<unsigned char>(1u << (a & 7));
        ++a;
    }
}

uint64_t ResultStore::popcount() const {
    uint64_t total = 0;
    const unsigned char* bits = bitmap_.data();
    const std::size_t n = bitmap_.size();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t word;
        std::memcpy(&word, bits + i, 8);
        total += static_cast<uint64_t>(std::popcount(word));
    }
    for (; i < n; ++i) {
        total += static_cast<uint64_t>(std::popcount(static_cast<unsigned>(bits[i])));
    }
    return total;
}

std::optional<uint64_t> ResultStore::firstClear(const std::vector<std::pair<uint64_t, uint64_t>>& ranges) const {
    const unsigned char* bits = bitmap_.data();
    for (const auto& [a, b] : ranges) {
        for (uint64_t id = a; id < b && id < count_; ++id) {
            if ((id & 7) == 0 && id + 8 <= b && bits[id >> 3] == 0xFF) {
                id += 7;
                continue;
            }
            if (!(bits[id >> 3] & (1u << (id & 7)))) {
                return id;
            }
        }
    }
    return std::nullopt;
}

void ResultStore::writeLine(const std::string& line) {
    if (!records_ || writeFailed_) {
        return;
    }
    if (std::fwrite(line.data(), 1, line.size(), records_) != line.size() || std::fputc('\n', records_) == EOF) {
        writeFailed_ = true;
    }
}

namespace {

/// Writes the "log" member of a line, with null as its value if `log` is absent or has a length of 0.
void writeLog(JsonWriter& w, const std::optional<LogRef>& log) {
    w.key("log");
    if (!log || log->bytes == 0) {
        w.null();
        return;
    }
    w.beginObject();
    w.key("file").string(log->file);
    w.key("offset").unsignedInteger(log->offset);
    w.key("bytes").unsignedInteger(log->bytes);
    w.end();
}

} // namespace

void ResultStore::writeRecordLine(int64_t id, int32_t sub, const WorkerRecord& record, double durationMs,
                                  const std::optional<LogRef>& log) {
    std::string line;
    JsonWriter w(line);
    const JsonTape::Node& root = record.doc.root();
    auto rawMember = [&](const char* name, const char* fallback) {
        w.key(name);
        const uint32_t i = record.doc.member(root, name);
        w.raw(i == JsonTape::kNone ? std::string(fallback) : record.doc.print(i, 0));
    };
    w.beginObject();
    w.key("id").integer(id);
    w.key("sub").integer(sub);
    w.key("status").string(record.status);
    rawMember("labels", "[]");
    w.key("durationMs").raw(jsNumberToString(durationMs));
    rawMember("failures", "[]");
    rawMember("todos", "[]");
    rawMember("distributionReports", "[]");
    writeLog(w, log);
    w.key("crash").null();
    if (record.kind) {
        w.key("kind").string(*record.kind);
    }
    w.end();
    writeLine(line);
}

void ResultStore::writeCrashLine(int64_t id, int32_t sub, const std::vector<std::string>& labels, double durationMs,
                                 const std::string& description, const std::optional<LogRef>& log,
                                 const CrashFields& crash) {
    std::string line;
    JsonWriter w(line);
    w.beginObject();
    w.key("id").integer(id);
    w.key("sub").integer(sub);
    w.key("status").string("fail");
    w.key("labels").beginArray();
    for (const std::string& l : labels) {
        w.string(l);
    }
    w.end();
    w.key("durationMs").raw(jsNumberToString(durationMs));
    // This has the form that elm-test gives a failure without a `given` and with the reason `Custom`, so that readers
    // of the file can treat it like the failures that workers report.
    w.key("failures").beginArray().beginObject();
    w.key("given").null();
    w.key("description").string(description);
    w.key("reason").beginObject().key("Constructor").string("Custom").end();
    w.end().end();
    w.key("todos").beginArray().end();
    w.key("distributionReports").beginArray().end();
    writeLog(w, log);
    w.key("crash").beginObject();
    w.key("kind").string(crash.kind);
    w.key("exit");
    if (crash.exit) {
        w.integer(*crash.exit);
    } else {
        w.null();
    }
    w.key("signal");
    if (crash.signal) {
        w.integer(*crash.signal);
    } else {
        w.null();
    }
    w.key("stderrTail").string(crash.stderrTail);
    w.end();
    w.end();
    writeLine(line);
}

bool ResultStore::flush() {
    if (records_ && std::fflush(records_) != 0) {
        writeFailed_ = true;
    }
    return !writeFailed_;
}

void ResultStore::close() {
    if (records_) {
        std::fclose(records_);
        records_ = nullptr;
    }
    bitmap_.close();
}

bool writeTextFile(const fs::path& path, const std::string& text, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text << "\n";
    out.flush();
    if (!out) {
        error = "cannot write " + path.string();
        return false;
    }
    return true;
}

} // namespace Elm::EcoTest
