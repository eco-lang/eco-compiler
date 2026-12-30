//===- ExternalSort.cpp - The console's `-v` listing, sorted on disk --------===//
//
// The sort is an external merge sort. Entries are collected until their estimated size reaches the cap or the records
// end, sorted in memory, and written to a file of their own, called a *run*. The runs are then merged: each is read
// from the front, and the smallest of their first entries is printed and replaced by the next one of the same run,
// until all are used up. If the cap is never reached, no run is written and the sorted entries are printed directly.
//
//===----------------------------------------------------------------------===//

#include "ExternalSort.hpp"

#include "json/JsonTape.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <queue>
#include <system_error>

namespace Elm::EcoTest {

namespace fs = std::filesystem;

int compareListing(const ListingEntry& a, const ListingEntry& b) {
    const std::size_t n = std::min(a.path.size(), b.path.size());
    for (std::size_t i = 0; i < n; ++i) {
        const bool leafA = i + 1 == a.path.size();
        const bool leafB = i + 1 == b.path.size();
        if (leafA != leafB) {
            return leafA ? -1 : 1;  // A path that ends here is a test of this level, the other is in a group.
        }
        const int c = compareUtf16(a.path[i], b.path[i]);
        if (c != 0) {
            return c;
        }
        if (leafA) {
            return 0;
        }
    }
    return 0;
}

std::string formatListing(const std::vector<ListingEntry>& entries, std::vector<std::string>& open, bool color) {
    std::string out;
    for (const ListingEntry& e : entries) {
        if (e.path.empty()) {
            continue;
        }
        const std::size_t groups = e.path.size() - 1;
        std::size_t common = 0;
        while (common < open.size() && common < groups && open[common] == e.path[common]) {
            ++common;
        }
        open.resize(common);
        for (std::size_t g = common; g < groups; ++g) {
            out.append(2 * g, ' ');
            out += "↓ " + e.path[g] + "\n";
            open.push_back(e.path[g]);
        }
        std::string line(2 * groups, ' ');
        line += (e.passed ? "✓ PASSED: " : "✗ FAILED: ") + e.path.back() + "\n";
        if (!e.passed && color) {
            out += std::string(Ansi::kRed) + line + std::string(Ansi::kColorOff);
        } else {
            out += line;
        }
    }
    return out;
}

namespace {

/// Estimates the bytes of memory that `e` takes while it waits to be sorted. The capacity that vectors and strings have
/// beyond their size is not counted.
std::size_t entryCost(const ListingEntry& e) {
    std::size_t bytes = sizeof(ListingEntry) + 16;
    for (const std::string& s : e.path) {
        bytes += sizeof(std::string) + s.size() + 1;
    }
    return bytes;
}

/// Appends `e` to the run file `f`, which must be open for writing. Returns false if that fails. The file is buffered,
/// so a failure may also show only when it is closed.
///
/// An entry is a byte for `passed`, the number of labels, and each label as its length and its bytes. The numbers have
/// 32 bits and the machine's own byte order, because `writeListing` reads its runs back itself.
bool writeEntry(std::FILE* f, const ListingEntry& e) {
    const unsigned char passed = e.passed ? 1 : 0;
    const uint32_t n = static_cast<uint32_t>(e.path.size());
    bool ok = std::fwrite(&passed, 1, 1, f) == 1 && std::fwrite(&n, sizeof n, 1, f) == 1;
    for (const std::string& s : e.path) {
        const uint32_t len = static_cast<uint32_t>(s.size());
        ok = ok && std::fwrite(&len, sizeof len, 1, f) == 1 && std::fwrite(s.data(), 1, s.size(), f) == s.size();
    }
    return ok;
}

/// Reads the next entry of the run file `f`, which must be open for reading, into `e`. Returns false at the end of the
/// file, and also if the entry is cut short or cannot be read. `e` may then hold part of an entry.
bool readEntry(std::FILE* f, ListingEntry& e) {
    unsigned char passed = 0;
    uint32_t n = 0;
    if (std::fread(&passed, 1, 1, f) != 1 || std::fread(&n, sizeof n, 1, f) != 1) {
        return false;
    }
    e.passed = passed != 0;
    e.path.assign(n, std::string());
    for (std::string& s : e.path) {
        uint32_t len = 0;
        if (std::fread(&len, sizeof len, 1, f) != 1) {
            return false;
        }
        s.resize(len);
        if (len != 0 && std::fread(s.data(), 1, len, f) != len) {
            return false;
        }
    }
    return true;
}

/// Parses `line`, a line of the records file, into `e`, with the labels turned round to be outermost first.
///
/// Returns false, and leaves `e` alone, if the line is not a JSON object with an array `labels`. `error` then says
/// why, except that it is left as it was if the line is valid JSON but not an object. A `status` that is missing
/// counts as not passed, and a label that is not a string as empty.
bool parseRecordLine(const std::string& line, ListingEntry& e, std::string& error) {
    JsonTape::Document doc;
    if (!doc.parse(line.data(), line.size(), error) || doc.root().type != JsonTape::Type::Object) {
        return false;
    }
    const uint32_t labels = doc.member(doc.root(), "labels");
    const uint32_t status = doc.member(doc.root(), "status");
    if (labels == JsonTape::kNone || doc.at(labels).type != JsonTape::Type::Array) {
        error = "a record without labels";
        return false;
    }
    e.path.clear();
    for (uint32_t c = doc.at(labels).first; c != JsonTape::kNone; c = doc.at(c).next) {
        e.path.push_back(doc.at(c).text);
    }
    std::reverse(e.path.begin(), e.path.end());
    e.passed = status != JsonTape::kNone && doc.at(status).text == "pass";
    return true;
}

/// A run that is being merged, and the place reached in it.
struct RunCursor {
    /// The run, open for reading, or null if it has not been opened. `writeListing` opens and closes it.
    std::FILE* file = nullptr;
    ListingEntry head;  ///< The next entry to print. It means nothing once the run is used up.
};

} // namespace

bool writeListing(const fs::path& recordsFile, const fs::path& tmpDir, bool color, OutputSink& out,
                  std::string& error, std::size_t memoryCap) {
    std::ifstream in(recordsFile, std::ios::binary);
    std::vector<ListingEntry> chunk;
    std::size_t chunkBytes = 0;
    std::vector<fs::path> runs;
    auto sortChunk = [&] {
        std::stable_sort(chunk.begin(), chunk.end(),
                         [](const ListingEntry& a, const ListingEntry& b) { return compareListing(a, b) < 0; });
    };
    // Writes the chunk to a new run and empties it. Returns false with `error` set if that fails.
    auto spill = [&]() -> bool {
        sortChunk();
        const fs::path path = tmpDir / ("listing-run-" + std::to_string(runs.size()));
        std::FILE* f = std::fopen(path.string().c_str(), "wb");
        if (!f) {
            error = "cannot create " + path.string();
            return false;
        }
        bool ok = true;
        for (const ListingEntry& e : chunk) {
            ok = ok && writeEntry(f, e);
        }
        ok = std::fclose(f) == 0 && ok;
        if (!ok) {
            error = "cannot write " + path.string();
            return false;
        }
        runs.push_back(path);
        chunk.clear();
        chunkBytes = 0;
        return true;
    };

    std::string line;
    while (in && std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        ListingEntry e;
        std::string parseError;
        if (!parseRecordLine(line, e, parseError)) {
            error = recordsFile.string() + ": " + parseError;
            return false;
        }
        chunkBytes += entryCost(e);
        chunk.push_back(std::move(e));
        if (chunkBytes >= memoryCap && !spill()) {
            return false;
        }
    }

    std::vector<std::string> open;
    if (runs.empty()) {
        sortChunk();
        out.write(formatListing(chunk, open, color));
        return true;
    }
    if (!chunk.empty() && !spill()) {
        return false;
    }

    // A priority queue gives its greatest element first, so the comparison is reversed to get the smallest head. Ties
    // go to the earlier run, which keeps records with the same labels in the order of the file.
    std::vector<RunCursor> cursors(runs.size());
    auto greater = [&](std::size_t x, std::size_t y) {
        const int c = compareListing(cursors[x].head, cursors[y].head);
        return c != 0 ? c > 0 : x > y;
    };
    std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(greater)> heap(greater);
    bool ok = true;
    for (std::size_t i = 0; i < runs.size(); ++i) {
        cursors[i].file = std::fopen(runs[i].string().c_str(), "rb");
        if (!cursors[i].file) {
            error = "cannot read " + runs[i].string();
            ok = false;
            break;
        }
        if (readEntry(cursors[i].file, cursors[i].head)) {
            heap.push(i);
        }
    }
    std::vector<ListingEntry> one(1);
    while (ok && !heap.empty()) {
        const std::size_t i = heap.top();
        heap.pop();
        one[0] = std::move(cursors[i].head);
        out.write(formatListing(one, open, color));
        if (readEntry(cursors[i].file, cursors[i].head)) {
            heap.push(i);
        }
    }
    for (RunCursor& c : cursors) {
        if (c.file) {
            std::fclose(c.file);
        }
    }
    for (const fs::path& p : runs) {
        std::error_code ec;
        fs::remove(p, ec);
    }
    return ok;
}

} // namespace Elm::EcoTest
