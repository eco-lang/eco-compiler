//===- JarWriter.cpp - Deterministic stored jar writer ----------------------===//
//
// A ZIP archive has three parts: each entry's local header followed by its
// bytes, then the central directory, which describes every entry again and adds
// the offset of its local header, then an end record that gives the directory's
// place. All numbers are little-endian, and each header starts with a signature.
//
// The writer makes one pass over the entries and builds the first two parts side
// by side. The reader starts from the end record, because that record gives the
// place of the central directory, and searches for it backwards from the end of
// the file. It goes from there to the central directory and on to the entries.
//
//===----------------------------------------------------------------------===//

#include "JarWriter.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace eco::jvm {

namespace {

/// The path of the manifest in a jar.
constexpr const char *ManifestPath = "META-INF/MANIFEST.MF";

/// The time of day written for every entry, midnight, in the DOS format that ZIP uses.
constexpr u16 DosTime = 0;
/// The date written for every entry, 1 January 1980, in the DOS format: years since 1980 from bit 9, the month from
/// bit 5, then the day. It is the earliest date the format can express.
constexpr u16 DosDate = (0 << 9) | (1 << 5) | 1;

/// Builds the table that lets `crc32` take a byte at a time: entry `i` is the effect of the byte `i` on the checksum.
constexpr std::array<u32, 256> makeCrcTable() {
    std::array<u32, 256> t{};
    for (u32 i = 0; i < 256; i++) {
        u32 c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        }
        t[i] = c;
    }
    return t;
}

/// The table that `crc32` uses to take in one byte at a time. The index is the byte XORed with the low byte of the
/// checksum so far.
constexpr std::array<u32, 256> CrcTable = makeCrcTable();

/// Appends the low 16 bits of `v` to `b`, least significant byte first.
void le2(std::vector<u8> &b, u32 v) {
    b.push_back(static_cast<u8>(v));
    b.push_back(static_cast<u8>(v >> 8));
}

/// Appends `v` to `b`, least significant byte first.
void le4(std::vector<u8> &b, u32 v) {
    le2(b, v);
    le2(b, v >> 16);
}

/// Returns whether `p` can be the path of an entry: 1 to 65,535 bytes, which is what the 16-bit length field can hold,
/// with no backslash and no segment that is empty, `.` or `..`.
bool validPath(std::string_view p) {
    if (p.empty() || p.size() > 65535 || p.front() == '/' || p.find('\\') != std::string_view::npos) {
        return false;
    }
    size_t start = 0;
    while (start <= p.size()) {
        size_t end = p.find('/', start);
        if (end == std::string_view::npos) {
            end = p.size();
        }
        std::string_view seg = p.substr(start, end - start);
        if (seg.empty() || seg == "." || seg == "..") {
            return false;
        }
        start = end + 1;
    }
    return true;
}

/// Returns whether every byte of `s` is below 0x80.
bool isAscii(std::string_view s) {
    for (char c : s) {
        if (static_cast<u8>(c) >= 0x80) {
            return false;
        }
    }
    return true;
}

} // namespace

