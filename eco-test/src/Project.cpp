//===- Project.cpp - The user's elm.json and the generated tests project ----===//

#include "Project.hpp"

#include "JsonWrite.hpp"
#include "json/JsonTape.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

namespace Elm::EcoTest {

namespace fs = std::filesystem;
using JsonTape::Document;
using JsonTape::kNone;
using JsonTape::Node;
using JsonTape::Type;

namespace {

/// Adds the members of the object at `index` to `out`, which maps their names to their text. Returns false if `index`
/// is `kNone` or not an object, or if a member is not a string. The members that are strings are added even then.
bool readStringMap(const Document& doc, uint32_t index, std::map<std::string, std::string>& out) {
    if (index == kNone || doc.at(index).type != Type::Object) {
        return false;
    }
    bool ok = true;
    doc.forEachMember(doc.at(index), [&](const std::string& key, uint32_t value) {
        if (doc.at(value).type != Type::String) {
            ok = false;
            return;
        }
        out[key] = doc.at(value).text;
    });
    return ok;
}

/// Sets `out` to the text of the member `name` of the object `obj`. Returns false, leaving `out` unchanged, if there is
/// no such member or it is not a string.
bool readString(const Document& doc, const Node& obj, const char* name, std::string& out) {
    const uint32_t index = doc.member(obj, name);
    if (index == kNone || doc.at(index).type != Type::String) {
        return false;
    }
    out = doc.at(index).text;
    return true;
}

/// Writes the member `key`, whose value is an object that maps each package in `pins` to its version.
void writePins(JsonWriter& w, const char* key, const std::map<std::string, std::string>& pins) {
    w.key(key).beginObject();
    for (const auto& [name, version] : pins) {
        w.key(name).string(version);
    }
    w.end();
}

/// Returns the text of an application's `elm.json` with the given source directories, Elm version and ordinary
/// dependencies, and no test dependencies. It is indented by four spaces and ends in a newline.
std::string writeAppElmJson(const std::vector<std::string>& sourceDirectories, const std::string& elmVersion,
                            const std::map<std::string, std::string>& direct,
                            const std::map<std::string, std::string>& indirect) {
    std::string text;
    JsonWriter w(text, 4);
    w.beginObject();
    w.key("type").string("application");
    w.key("source-directories").beginArray();
    for (const std::string& dir : sourceDirectories) {
        w.string(dir);
    }
    w.end();
    w.key("elm-version").string(elmVersion);
    w.key("dependencies").beginObject();
    writePins(w, "direct", direct);
    writePins(w, "indirect", indirect);
    w.end();
    w.key("test-dependencies").beginObject();
    writePins(w, "direct", {});
    writePins(w, "indirect", {});
    w.end();
    w.end();
    text.push_back('\n');
    return text;
}

/// Returns `path` with `.` and `..` resolved in its text, as far as that is possible. The file system is not consulted.
/// The result can end in a slash.
fs::path normal(const fs::path& path) {
    return path.lexically_normal();
}

} // namespace

// ========== Versions ==========

std::optional<Version> Version::parse(const std::string& text) {
    Version v;
    int* parts[3] = {&v.major, &v.minor, &v.patch};
    size_t pos = 0;
    for (int i = 0; i < 3; ++i) {
        if (pos >= text.size() || text[pos] < '0' || text[pos] > '9') {
            return std::nullopt;
        }
        long value = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            value = value * 10 + (text[pos] - '0');
            if (value > 1000000) {
                return std::nullopt;
            }
            ++pos;
        }
        *parts[i] = static_cast<int>(value);
        if (i < 2) {
            if (pos >= text.size() || text[pos] != '.') {
                return std::nullopt;
            }
            ++pos;
        }
    }
    if (pos != text.size()) {
        return std::nullopt;
    }
    return v;
}

