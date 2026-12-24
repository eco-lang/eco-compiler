//===- Discover.cpp - Test files, module names and the exposed tests -------===//

#include "Discover.hpp"

#include "json/JsonTape.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <system_error>

namespace Elm::EcoTest {

namespace fs = std::filesystem;
using JsonTape::Document;
using JsonTape::kNone;
using JsonTape::Type;

namespace {

/// Returns whether `text` contains a character that makes it a glob: `*`, `?` or `[`.
bool hasGlobChar(const std::string& text) {
    return text.find_first_of("*?[") != std::string::npos;
}

/// Returns whether `path` has the extension `.elm`. The file system is not asked, so it may be a directory or not
/// exist.
bool isElmFile(const fs::path& path) {
    return path.extension() == ".elm";
}

/// The options of the recursive walks. They enter linked directories, because a project may link its test folders into
/// place, and pass over directories that they may not read. Any other error in listing a directory ends the walk.
constexpr fs::directory_options kWalk =
    fs::directory_options::skip_permission_denied | fs::directory_options::follow_directory_symlink;

/// Adds the `.elm` files at any depth under `dir` to `out`, as lexically normal paths.
///
/// Directories named `elm-stuff` are not entered, but `dir` itself may have that name. An error other than a refused
/// permission ends the walk, and the files found until then are kept.
void addElmFilesUnder(const fs::path& dir, std::set<fs::path>& out) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, kWalk, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec) && it->path().filename() == "elm-stuff") {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec) && isElmFile(it->path())) {
            out.insert(it->path().lexically_normal());
        }
    }
}

/// Adds to `out` the `.elm` files whose path is `dir` followed by components that match `parts` from `index` on. The
/// paths are lexically normal.
///
/// `index` may be `parts.size()`: nothing is left to match, and `dir` itself is added if it is an `.elm` file. What
/// cannot be listed is left out, and an error in the middle of a listing ends that listing.
void expandGlob(const fs::path& dir, const std::vector<std::string>& parts, size_t index, std::set<fs::path>& out) {
    std::error_code ec;
    if (index == parts.size()) {
        if (fs::is_regular_file(dir, ec) && isElmFile(dir)) {
            out.insert(dir.lexically_normal());
        }
        return;
    }
    const std::string& part = parts[index];
    if (part == "**") {
        // Zero directories, then each directory below.
        expandGlob(dir, parts, index + 1, out);
        for (fs::recursive_directory_iterator it(dir, kWalk, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec)) {
                expandGlob(it->path(), parts, index + 1, out);
            }
        }
        return;
    }
    if (!hasGlobChar(part)) {
        expandGlob(dir / part, parts, index + 1, out);
        return;
    }
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (globComponentMatches(part, it->path().filename().string())) {
            expandGlob(it->path(), parts, index + 1, out);
        }
    }
}

/// Returns whether `name` can be one part of a module name here: an ASCII capital letter, then ASCII letters, digits
/// and `_`.
bool validModulePart(const std::string& name) {
    if (name.empty() || name[0] < 'A' || name[0] > 'Z') {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
}

/// Returns whether `file` is below `dir` at any depth, by comparing the paths alone. Both must be absolute and
/// lexically normal.
///
/// If `dir` ends in a separator and is not a root directory, the answer is false for a file directly in it, because the
/// empty last component uses up the file's name. `dir` must not be `file` itself with a separator added, which would
/// step past the end of `file`.
bool holds(const fs::path& dir, const fs::path& file) {
    auto d = dir.begin();
    auto f = file.begin();
    for (; d != dir.end(); ++d, ++f) {
        if (d->empty()) {
            continue;  // What a trailing separator leaves. The loop still steps `f`.
        }
        if (f == file.end() || *d != *f) {
            return false;
        }
    }
    return f != file.end();
}

} // namespace

// ========== Globs ==========

