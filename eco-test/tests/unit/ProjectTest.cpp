//===- ProjectTest.cpp - elm.json reading and the generated tests project ----===//
//
// eco-test builds a project's tests in a second Elm application, whose `elm.json` it generates from the project's own.
// A wrong version or source directory in that file could show only later, as an error from the compiler about a file
// the user did not write. These tests check the reading of an `elm.json` and the generating of the new one, declared in
// `Project.hpp`, and the JSON writer that lays it out, declared in `JsonWrite.hpp`.
//
// The fixture is three `elm.json` texts: an application, a package, and an application with a version for each of the
// package's dependencies. Paths such as `/p` are only computed on, and no test reads or writes a file.
//
// What the tests establish, in the order they appear:
//   - Versions and ranges are read, compared and refused as expected, for a handful of texts of each.
//   - Reading the application gives the expected kind, number of source directories and Elm version. The versions of
//     two packages are found among its dependencies, and none is found for a package it does not list.
//   - Three faulty `elm.json` texts are refused. The message is checked for two of them.
//   - The generated `elm.json` of the application is exactly the expected text.
//   - A project that already lists `tests` as a source directory does not get it twice.
//   - Versions 2.0.0 and 2.2.1 of elm-explorations/test are accepted; 1.2.2, 3.0.0, no version and a text that is not a
//     version are refused.
//   - A package that eco/test needs and the project lacks is named in the error.
//   - Reading the package gives the expected kind, name, version, source directories and test dependency, the versions
//     chosen for it pass the check against the ranges that were read, and its generated `elm.json` has the expected
//     kind, Elm version, number of dependencies and version of eco/test.
//   - A chosen version outside its range, a dependency with no chosen version, and an unreadable range are each
//     reported.
//   - The scratch application, from which a package's versions are worked out, starts with two fixed dependencies.
//   - The JSON writer gives the expected text in the compact and the indented layout, and for a string with escapes.
//
// Among what is not tested: finding a project's root, reading and writing files, running `eco install`, which version
// counts when two sets of dependencies disagree about a package, and a source directory written with a slash at its
// end.
//
//===----------------------------------------------------------------------===//

#include "JsonWrite.hpp"
#include "Project.hpp"
#include "UnitTest.hpp"

using namespace Elm::EcoTest;
namespace fs = std::filesystem;

namespace {

/// The `elm.json` of an application with two source directories.
///
/// Its four sets of dependencies are all in use. elm/html is both a direct dependency and an indirect test dependency,
/// at the same version, so a merge of the sets has a repeated package to deal with.
const char* const kApp = R"({
    "type": "application",
    "source-directories": [
        "src",
        "lib/shared"
    ],
    "elm-version": "0.19.1",
    "dependencies": {
        "direct": {
            "elm/core": "1.0.5",
            "elm/html": "1.0.0"
        },
        "indirect": {
            "elm/json": "1.1.3",
            "elm/virtual-dom": "1.0.3"
        }
    },
    "test-dependencies": {
        "direct": {
            "elm-explorations/test": "2.2.1"
        },
        "indirect": {
            "elm/bytes": "1.0.8",
            "elm/random": "1.0.0",
            "elm/html": "1.0.0"
        }
    }
}
)";

/// The `elm.json` of a package with two dependencies and one test dependency, each given as a range.
const char* const kPackage = R"({
    "type": "package",
    "name": "someone/thing",
    "summary": "A thing",
    "license": "BSD-3-Clause",
    "version": "1.2.3",
    "exposed-modules": [ "Thing" ],
    "elm-version": "0.19.0 <= v < 0.20.0",
    "dependencies": {
        "elm/core": "1.0.0 <= v < 2.0.0",
        "elm/json": "1.0.0 <= v < 2.0.0"
    },
    "test-dependencies": {
        "elm-explorations/test": "2.0.0 <= v < 3.0.0"
    }
})";

/// The `elm.json` of an application that stands for the scratch application of `kPackage` once its dependencies are
/// installed. It has a version inside the range of each of them, and four indirect dependencies.
const char* const kSolved = R"({
    "type": "application",
    "source-directories": [ "src" ],
    "elm-version": "0.19.1",
    "dependencies": {
        "direct": {
            "elm/core": "1.0.5",
            "elm/json": "1.1.3",
            "elm-explorations/test": "2.2.1"
        },
        "indirect": {
            "elm/bytes": "1.0.8",
            "elm/html": "1.0.0",
            "elm/random": "1.0.0",
            "elm/virtual-dom": "1.0.3"
        }
    },
    "test-dependencies": { "direct": {}, "indirect": {} }
})";