u32 crc32(const u8 *data, size_t length, u32 crc) {
    crc = ~crc;
    for (size_t i = 0; i < length; i++) {
        crc = CrcTable[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

void JarWriter::setManifestAttribute(std::string_view name, std::string_view value) {
    for (auto &[n, v] : manifest_attrs) {
        if (n == name) {
            v = std::string(value);
            return;
        }
    }
    manifest_attrs.emplace_back(std::string(name), std::string(value));
}

void JarWriter::setMainClass(std::string_view class_name) {
    std::string dotted(class_name);
    for (char &c : dotted) {
        if (c == '/') {
            c = '.';
        }
    }
    setManifestAttribute("Main-Class", dotted);
}

void JarWriter::setClassPath(std::string_view class_path) { setManifestAttribute("Class-Path", class_path); }

Status JarWriter::addEntry(std::string_view path, std::vector<u8> data) {
    if (!validPath(path)) {
        return Error{"jar: invalid entry name '" + std::string(path) + "'"};
    }
    if (path == ManifestPath) {
        return Error{"jar: META-INF/MANIFEST.MF is written by the jar writer; set manifest attributes instead"};
    }
    // One less than the 16-bit entry count can hold, because the manifest is an entry too.
    if (entries.size() >= 65534) {
        return Error{"jar: more than 65535 entries (ZIP64 is not supported)"};
    }
    if (!entries.emplace(std::string(path), std::move(data)).second) {
        return Error{"jar: duplicate entry '" + std::string(path) + "'"};
    }
    return Status();
}

Status JarWriter::addClass(std::string_view internal_name, std::vector<u8> class_bytes) {
    return addEntry(std::string(internal_name) + ".class", std::move(class_bytes));
}

std::string JarWriter::manifest() const {
    // Ends `text` with CR LF, splitting it if it is too long. The limit of 72 bytes counts the space that starts a
    // continuation line but not the line ending. A cut moves back to the first byte of a UTF-8 sequence.
    auto line = [](std::string text) {
        std::string out;
        size_t limit = 72;
        while (text.size() > limit) {
            size_t cut = limit;
            while (cut > 0 && (static_cast<u8>(text[cut]) & 0xC0) == 0x80) {
                cut--;
            }
            out += text.substr(0, cut) + "\r\n";
            text = " " + text.substr(cut);
            limit = 72;
        }
        return out + text + "\r\n";
    };
    std::string m = line("Manifest-Version: 1.0");
    for (const auto &[n, v] : manifest_attrs) {
        if (n != "Manifest-Version") {
            m += line(n + ": " + v);
        }
    }
    return m + "\r\n";
}

Result<std::vector<u8>> JarWriter::build() const {
    std::string man = manifest();
    std::vector<std::pair<const std::string *, const std::vector<u8> *>> order;
    std::vector<u8> manifest_bytes(man.begin(), man.end());
    std::string manifest_name = ManifestPath;
    order.emplace_back(&manifest_name, &manifest_bytes);
    for (const auto &[path, data] : entries) {
        order.emplace_back(&path, &data);
    }

    std::vector<u8> out;
    std::vector<u8> central; // Appended to `out` after the last entry.
    for (const auto &[path_ptr, data_ptr] : order) {
        const std::string &path = *path_ptr;
        const std::vector<u8> &data = *data_ptr;
        // The limit is not 0xFFFFFFFF, because in a size or offset field that value announces ZIP64.
        if (data.size() > 0xFFFFFFFEu || out.size() > 0xFFFFFFFEu) {
            return Error{"jar: archive exceeds 4 GiB (ZIP64 is not supported)"};
        }
        u32 crc = crc32(data.data(), data.size());
        u32 size = static_cast<u32>(data.size());
        u32 local_offset = static_cast<u32>(out.size());
        u16 flags = isAscii(path) ? 0 : 0x0800; // Bit 11: the name is UTF-8.

        le4(out, 0x04034b50); // Local header signature.
        le2(out, 10); // Version needed: 1.0 (stored).
        le2(out, flags);
        le2(out, 0); // Method: stored.
        le2(out, DosTime);
        le2(out, DosDate);
        le4(out, crc);
        le4(out, size);
        le4(out, size);
        le2(out, static_cast<u32>(path.size()));
        le2(out, 0); // Extra field length.
        out.insert(out.end(), path.begin(), path.end());
        out.insert(out.end(), data.begin(), data.end());

        le4(central, 0x02014b50); // Central directory header signature.
        le2(central, 20); // Version made by: MS-DOS, 2.0.
        le2(central, 10);
        le2(central, flags);
        le2(central, 0);
        le2(central, DosTime);
        le2(central, DosDate);
        le4(central, crc);
        le4(central, size);
        le4(central, size);
        le2(central, static_cast<u32>(path.size()));
        le2(central, 0); // Extra field length.
        le2(central, 0); // Comment length.
        le2(central, 0); // Disk number start.
        le2(central, 0); // Internal attributes.
        le4(central, 0); // External attributes.
        le4(central, local_offset);
        central.insert(central.end(), path.begin(), path.end());
    }
    if (out.size() + central.size() > 0xFFFFFFFEu) {
        return Error{"jar: archive exceeds 4 GiB (ZIP64 is not supported)"};
    }
    u32 central_offset = static_cast<u32>(out.size());
    out.insert(out.end(), central.begin(), central.end());
    le4(out, 0x06054b50); // End record signature.
    le2(out, 0); // This disk.
    le2(out, 0); // Disk with the central directory.
    le2(out, static_cast<u32>(order.size()));
    le2(out, static_cast<u32>(order.size()));
    le4(out, static_cast<u32>(central.size()));
    le4(out, central_offset);
    le2(out, 0); // Comment length.
    return out;
}

namespace {

/// Reads the 16-bit little-endian number at offset `at` of `b`. Both bytes must be inside `b`, which is not checked.
u32 rd2(const std::vector<u8> &b, size_t at) { return static_cast<u32>(b[at]) | (static_cast<u32>(b[at + 1]) << 8); }

/// Reads the 32-bit little-endian number at offset `at` of `b`. All four bytes must be inside `b`, which is not
/// checked.
u32 rd4(const std::vector<u8> &b, size_t at) { return rd2(b, at) | (rd2(b, at + 2) << 16); }

} // namespace

Result<std::vector<JarEntry>> readStoredJar(const std::string &path) {
    std::vector<u8> b;
    {
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            return Error{"cannot open " + path};
        }
        b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        if (f.bad()) {
            return Error{"cannot read " + path};
        }
    }
    auto bad = [&](const std::string &why) { return Error{path + ": " + why}; };
    // The end record is 22 bytes and a comment of at most 65,535 bytes. The comment could contain the signature, so the
    // record's comment length must also reach exactly to the end of the file.
    if (b.size() < 22) {
        return bad("not a jar (too short)");
    }
    size_t eocd = std::string::npos;
    size_t lowest = b.size() >= 22 + 65535 ? b.size() - 22 - 65535 : 0;
    for (size_t at = b.size() - 22 + 1; at-- > lowest;) {
        if (rd4(b, at) == 0x06054b50 && at + 22 + rd2(b, at + 20) == b.size()) {
            eocd = at;
            break;
        }
    }
    if (eocd == std::string::npos) {
        return bad("not a jar (no end of central directory)");
    }
    if (rd2(b, eocd + 4) != 0 || rd2(b, eocd + 6) != 0 || rd2(b, eocd + 8) != rd2(b, eocd + 10)) {
        return bad("multi-disk archives are not supported");
    }
    u32 count = rd2(b, eocd + 10);
    size_t cd = rd4(b, eocd + 16);
    if (count == 0xFFFF || cd == 0xFFFFFFFFu || cd > eocd) {
        return bad("ZIP64 or malformed central directory");
    }
    std::vector<JarEntry> out;
    out.reserve(count);
    for (u32 i = 0; i < count; i++) {
        if (cd + 46 > eocd || rd4(b, cd) != 0x02014b50) {
            return bad("malformed central directory");
        }
        u32 flags = rd2(b, cd + 8);
        u32 method = rd2(b, cd + 10);
        u32 crc = rd4(b, cd + 16);
        u32 csize = rd4(b, cd + 20);
        u32 usize = rd4(b, cd + 24);
        u32 name_len = rd2(b, cd + 28);
        u32 extra_len = rd2(b, cd + 30);
        u32 comment_len = rd2(b, cd + 32);
        size_t local = rd4(b, cd + 42);
        if (cd + 46 + name_len > eocd) {
            return bad("malformed central directory");
        }
        std::string name(b.begin() + static_cast<std::ptrdiff_t>(cd + 46),
                         b.begin() + static_cast<std::ptrdiff_t>(cd + 46 + name_len));
        if (flags & 0x1) {
            return bad("entry " + name + " is encrypted");
        }
        if (method != 0 || csize != usize) {
            return bad("entry " + name + " is compressed; only stored jars can be bundled (jar --create --no-compress)");
        }
        if (local + 30 > b.size() || rd4(b, local) != 0x04034b50) {
            return bad("malformed local header of " + name);
        }
        // The lengths come from the local header, because its extra field may differ in length from the central one.
        size_t data = local + 30 + rd2(b, local + 26) + rd2(b, local + 28);
        if (data + usize > b.size()) {
            return bad("entry " + name + " is truncated");
        }
        JarEntry e;
        e.path = std::move(name);
        e.data.assign(b.begin() + static_cast<std::ptrdiff_t>(data),
                      b.begin() + static_cast<std::ptrdiff_t>(data + usize));
        if (crc32(e.data.data(), e.data.size()) != crc) {
            return bad("CRC-32 mismatch in entry " + e.path);
        }
        out.push_back(std::move(e));
        cd += 46 + name_len + extra_len + comment_len;
    }
    return out;
}

Status writeFileAtomically(const std::string &path, const std::vector<u8> &bytes) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path target(path);
    if (target.has_parent_path()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            return Error{"cannot create directory " + target.parent_path().string() + ": " + ec.message()};
        }
    }
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            return Error{"cannot open " + tmp + " for writing"};
        }
        f.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        f.close();
        if (!f) {
            return Error{"cannot write " + tmp};
        }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return Error{"cannot rename " + tmp + " to " + path};
    }
    return Status();
}

Status JarWriter::writeFile(const std::string &path) const {
    auto bytes = build();
    if (!bytes) {
        return bytes.error();
    }
    return writeFileAtomically(path, *bytes);
}

Status JarWriter::writeToDirectory(const std::string &dir) const {
    std::string man = manifest();
    if (Status s = writeFileAtomically(dir + "/" + ManifestPath, std::vector<u8>(man.begin(), man.end())); !s) {
        return s;
    }
    for (const auto &[path, data] : entries) {
        if (Status s = writeFileAtomically(dir + "/" + path, data); !s) {
            return s;
        }
    }
    return Status();
}

} // namespace eco::jvm
