// Regression tests for builder-group bugs reproduced through the real `eco` CLI
// (compiler/bin/index.js, run against the built build/compiler/build-xhr/bin/guida.js).
// Each test pins a bug that is now fixed. Each is also pinned by
// a unit elm-test under compiler/tests/ (named in the test's comment).
// `eco diff` tests use a throwaway local package server (GUIDA_REGISTRY) and a throwaway HOME.
// Run: node --test test/scripts/cli-builder.test.js
"use strict";
const test = require("node:test");
const assert = require("node:assert");
const fs = require("fs");
const http = require("http");
const os = require("os");
const path = require("path");
const { spawn } = require("child_process");

const ECO = path.resolve(__dirname, "../../compiler/bin/index.js");
const APP_ELM_JSON = path.resolve(__dirname, "../elm/elm.json");
const MAIN = 'module Main exposing (main)\n\nimport Html\n\n\nmain =\n    Html.text "hi"\n';

function tmpdir() {
  return fs.mkdtempSync(path.join(os.tmpdir(), "eco-cli-builder-"));
}
function project(files, elmJson) {
  const dir = tmpdir();
  fs.writeFileSync(path.join(dir, "elm.json"), elmJson || fs.readFileSync(APP_ELM_JSON, "utf8"));
  for (const [rel, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true });
    fs.writeFileSync(path.join(dir, rel), text);
  }
  return dir;
}
// Async spawn so an in-process HTTP server can answer while eco runs.
function eco(dir, args, { env, nodeArgs } = {}) {
  return new Promise((resolve) => {
    const p = spawn(process.execPath, [...(nodeArgs || []), ECO, ...args], {
      cwd: dir, env: { ...process.env, ...(env || {}) },
    });
    let out = "";
    p.stdout.on("data", (d) => (out += d));
    p.stderr.on("data", (d) => (out += d));
    const t = setTimeout(() => p.kill("SIGKILL"), 300000);
    p.on("close", (status) => {
      clearTimeout(t);
      resolve({ status, out: out.replace(/\x1b\[[0-9;]*m/g, "") });
    });
  });
}
function registry(routes) {
  return new Promise((resolve) => {
    const s = http.createServer((q, r) => {
      if (q.url in routes) r.end(routes[q.url]);
      else { r.statusCode = 404; r.end("not found"); }
    });
    s.listen(0, "127.0.0.1", () => resolve(s));
  });
}
async function ecoDiff(routes, pkg) {
  const s = await registry(routes);
  try {
    return await eco(tmpdir(), ["diff", pkg, "1.0.0", "2.0.0"], {
      env: { HOME: tmpdir(), GUIDA_REGISTRY: `http://127.0.0.1:${s.address().port}` },
    });
  } finally {
    s.close();
  }
}
const docsWithFoo = (args) => JSON.stringify([{ name: "M", comment: "", aliases: [], values: [], binops: [],
  unions: [{ name: "Foo", comment: "", args, cases: [] }] }]);
const PKG_ELM_JSON = (name, version) => JSON.stringify({
  type: "package", name, summary: "x", license: "BSD-3-Clause", version,
  "exposed-modules": ["M"], "elm-version": "0.19.0 <= v < 0.20.0",
  dependencies: { "elm/core": "1.0.0 <= v < 2.0.0" }, "test-dependencies": {},
}, null, 4);
const PKG_M = "module M exposing (x)\n\n{-| D\n\n@docs x\n-}\n\n{-| x -}\nx : Int\nx =\n    1\n";

// Bug 1: Builder.Deps.Diff rates an opaque type gaining a type parameter as PATCH; every
// annotation `Foo a` in user code breaks, so it is MAJOR. Unit: Builder/Deps/DiffTest.elm.
test("eco diff: opaque type gaining a parameter is MAJOR", async () => {
  const r = await ecoDiff({
    "/all-packages": JSON.stringify({ "zz/pkg": ["1.0.0", "2.0.0"] }),
    "/packages/zz/pkg/1.0.0/docs.json": docsWithFoo(["a"]),
    "/packages/zz/pkg/2.0.0/docs.json": docsWithFoo(["a", "b"]),
  }, "zz/pkg");
  assert.doesNotMatch(r.out, /No API changes detected/, r.out);
  assert.match(r.out, /MAJOR/, r.out);
});

// Bug 2: Builder.Generate/Exit.toGenerateReport says "This is likely a compiler bug" for the
// STAGE ARITY LIMIT, a program condition (one captured polymorphic local function specialised
// at 2197 types). Unit: Builder/Reporting/ExitTest.elm. --stack-size: the default node stack
// overflows in the compiler on this input (a separate problem).
test("STAGE ARITY LIMIT is not reported as a likely compiler bug", async () => {
  const b = ["1", '"a"', "1.5", "'c'", "()", "[ 1 ]", '[ "s" ]', "Just 1", "Nothing", "{ a = 1 }",
    "( 1, 1 )", "[ 1.5 ]", '{ b = "" }'];
  const calls = [];
  for (const x of b) for (const y of b) for (const z of b) calls.push(`Tuple.first (poly ( ${x}, ${y}, ${z} ))`);
  const wide = "module Wide exposing (main)\n\nimport Html\n\n\nmain =\n    Html.text (String.fromInt (g 1))\n\n\n" +
    "g v0 =\n    let\n        poly x =\n            ( v0, x )\n\n        f u =\n            List.sum\n" +
    "                [ u\n                , " + calls.join("\n                , ") + "\n                ]\n" +
    "    in\n    List.foldl (\\x acc -> f (x + acc)) 0 [ 1, 2, 3 ]\n";
  const dir = project({ "src/Wide.elm": wide });
  const r = await eco(dir, ["make", "src/Wide.elm", "--output=w.mlir"], { nodeArgs: ["--stack-size=7000"] });
  assert.match(r.out, /STAGE ARITY LIMIT/, r.out);
  assert.doesNotMatch(r.out, /compiler bug/, r.out);
});

// Bug 3: Builder.Reporting.Exit DP_Data puts the response body where its byte count belongs
// ("The response body contains QQQQQ bytes"). Unit: Builder/Reporting/ExitDocsDataTest.elm.
test("eco diff: undecodable docs.json report gives the body length", async () => {
  const r = await ecoDiff({
    "/all-packages": JSON.stringify({ "zz/bad": ["1.0.0", "2.0.0"] }),
    "/packages/zz/bad/1.0.0/docs.json": "QQQQQ",
    "/packages/zz/bad/2.0.0/docs.json": "QQQQQ",
  }, "zz/bad");
  assert.match(r.out, /PROBLEM LOADING DOCS/, r.out);
  assert.match(r.out, /contains\s+5\s+bytes/, r.out);
});

// Bug 4: Terminal.Make.parseOutput accepts a bare extension: --output=.js is taken as a native
// executable target and fails with NATIVE LOWERING ERROR (exit 0). Unit: Terminal/MakeTest.elm.
for (const ext of [".js", ".html", ".mlir"]) {
  test(`--output=${ext} is rejected, not treated as a native target`, async () => {
    const dir = project({ "src/Main.elm": MAIN });
    const r = await eco(dir, ["make", "src/Main.elm", `--output=${ext}`]);
    assert.doesNotMatch(r.out, /NATIVE LOWERING/, r.out);
    assert.notStrictEqual(r.status, 0, r.out);
  });
}

// Bug 5: Compiler.Json.Decode reports every parse error at the start (1:1): a missing colon
// in elm.json gets "EXPECTING A VALUE" with the caret under `{`. Unit: Compiler/Json/DecodeTest.elm.
test("malformed elm.json error points at the missing colon", async () => {
  const dir = project({ "src/Main.elm": MAIN }, '{"type" "application"}');
  const r = await eco(dir, ["make", "src/Main.elm", "--output=o.js"]);
  assert.notStrictEqual(r.status, 0, r.out);
  assert.doesNotMatch(r.out, /EXPECTING A VALUE/, r.out);
  assert.doesNotMatch(r.out, /1\| \{"type" "application"\}\n {3}\^/, r.out); // caret at column 1
});

// Bug 6: Compiler.Json.Encode writes control characters raw, so `make --docs` with a doc
// comment containing U+0001 / form feed writes invalid docs.json. Unit: Compiler/Json/EncodeTest.elm.
test("make --docs writes valid JSON for doc comments with control characters", async () => {
  const m = "module M exposing (x)\n\n{-| Doc with \x01 ctrl.\n\n@docs x\n-}\n\n{-| x\x0c ff -}\nx : Int\nx =\n    1\n";
  const dir = project({ "src/M.elm": m }, PKG_ELM_JSON("author/proj", "1.0.0"));
  const r = await eco(dir, ["make", "--docs=docs.json"]);
  assert.strictEqual(r.status, 0, r.out);
  assert.doesNotThrow(() => JSON.parse(fs.readFileSync(path.join(dir, "docs.json"), "utf8")));
});

// Bug 7a: Compiler.Elm.Package accepts an author ending in a dash ("author-/proj").
// Unit: Compiler/Elm/PackageTest.elm. ("author/proj-" is rejected: INVALID PACKAGE NAME.)
test("elm.json package name with author ending in a dash is rejected", async () => {
  const dir = project({ "src/M.elm": PKG_M }, PKG_ELM_JSON("author-/proj", "1.0.0"));
  const r = await eco(dir, ["make", "--docs=docs.json"]);
  assert.notStrictEqual(r.status, 0, r.out);
  assert.match(r.out, /INVALID PACKAGE NAME/, r.out);
});

// Bug 7b: Compiler.Elm.Version accepts an unbounded component ("1.0.99999999999999999999").
// Unit: Compiler/Elm/VersionTest.elm.
test("elm.json version with an over-long component is rejected", async () => {
  const dir = project({ "src/M.elm": PKG_M }, PKG_ELM_JSON("author/proj", "1.0.99999999999999999999"));
  const r = await eco(dir, ["make", "--docs=docs.json"]);
  assert.notStrictEqual(r.status, 0, r.out);
});

// Bug: Builder.Build crashed when a cached module's interface (`.eci`) in eco-stuff/ was missing or could
// not be decoded. `loadInterface` marks it Corrupted and the importing module (or outside root) comes back
// blocked with no error recorded, so `addInside` crashed with "Error from `Main` should have been reported
// already", a first outside root crashed with "seems like eco-stuff/ is corrupted", and a later outside root
// was silently left out of the output. Now the build compiles the module of the damaged file again (invariant
// BUILD_006) and succeeds. Found by plans/dead-code-report.md (Build.elm:3002, 3036).
const HELPER = "module Helper exposing (greeting)\n\n\ngreeting : String\ngreeting =\n    \"hi\"\n";
const mainUsing = (name, extra) => `module ${name} exposing (main)\n\nimport Helper\nimport Html\n\n\nmain =\n    Html.text (Helper.greeting${extra})\n`;
function findFiles(dir, base) {
  const found = [];
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, e.name);
    if (e.isDirectory()) found.push(...findFiles(p, base));
    else if (e.name === base) found.push(p);
  }
  return found;
}
// Builds src/Main.elm once, so that Helper is cached, then overwrites every cached Helper.eci with bytes
// that do not decode.
async function cacheThenCorruptHelper(files) {
  const dir = project({ "src/Helper.elm": HELPER, "src/Main.elm": mainUsing("Main", ""), ...files });
  const first = await eco(dir, ["make", "src/Main.elm", "--output=out.js"]);
  assert.strictEqual(first.status, 0, first.out);
  const ecis = findFiles(path.join(dir, "eco-stuff"), "Helper.eci");
  assert.ok(ecis.length > 0, "no cached Helper.eci under eco-stuff/");
  for (const eci of ecis) fs.writeFileSync(eci, "not an interface");
  return dir;
}
// Builds `paths` on the damaged cache and asks for the output of a build with no cache.
async function assertRepaired(dir, paths) {
  const out = path.join(dir, "out.js");
  fs.rmSync(out, { force: true });
  const warm = await eco(dir, ["make", ...paths, "--output=out.js"]);
  assert.strictEqual(warm.status, 0, warm.out);
  assert.doesNotMatch(warm.out, /CORRUPT CACHE/, warm.out);
  const js = fs.readFileSync(out);
  for (const eci of findFiles(path.join(dir, "eco-stuff"), "Helper.eci")) {
    assert.notStrictEqual(fs.readFileSync(eci, "utf8"), "not an interface", "Helper.eci is still the damaged one");
  }
  fs.rmSync(path.join(dir, "eco-stuff"), { recursive: true });
  const clean = await eco(dir, ["make", ...paths, "--output=out.js"]);
  assert.strictEqual(clean.status, 0, clean.out);
  assert.ok(js.equals(fs.readFileSync(out)), "not the output of a clean build");
}

