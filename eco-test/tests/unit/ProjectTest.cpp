//===- ProjectTest.cpp - elm.json reading and the generated tests project ----===//
//
// Design 4 (plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md): the generated elm.json of an
// application and of a package, the elm-explorations/test checks (missing, too new, too old), the checks of a
// package's pins against its ranges, eco/test's required packages, and the JSON writer's layout.
//
//===----------------------------------------------------------------------===//

#include "JsonWrite.hpp"
#include "Project.hpp"
#include "UnitTest.hpp"

using namespace Elm::EcoTest;
namespace fs = std::filesystem;

namespace {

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

// The pins a scratch application ends with after installing kPackage's dependencies.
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

ElmJson parsed(const std::string& text) {
    ElmJson json;
    std::string error;
    if (!parseElmJson(text, json, error)) {
        ::Elm::EcoTest::Unit::reportFailure(__FILE__, __LINE__, "parse failed: " + error);
    }
    return json;
}

const std::vector<std::string> kEcoTestDeps = {"elm/core", "elm/json", "elm/random", "elm-explorations/test"};

} // namespace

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

ECO_UNIT_TEST("project/parse-application") {
    const ElmJson app = parsed(kApp);
    ECO_CHECK(app.kind == ElmJson::Kind::Application);
    ECO_CHECK_EQ(app.sourceDirectories.size(), size_t(2));
    ECO_CHECK_EQ(app.elmVersion, std::string("0.19.1"));
    ECO_CHECK_EQ(pinnedVersion(app, "elm-explorations/test"), std::string("2.2.1"));
    ECO_CHECK_EQ(pinnedVersion(app, "elm/json"), std::string("1.1.3"));
    ECO_CHECK_EQ(pinnedVersion(app, "elm/url"), std::string(""));
}

ECO_UNIT_TEST("project/parse-errors") {
    ElmJson json;
    std::string error;
    ECO_CHECK(!parseElmJson("{", json, error));
    ECO_CHECK(error.find("not valid JSON") != std::string::npos);
    ECO_CHECK(!parseElmJson("{\"type\":\"thing\"}", json, error));
    ECO_CHECK(!parseElmJson("{\"type\":\"application\",\"source-directories\":[]}", json, error));
    ECO_CHECK(error.find("dependencies") != std::string::npos);
}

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
    // The generated text reads back as the same pins.
    const ElmJson back = parsed(text);
    ECO_CHECK_EQ(back.direct.size(), size_t(4));
    ECO_CHECK_EQ(back.indirect.size(), size_t(4));
}

ECO_UNIT_TEST("project/tests-directory-not-repeated") {
    ElmJson app = parsed(kApp);
    app.sourceDirectories = {"src", "tests"};
    const std::vector<std::string> dirs = generatedSourceDirectories(app, "/p", "/p/elm-stuff/eco-test", true);
    ECO_CHECK(dirs == (std::vector<std::string>{"../../src", "../../tests", "src"}));
    ECO_CHECK_EQ(testSourceDirectories(app, "/p", true).size(), size_t(2));
}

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

ECO_UNIT_TEST("project/missing-required-package") {
    ElmJson app = parsed(kApp);
    app.testIndirect.erase("elm/random");
    std::string error;
    ECO_CHECK(!checkRequired(app, kEcoTestDeps, error));
    ECO_CHECK(error.find("elm/random") != std::string::npos);
    ECO_CHECK(error.find("elm/json") == std::string::npos);
}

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

ECO_UNIT_TEST("project/scratch-elm-json") {
    const ElmJson scratch = parsed(scratchElmJson());
    ECO_CHECK(scratch.kind == ElmJson::Kind::Application);
    ECO_CHECK_EQ(scratch.direct.size(), size_t(2));
    ECO_CHECK_EQ(scratch.direct.at("elm/core"), std::string("1.0.5"));
    ECO_CHECK_EQ(scratch.direct.at("elm/json"), std::string("1.1.3"));
}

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