bool globComponentMatches(const std::string& pattern, const std::string& name) {
    // `starP` is the last `*` seen, and `starN` is the place in `name` from which the pattern after that `*` is being
    // tried. On a mismatch that `*` takes one more byte and matching resumes after it. Earlier stars need no second
    // try: the last one can take whatever they would.
    size_t p = 0;
    size_t n = 0;
    size_t starP = std::string::npos;
    size_t starN = 0;
    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            starP = p++;
            starN = n;
            continue;
        }
        if (p < pattern.size() && pattern[p] == '?') {
            ++p;
            ++n;
            continue;
        }
        if (p < pattern.size() && pattern[p] == '[') {
            size_t q = p + 1;
            bool negate = false;
            if (q < pattern.size() && (pattern[q] == '!' || pattern[q] == '^')) {
                negate = true;
                ++q;
            }
            bool matched = false;
            bool first = true;
            while (q < pattern.size() && (first || pattern[q] != ']')) {
                first = false;
                if (q + 2 < pattern.size() && pattern[q + 1] == '-' && pattern[q + 2] != ']') {
                    if (pattern[q] <= name[n] && name[n] <= pattern[q + 2]) {
                        matched = true;
                    }
                    q += 3;
                } else {
                    if (pattern[q] == name[n]) {
                        matched = true;
                    }
                    ++q;
                }
            }
            if (q < pattern.size() && matched != negate) {
                p = q + 1;
                ++n;
                continue;
            }
        } else if (p < pattern.size() && pattern[p] == name[n]) {
            ++p;
            ++n;
            continue;
        }
        if (starP != std::string::npos) {
            p = starP + 1;
            n = ++starN;
            continue;
        }
        return false;
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

// ========== Test files ==========

bool moduleNameFor(const fs::path& file, const std::vector<fs::path>& sourceDirs, std::string& out,
                   std::string& error) {
    const fs::path* best = nullptr;
    size_t bestDepth = 0;
    for (const fs::path& dir : sourceDirs) {
        const fs::path normalDir = dir.lexically_normal();
        if (holds(normalDir, file)) {
            const size_t depth = static_cast<size_t>(std::distance(normalDir.begin(), normalDir.end()));
            if (best == nullptr || depth > bestDepth) {
                best = &dir;
                bestDepth = depth;
            }
        }
    }
    if (best == nullptr) {
        error = "The file " + file.string() + " is not in a source directory of the tests (the project's " +
                "source directories and tests/).";
        return false;
    }
    const fs::path relative = file.lexically_relative(best->lexically_normal());
    std::string name;
    for (auto it = relative.begin(); it != relative.end(); ++it) {
        std::string part = it->string();
        if (std::next(it) == relative.end()) {
            part = it->stem().string();
        }
        if (!validModulePart(part)) {
            error = "The file " + file.string() + " cannot hold an Elm module: \"" + part +
                    "\" is not a module name part (relative to " + best->string() + ").";
            return false;
        }
        name += (name.empty() ? "" : ".") + part;
    }
    out = name;
    return true;
}

bool checkDistinctModules(const std::vector<TestFile>& files, std::string& error) {
    std::map<std::string, fs::path> seen;
    for (const TestFile& file : files) {
        const auto [it, inserted] = seen.emplace(file.moduleName, file.path);
        if (!inserted) {
            error = "Two test files claim the module " + file.moduleName + ":\n    " + it->second.string() +
                    "\n    " + file.path.string();
            return false;
        }
    }
    return true;
}

bool collectTestFiles(const fs::path& root, const fs::path& cwd, const std::vector<fs::path>& sourceDirs,
                      const std::vector<std::string>& args, std::vector<TestFile>& out, std::string& error) {
    std::set<fs::path> found;
    std::error_code ec;
    if (args.empty()) {
        const fs::path tests = root / "tests";
        if (fs::is_directory(tests, ec)) {
            addElmFilesUnder(tests, found);
        }
        if (found.empty()) {
            error = "No file was found in your tests/ directory. You can create one with:\n\n    eco-test init";
            return false;
        }
    } else {
        for (const std::string& arg : args) {
            const fs::path given = fs::path(arg).is_absolute() ? fs::path(arg) : cwd / arg;
            if (!hasGlobChar(arg)) {
                if (fs::is_directory(given, ec)) {
                    addElmFilesUnder(given, found);
                } else if (fs::is_regular_file(given, ec)) {
                    if (!isElmFile(given)) {
                        error = "The file " + arg + " is not an Elm file (.elm).";
                        return false;
                    }
                    found.insert(given.lexically_normal());
                }
                continue;
            }
            // Split from the file system's root, so a glob character in `cwd` counts as one too.
            const fs::path pattern = given.lexically_normal();
            fs::path base = pattern.root_path();
            std::vector<std::string> parts;
            for (const fs::path& part : pattern.relative_path()) {
                if (!part.empty()) {
                    parts.push_back(part.string());
                }
            }
            expandGlob(base, parts, 0, found);
        }
        if (found.empty()) {
            std::string joined;
            for (const std::string& arg : args) {
                joined += (joined.empty() ? "" : " ") + arg;
            }
            error = "No file was found matching your pattern: " + joined;
            return false;
        }
    }
    out.clear();
    for (const fs::path& path : found) {
        TestFile file;
        file.path = path;
        if (!moduleNameFor(path, sourceDirs, file.moduleName, error)) {
            return false;
        }
        out.push_back(std::move(file));
    }
    return checkDistinctModules(out, error);
}