/// Returns `text` read as an `elm.json`. If it cannot be read, records a failed check and returns whatever was filled
/// in before the error, so the calling test carries on.
ElmJson parsed(const std::string& text) {
    ElmJson json;
    std::string error;
    if (!parseElmJson(text, json, error)) {
        ::Elm::EcoTest::Unit::reportFailure(__FILE__, __LINE__, "parse failed: " + error);
    }
    return json;
}

/// The packages the tests give to `checkRequired` as those that eco/test depends on. The list is written out here, not
/// read from eco/test's own `elm.json`.
const std::vector<std::string> kEcoTestDeps = {"elm/core", "elm/json", "elm/random", "elm-explorations/test"};

} // namespace

/// Checks that a version needs three numbers and nothing after them, that 1.10.0 is above 1.9.9, and that a range
/// counts a bound with `<=` and not one with `<`, at either end. A range whose variable is not `v`, and a lone version,
/// are refused as ranges.
ECO_UNIT_TEST("project/versions-and-ranges") {
    const Version v100{1, 0, 0};
    const Version v105{1, 0, 5};
    const Version v199{1, 9, 9};
    const Version v1100{1, 10, 0};
    const Version v200{2, 0, 0};
    const Version v099{0, 9, 9};
    ECO_CHECK(Version::parse("1.0.5") == v105);
    ECO_CHECK(!Version::parse("1.0"));
    ECO_CHECK(!Version::parse("1.0.5x"));
    ECO_CHECK(!Version::parse("a.b.c"));
    ECO_CHECK_EQ(v1100.toString(), std::string("1.10.0"));
    ECO_CHECK(v1100 > v199);
    const std::optional<Range> r = Range::parse("1.0.0 <= v < 2.0.0");
    ECO_CHECK(r.has_value());
    ECO_CHECK(r->contains(v100));
    ECO_CHECK(r->contains(v199));
    ECO_CHECK(!r->contains(v200));
    ECO_CHECK(!r->contains(v099));
    const std::optional<Range> closed = Range::parse("1.0.0 < v <= 2.0.0");
    ECO_CHECK(closed && !closed->contains(v100) && closed->contains(v200));
    ECO_CHECK(!Range::parse("1.0.0 <= x < 2.0.0"));
    ECO_CHECK(!Range::parse("1.0.0"));
}

/// Checks the kind, the number of source directories and the Elm version, and looks up three packages: a direct test
/// dependency, an indirect dependency, and one that is not listed, for which the version is empty.
ECO_UNIT_TEST("project/parse-application") {
    const ElmJson app = parsed(kApp);
    ECO_CHECK(app.kind == ElmJson::Kind::Application);
    ECO_CHECK_EQ(app.sourceDirectories.size(), size_t(2));
    ECO_CHECK_EQ(app.elmVersion, std::string("0.19.1"));
    ECO_CHECK_EQ(pinnedVersion(app, "elm-explorations/test"), std::string("2.2.1"));
    ECO_CHECK_EQ(pinnedVersion(app, "elm/json"), std::string("1.1.3"));
    ECO_CHECK_EQ(pinnedVersion(app, "elm/url"), std::string(""));
}

/// Checks that malformed JSON, an unknown `type`, and an application without dependencies are refused. The message is
/// not checked for the unknown `type`.
ECO_UNIT_TEST("project/parse-errors") {
    ElmJson json;
    std::string error;
    ECO_CHECK(!parseElmJson("{", json, error));
    ECO_CHECK(error.find("not valid JSON") != std::string::npos);
    ECO_CHECK(!parseElmJson("{\"type\":\"thing\"}", json, error));
    ECO_CHECK(!parseElmJson("{\"type\":\"application\",\"source-directories\":[]}", json, error));
    ECO_CHECK(error.find("dependencies") != std::string::npos);
}