std::string Version::toString() const {
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

std::optional<Range> Range::parse(const std::string& text) {
    std::istringstream in(text);
    std::string lower, op1, v, op2, upper;
    if (!(in >> lower >> op1 >> v >> op2 >> upper) || v != "v") {
        return std::nullopt;
    }
    std::string rest;
    if (in >> rest) {
        return std::nullopt;
    }
    const std::optional<Version> lo = Version::parse(lower);
    const std::optional<Version> hi = Version::parse(upper);
    if (!lo || !hi || (op1 != "<=" && op1 != "<") || (op2 != "<=" && op2 != "<")) {
        return std::nullopt;
    }
    Range range;
    range.lower = *lo;
    range.lowerInclusive = op1 == "<=";
    range.upper = *hi;
    range.upperInclusive = op2 == "<=";
    return range;
}

bool Range::contains(const Version& version) const {
    const bool aboveLower = lowerInclusive ? lower <= version : lower < version;
    const bool belowUpper = upperInclusive ? version <= upper : version < upper;
    return aboveLower && belowUpper;
}

// ========== elm.json ==========

bool parseElmJson(const std::string& text, ElmJson& out, std::string& error) {
    Document doc;
    if (!doc.parse(text.data(), text.size(), error)) {
        error = "elm.json is not valid JSON: " + error;
        return false;
    }
    const Node& root = doc.root();
    if (root.type != Type::Object) {
        error = "elm.json is not a JSON object";
        return false;
    }
    std::string type;
    if (!readString(doc, root, "type", type)) {
        error = "elm.json has no \"type\" field";
        return false;
    }
    out = ElmJson{};
    readString(doc, root, "elm-version", out.elmVersion);
    if (type == "application") {
        out.kind = ElmJson::Kind::Application;
        const uint32_t dirs = doc.member(root, "source-directories");
        if (dirs == kNone || doc.at(dirs).type != Type::Array) {
            error = "elm.json has no \"source-directories\" list";
            return false;
        }
        for (uint32_t c = doc.at(dirs).first; c != kNone; c = doc.at(c).next) {
            if (doc.at(c).type != Type::String) {
                error = "elm.json's \"source-directories\" holds something that is not a string";
                return false;
            }
            out.sourceDirectories.push_back(doc.at(c).text);
        }
        const uint32_t deps = doc.member(root, "dependencies");
        const uint32_t testDeps = doc.member(root, "test-dependencies");
        if (deps == kNone || doc.at(deps).type != Type::Object || testDeps == kNone ||
            doc.at(testDeps).type != Type::Object) {
            error = "elm.json has no \"dependencies\" or \"test-dependencies\" object";
            return false;
        }
        if (!readStringMap(doc, doc.member(doc.at(deps), "direct"), out.direct) ||
            !readStringMap(doc, doc.member(doc.at(deps), "indirect"), out.indirect) ||
            !readStringMap(doc, doc.member(doc.at(testDeps), "direct"), out.testDirect) ||
            !readStringMap(doc, doc.member(doc.at(testDeps), "indirect"), out.testIndirect)) {
            error = "elm.json's dependencies are not \"direct\" and \"indirect\" objects of versions";
            return false;
        }
        return true;
    }
    if (type == "package") {
        out.kind = ElmJson::Kind::Package;
        out.sourceDirectories = {"src"};
        readString(doc, root, "name", out.name);
        readString(doc, root, "version", out.version);
        if (!readStringMap(doc, doc.member(root, "dependencies"), out.packageDependencies) ||
            !readStringMap(doc, doc.member(root, "test-dependencies"), out.packageTestDependencies)) {
            error = "elm.json's \"dependencies\" and \"test-dependencies\" are not objects of ranges";
            return false;
        }
        return true;
    }
    error = "elm.json's \"type\" is neither \"application\" nor \"package\"";
    return false;
}

std::optional<fs::path> findProjectRoot(const fs::path& start) {
    std::error_code ec;
    fs::path dir = fs::absolute(start, ec);
    if (ec) {
        return std::nullopt;
    }
    dir = normal(dir);
    for (;;) {
        if (fs::is_regular_file(dir / "elm.json", ec)) {
            return dir;
        }
        const fs::path parent = dir.parent_path();
        if (parent == dir || parent.empty()) {
            return std::nullopt;
        }
        dir = parent;
    }
}

fs::path generatedRootFor(const fs::path& root) {
    return root / "elm-stuff" / "eco-test";
}

std::vector<fs::path> testSourceDirectories(const ElmJson& project, const fs::path& root, bool hasTestsDir) {
    std::vector<fs::path> dirs;
    for (const std::string& dir : project.sourceDirectories) {
        dirs.push_back(normal(root / dir));
    }
    const fs::path tests = normal(root / "tests");
    if (hasTestsDir && std::find(dirs.begin(), dirs.end(), tests) == dirs.end()) {
        dirs.push_back(tests);
    }
    return dirs;
}

std::vector<std::string> generatedSourceDirectories(const ElmJson& project, const fs::path& root,
                                                    const fs::path& genRoot, bool hasTestsDir) {
    std::vector<std::string> out;
    for (const fs::path& dir : testSourceDirectories(project, root, hasTestsDir)) {
        out.push_back(dir.lexically_relative(normal(genRoot)).generic_string());
    }
    out.push_back("src");
    return out;
}

// ========== Checks ==========

bool checkTestFramework(const std::string& version, std::string& error) {
    if (version.empty()) {
        error = std::string("elm-explorations/test is not among the project's dependencies.\n") +
                "Try running `eco-test init` first.";
        return false;
    }
    const std::optional<Version> v = Version::parse(version);
    const Range supported{Version{2, 0, 0}, true, Version{3, 0, 0}, false};
    if (!v || !supported.contains(*v)) {
        error = "elm-explorations/test " + version +
                " is not supported: eco-test needs a version in 2.0.0 <= v < 3.0.0.";
        return false;
    }
    return true;
}

std::string pinnedVersion(const ElmJson& app, const std::string& name) {
    for (const auto* set : {&app.direct, &app.indirect, &app.testDirect, &app.testIndirect}) {
        const auto it = set->find(name);
        if (it != set->end()) {
            return it->second;
        }
    }
    return "";
}

bool checkRequired(const ElmJson& app, const std::vector<std::string>& required, std::string& error) {
    std::vector<std::string> missing;
    for (const std::string& name : required) {
        if (name != kEcoTestPackage && pinnedVersion(app, name).empty()) {
            missing.push_back(name);
        }
    }
    if (missing.empty()) {
        return true;
    }
    error = "the eco/test package needs these packages, which the tests' dependencies do not include:";
    for (const std::string& name : missing) {
        error += "\n    " + name;
    }
    return false;
}

// ========== Generated elm.json ==========

std::string generatedAppElmJson(const ElmJson& project, const std::vector<std::string>& sourceDirectories,
                                const std::string& ecoTestVersion) {
    std::map<std::string, std::string> direct = project.direct;
    for (const auto& [name, version] : project.testDirect) {
        direct.emplace(name, version);
    }
    direct[kEcoTestPackage] = ecoTestVersion;
    std::map<std::string, std::string> indirect;
    for (const auto* set : {&project.indirect, &project.testIndirect}) {
        for (const auto& [name, version] : *set) {
            if (direct.find(name) == direct.end()) {
                indirect.emplace(name, version);
            }
        }
    }
    return writeAppElmJson(sourceDirectories, project.elmVersion.empty() ? "0.19.1" : project.elmVersion, direct,
                           indirect);
}

std::string scratchElmJson() {
    return writeAppElmJson({"src"}, "0.19.1", {{"elm/core", "1.0.5"}, {"elm/json", "1.1.3"}}, {});
}

bool checkPins(const ElmJson& package, const ElmJson& solved, std::string& error) {
    std::vector<std::string> problems;
    for (const auto* set : {&package.packageDependencies, &package.packageTestDependencies}) {
        for (const auto& [name, rangeText] : *set) {
            const std::optional<Range> range = Range::parse(rangeText);
            const std::string pinned = pinnedVersion(solved, name);
            const std::optional<Version> version = Version::parse(pinned);
            if (!range) {
                problems.push_back(name + ": the range \"" + rangeText + "\" cannot be read");
            } else if (!version) {
                problems.push_back(name + " " + rangeText + ": eco install did not add it");
            } else if (!range->contains(*version)) {
                problems.push_back(name + " " + rangeText + ": eco install chose " + pinned);
            }
        }
    }
    if (problems.empty()) {
        return true;
    }
    error = "eco-test could not choose versions inside the package's ranges (it installs each dependency with "
            "`eco install` in turn, newest first, and does not solve the ranges jointly):";
    for (const std::string& problem : problems) {
        error += "\n    " + problem;
    }
    return false;
}

std::string generatedPackageElmJson(const ElmJson& solved, const std::vector<std::string>& sourceDirectories,
                                    const std::string& ecoTestVersion) {
    ElmJson merged = solved;
    merged.elmVersion = "0.19.1";
    return generatedAppElmJson(merged, sourceDirectories, ecoTestVersion);
}

// ========== Files ==========

std::optional<std::string> readTextFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream text;
    text << in.rdbuf();
    if (in.bad()) {
        return std::nullopt;
    }
    return text.str();
}

bool writeIfChanged(const fs::path& path, const std::string& text, bool& changed, std::string& error) {
    changed = false;
    if (const std::optional<std::string> existing = readTextFile(path); existing && *existing == text) {
        return true;
    }
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
        error = "cannot create " + path.parent_path().string() + ": " + ec.message();
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) {
        error = "cannot write " + path.string();
        return false;
    }
    changed = true;
    return true;
}

} // namespace Elm::EcoTest
