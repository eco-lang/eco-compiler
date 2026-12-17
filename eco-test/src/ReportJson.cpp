//===- ReportJson.cpp - elm-test-runner's Json reporter ----------------------===//
//
// elm-test-runner 6.0.0 `Reporter/Json.elm`, NDJSON with every number written as a string: `runStart`, one
// `testCompleted` line per result (the worker's text; a crash record written here), and `runComplete`. An invalid
// run, or one with no test, prints only `runComplete`. Strings are escaped as `JSON.stringify` escapes them.
//
//===----------------------------------------------------------------------===//

#include "JsonWrite.hpp"
#include "Report.hpp"
#include "ReportFactories.hpp"

namespace Elm::EcoTest {

namespace {

/**
 * The json reporter.
 */
class JsonReporter final : public Reporter {
public:
    explicit JsonReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override {
        std::string line;
        JsonWriter w(line);
        w.beginObject();
        w.key("event").string("runStart");
        w.key("testCount").string(std::to_string(info.testCount));
        w.key("initialSeed").string(std::to_string(info.seed));
        w.key("fuzzRuns").string(std::to_string(info.fuzz));
        w.key("globs").beginArray();
        for (const std::string& g : info.globs) {
            w.string(g);
        }
        w.end();
        w.key("paths").beginArray();
        for (const std::string& p : info.paths) {
            w.string(p);
        }
        w.end();
        w.end();
        out_.write(line + "\n");
    }

    void result(std::string_view text) override { out_.write(text); }

    void crash(const CrashReport& crash) override {
        std::string line;
        JsonWriter w(line);
        w.beginObject();
        w.key("event").string("testCompleted");
        w.key("status").string("fail");
        w.key("labels").beginArray();
        for (std::size_t i = crash.labels.size(); i-- > 0;) {
            w.string(crash.labels[i]);
        }
        w.end();
        w.key("failures").beginArray();
        w.beginObject();
        w.key("given").null();
        w.key("message").string(crash.description);
        w.key("reason").beginObject();
        w.key("type").string("Custom");
        w.key("data").string(crash.description);
        w.end();
        w.end();
        w.end();
        // As elm-test-rs reports a test that threw: a failed test with no distribution (found by the compat corpus,
        // eco-test/tests/compat/crash).
        w.key("distributionReports").beginArray();
        w.beginObject().key("type").string("NoDistribution").key("data").null().end();
        w.end();
        w.key("duration").string(jsNumberToString(crash.durationMs));
        w.end();
        out_.write(line + "\n");
    }

    bool end(const RunTotals& t) override {
        std::string line;
        JsonWriter w(line);
        w.beginObject();
        w.key("event").string("runComplete");
        w.key("passed").string(std::to_string(t.passed));
        w.key("failed").string(std::to_string(t.failed));
        w.key("duration").string(jsNumberToString(t.durationMs));
        w.key("autoFail");
        if (t.invalid) {
            w.string(*t.invalid);
        } else if (t.kind == RunKind::Only) {
            w.string("Test.only was used");
        } else if (t.kind == RunKind::Skipping) {
            w.string("Test.skip was used");
        } else {
            w.null();
        }
        w.end();
        out_.write(line + "\n");
        return true;
    }

private:
    OutputSink& out_;  // Where the report goes.
};

} // namespace

std::unique_ptr<Reporter> makeJsonReporter(OutputSink& out) { return std::make_unique<JsonReporter>(out); }

} // namespace Elm::EcoTest
