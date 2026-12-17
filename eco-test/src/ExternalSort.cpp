//===- ExternalSort.cpp - The console's `-v` listing, sorted on disk --------===//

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
            return leafA ? -1 : 1;  // A test before the groups of its level.
        }
        const int c = compareUtf16(a.path[i], b.path[i]);
        if (c != 0) {
            return c;
        }
        if (leafA) {
            return 0;  // The same test name twice at one level (only with duplicate names): either order.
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

// The memory an entry is charged for while a chunk is sorted.
std::size_t entryCost(const ListingEntry& e) {
    std::size_t bytes = sizeof(ListingEntry) + 16;
    for (const std::string& s : e.path) {
        bytes += sizeof(std::string) + s.size() + 1;
    }
    return bytes;
}

// Appends `e` to a run file.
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

// Reads the next entry of a run file; false at its end.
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

// Parses one records.jsonl line into an entry. Returns false when the line is not a record.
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
    std::reverse(e.path.begin(), e.path.end());  // Innermost first in the record; outermost first here.
    e.passed = status != JsonTape::kNone && doc.at(status).text == "pass";
    return true;
}

/**
 * A run file being merged.
 */
struct RunCursor {
    std::FILE* file = nullptr;  // The run.
    ListingEntry head;          // Its next entry.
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

    // A missing records file means no record was written: an empty listing.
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

    // The k-way merge: the smallest head first; ties go to the earlier run, which keeps the sort stable.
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