/// Checks the generated root, the source directories with and without a `tests` directory, that `kApp` has every
/// package eco/test needs, and the whole generated text. In that text the test dependencies are merged into the
/// ordinary ones, and elm/html, listed twice in `kApp`, is only a direct dependency. Read back, the text gives four
/// direct and four indirect dependencies.
ECO_UNIT_TEST("project/application-elm-json") {
    const ElmJson app = parsed(kApp);
    const fs::path root = "/p";
    const fs::path gen = generatedRootFor(root);
    ECO_CHECK_EQ(gen.generic_string(), std::string("/p/elm-stuff/eco-test"));
    const std::vector<std::string> dirs = generatedSourceDirectories(app, root, gen, true);
    ECO_CHECK(dirs == (std::vector<std::string>{"../../src", "../../lib/shared", "../../tests", "src"}));
    ECO_CHECK(generatedSourceDirectories(app, root, gen, false) ==
              (std::vector<std::string>{"../../src", "../../lib/shared", "src"}));
    std::string error;
    ECO_CHECK(checkRequired(app, kEcoTestDeps, error));
    const std::string text = generatedAppElmJson(app, dirs, "1.0.0");
    const char* const expected = R"({
    "type": "application",
    "source-directories": [
        "../../src",
        "../../lib/shared",
        "../../tests",
        "src"
    ],
    "elm-version": "0.19.1",
    "dependencies": {
        "direct": {
            "eco/test": "1.0.0",
            "elm-explorations/test": "2.2.1",
            "elm/core": "1.0.5",
            "elm/html": "1.0.0"
        },
        "indirect": {
            "elm/bytes": "1.0.8",
            "elm/json": "1.1.3",
            "elm/random": "1.0.0",
            "elm/virtual-dom": "1.0.3"
        }
    },
    "test-dependencies": {
        "direct": {},
        "indirect": {}
    }
}
)";
    ECO_CHECK_EQ(text, std::string(expected));
    const ElmJson back = parsed(text);
    ECO_CHECK_EQ(back.direct.size(), size_t(4));
    ECO_CHECK_EQ(back.indirect.size(), size_t(4));
}

/// Checks an application that lists `src` and `tests`, with the functions told that the `tests` directory exists. The
/// list for the generated `elm.json` is compared whole. Of the list of directories a test module may be in, only the
/// length is checked.
ECO_UNIT_TEST("project/tests-directory-not-repeated") {
    ElmJson app = parsed(kApp);
    app.sourceDirectories = {"src", "tests"};
    const std::vector<std::string> dirs = generatedSourceDirectories(app, "/p", "/p/elm-stuff/eco-test", true);
    ECO_CHECK(dirs == (std::vector<std::string>{"../../src", "../../tests", "src"}));
    ECO_CHECK_EQ(testSourceDirectories(app, "/p", true).size(), size_t(2));
}

/// Checks which versions of elm-explorations/test are supported. The message must suggest `eco-test init` when there is
/// no version, and give the supported range for 3.0.0. It is not checked for 1.2.2 and for `two`.
ECO_UNIT_TEST("project/test-framework-checks") {
    std::string error;
    ECO_CHECK(checkTestFramework("2.2.1", error));
    ECO_CHECK(checkTestFramework("2.0.0", error));
    ECO_CHECK(!checkTestFramework("", error));
    ECO_CHECK(error.find("eco-test init") != std::string::npos);
    ECO_CHECK(!checkTestFramework("3.0.0", error));
    ECO_CHECK(error.find("2.0.0 <= v < 3.0.0") != std::string::npos);
    ECO_CHECK(!checkTestFramework("1.2.2", error));
    ECO_CHECK(!checkTestFramework("two", error));
}

/// Checks that the error names elm/random, which is taken out of the application, and not elm/json, which is still
/// there.
ECO_UNIT_TEST("project/missing-required-package") {
    ElmJson app = parsed(kApp);
    app.testIndirect.erase("elm/random");
    std::string error;
    ECO_CHECK(!checkRequired(app, kEcoTestDeps, error));
    ECO_CHECK(error.find("elm/random") != std::string::npos);
    ECO_CHECK(error.find("elm/json") == std::string::npos);
}