// ========== exposed.json ==========

bool classifyExposed(const std::string& json, std::vector<ExposedTest>& out, std::string& error) {
    Document doc;
    if (!doc.parse(json.data(), json.size(), error)) {
        error = "exposed.json is not valid JSON: " + error;
        return false;
    }
    const auto& root = doc.root();
    const uint32_t versionIndex = root.type == Type::Object ? doc.member(root, "version") : kNone;
    if (versionIndex == kNone || doc.at(versionIndex).type != Type::Int) {
        error = "exposed.json has no version number";
        return false;
    }
    const int64_t version = doc.at(versionIndex).integer;
    if (version != kExposedTypesVersion) {
        error = "exposed.json is version " + std::to_string(version) + ", and this eco-test reads version " +
                std::to_string(kExposedTypesVersion) + ": eco and eco-test do not match";
        return false;
    }
    const uint32_t modules = doc.member(root, "modules");
    if (modules == kNone || doc.at(modules).type != Type::Array) {
        error = "exposed.json has no \"modules\" list";
        return false;
    }
    out.clear();
    for (uint32_t m = doc.at(modules).first; m != kNone; m = doc.at(m).next) {
        const uint32_t moduleName = doc.at(m).type == Type::Object ? doc.member(doc.at(m), "name") : kNone;
        const uint32_t values = doc.at(m).type == Type::Object ? doc.member(doc.at(m), "values") : kNone;
        if (moduleName == kNone || doc.at(moduleName).type != Type::String || values == kNone ||
            doc.at(values).type != Type::Array) {
            error = "exposed.json has a module without a \"name\" or \"values\"";
            return false;
        }
        for (uint32_t v = doc.at(values).first; v != kNone; v = doc.at(v).next) {
            const uint32_t name = doc.at(v).type == Type::Object ? doc.member(doc.at(v), "name") : kNone;
            const uint32_t head = doc.at(v).type == Type::Object ? doc.member(doc.at(v), "head") : kNone;
            if (name == kNone || doc.at(name).type != Type::String || head == kNone ||
                doc.at(head).type != Type::Array) {
                error = "exposed.json has a value without a \"name\" or \"head\" in module " +
                        doc.at(moduleName).text;
                return false;
            }
            bool plain = false;
            bool indexed = false;
            for (uint32_t h = doc.at(head).first; h != kNone; h = doc.at(h).next) {
                if (doc.at(h).type != Type::Object) {
                    continue;
                }
                // Returns the text of a member of this `head` entry, or "" if it is missing or not a string.
                auto field = [&](const char* key) -> std::string {
                    const uint32_t i = doc.member(doc.at(h), key);
                    return i != kNone && doc.at(i).type == Type::String ? doc.at(i).text : std::string();
                };
                const std::string ref = field("package") + ":" + field("module") + "." + field("name");
                if (ref == "elm-explorations/test:Test.Test" || ref == "elm-explorations/test:Test.Internal.Test") {
                    plain = true;
                } else if (ref == "eco/test:Test.Indexed.IndexedSuite") {
                    indexed = true;
                }
            }
            if (plain || indexed) {
                ExposedTest test;
                test.kind = indexed ? ExposedTest::Kind::Indexed : ExposedTest::Kind::Plain;
                test.moduleName = doc.at(moduleName).text;
                test.name = doc.at(name).text;
                out.push_back(std::move(test));
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const ExposedTest& a, const ExposedTest& b) {
        return a.moduleName != b.moduleName ? a.moduleName < b.moduleName : a.name < b.name;
    });
    return true;
}

} // namespace Elm::EcoTest