test("a corrupted cached interface of an import is made again", async () => {
  const dir = await cacheThenCorruptHelper({});
  fs.writeFileSync(path.join(dir, "src/Main.elm"), mainUsing("Main", ' ++ "!"'));
  await assertRepaired(dir, ["src/Main.elm"]);
});

test("a corrupted cached interface of an outside root's import is made again", async () => {
  const dir = await cacheThenCorruptHelper({ "other/Outside.elm": mainUsing("Outside", "") });
  await assertRepaired(dir, ["other/Outside.elm"]);
});

test("a corrupted cached interface of a later outside root's import is made again", async () => {
  const dir = await cacheThenCorruptHelper({
    "src/Plain.elm": "module Plain exposing (main)\n\nimport Html\n\n\nmain =\n    Html.text \"plain\"\n",
    "other/Outside.elm": mainUsing("Outside", ""),
  });
  await assertRepaired(dir, ["src/Plain.elm", "other/Outside.elm"]);
});


// Fixed (plans/dead-code-report.md): Builder.Build.addInside (Build.elm, `RNotFound` arm). In an application
// that depends on elm/html, a root src/Html.elm is accepted by getRootInfoHelp as `LInside "Html"`,
// crawlSinglePath finds `Html` in the foreign modules too and gives SBadImport (Import.Ambiguous), and as no
// module imports the root no error carried it: the build crashed with "Error from `Html` should have been
// reported already". checkAmbiguousRoots now reports it as BP_RootNameAmbiguous.
test("a root module that a dependency also exposes is reported, not a crash", async () => {
    const dir = project({ "src/Html.elm": "module Html exposing (x)\n\n\nx : Int\nx =\n    1\n" });
    const r = await eco(dir, ["make", "src/Html.elm", "--output=out.js"]);
    assert.notStrictEqual(r.status, 0, r.out);
    assert.doesNotMatch(r.out, /should have been reported already|Eco\.Crash/, r.out);
    assert.match(r.out, /AMBIGUOUS MODULE NAME[\s\S]*elm\/html/, r.out);
  });