/// Checks the kind, name, version, source directories and test dependency that reading `kPackage` gives, that
/// `checkPins` accepts the versions in `kSolved`, the list of source directories for the generated `elm.json`, and
/// parts of that file. Whether the package's ordinary dependencies were read is not checked: `checkPins` looks only at
/// those that were. The list is compared whole before the file is generated from it, and is not looked at in the file.
/// The file is read back rather than compared as text: its kind, its Elm version, the number of its dependencies and
/// the version of eco/test are checked, and there must be no test dependencies.
ECO_UNIT_TEST("project/package-elm-json") {
    const ElmJson pkg = parsed(kPackage);
    ECO_CHECK(pkg.kind == ElmJson::Kind::Package);
    ECO_CHECK_EQ(pkg.name, std::string("someone/thing"));
    ECO_CHECK_EQ(pkg.version, std::string("1.2.3"));
    ECO_CHECK(pkg.sourceDirectories == (std::vector<std::string>{"src"}));
    ECO_CHECK_EQ(pkg.packageTestDependencies.at("elm-explorations/test"), std::string("2.0.0 <= v < 3.0.0"));
    const ElmJson solved = parsed(kSolved);
    std::string error;
    ECO_CHECK(checkPins(pkg, solved, error));
    const std::vector<std::string> dirs = generatedSourceDirectories(pkg, "/q", "/q/elm-stuff/eco-test", true);
    ECO_CHECK(dirs == (std::vector<std::string>{"../../src", "../../tests", "src"}));
    const ElmJson generated = parsed(generatedPackageElmJson(solved, dirs, "1.0.0"));
    ECO_CHECK(generated.kind == ElmJson::Kind::Application);
    ECO_CHECK_EQ(generated.elmVersion, std::string("0.19.1"));
    ECO_CHECK_EQ(generated.direct.size(), size_t(4));
    ECO_CHECK_EQ(generated.direct.at("eco/test"), std::string("1.0.0"));
    ECO_CHECK_EQ(generated.indirect.size(), size_t(4));
    ECO_CHECK(generated.testDirect.empty() && generated.testIndirect.empty());
}

/// Checks the message for three dependencies altered or added in the package: a range that excludes the version in
/// `kSolved`, a package `kSolved` does not have, and a range that cannot be read.
ECO_UNIT_TEST("project/package-pins-outside-ranges") {
    ElmJson pkg = parsed(kPackage);
    pkg.packageDependencies["elm/json"] = "1.0.0 <= v < 1.1.0";
    pkg.packageDependencies["elm/url"] = "1.0.0 <= v < 2.0.0";
    pkg.packageDependencies["elm/time"] = "nonsense";
    std::string error;
    ECO_CHECK(!checkPins(pkg, parsed(kSolved), error));
    ECO_CHECK(error.find("elm/json 1.0.0 <= v < 1.1.0: eco install chose 1.1.3") != std::string::npos);
    ECO_CHECK(error.find("elm/url 1.0.0 <= v < 2.0.0: eco install did not add it") != std::string::npos);
    ECO_CHECK(error.find("elm/time: the range \"nonsense\" cannot be read") != std::string::npos);
}

/// Checks that the scratch application starts with exactly elm/core 1.0.5 and elm/json 1.1.3 as direct dependencies.
/// Its indirect dependencies are not looked at.
ECO_UNIT_TEST("project/scratch-elm-json") {
    const ElmJson scratch = parsed(scratchElmJson());
    ECO_CHECK(scratch.kind == ElmJson::Kind::Application);
    ECO_CHECK_EQ(scratch.direct.size(), size_t(2));
    ECO_CHECK_EQ(scratch.direct.at("elm/core"), std::string("1.0.5"));
    ECO_CHECK_EQ(scratch.direct.at("elm/json"), std::string("1.1.3"));
}

/// Checks one compact value that uses each kind of token, one value indented by two spaces, and one quoted string.
///
/// The compact value includes empty containers and the largest unsigned 64-bit integer. The quoted string holds a
/// backslash, four control characters with short escapes, a letter outside ASCII, which is copied, and a lone surrogate
/// encoded as three bytes, which becomes a `\ud800` escape.
ECO_UNIT_TEST("json-write/layouts") {
    std::string compact;
    JsonWriter c(compact);
    c.beginObject().key("a").integer(-1).key("b").beginArray().string("x\"y\n\x01").boolean(true).null().end();
    c.key("c").beginObject().end().key("d").beginArray().end().key("e").unsignedInteger(18446744073709551615ull);
    c.key("f").raw("1.5").end();
    ECO_CHECK(c.finished());
    ECO_CHECK_EQ(compact,
                 std::string(R"({"a":-1,"b":["x\"y\n\u0001",true,null],"c":{},"d":[],"e":18446744073709551615,"f":1.5})"));
    std::string pretty;
    JsonWriter p(pretty, 2);
    p.beginArray().integer(1).beginObject().key("k").string("v").end().end();
    ECO_CHECK_EQ(pretty, std::string("[\n  1,\n  {\n    \"k\": \"v\"\n  }\n]"));
    std::string quoted;
    JsonWriter::quote("\\\t\b\f\r é \xED\xA0\x80", quoted);
    ECO_CHECK_EQ(quoted, std::string("\"\\\\\\t\\b\\f\\r é \\ud800\""));
}
