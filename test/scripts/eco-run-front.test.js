// `eco run` through the Stage 1 compiler (plans/eco-run-jit-09-cli.md, "Tests"): everything up to
// the hand-over to eco-run, which the JavaScript `eco` refuses (its Eco.NativeDriver.runJit is a
// failing stub), and then the kept MLIR through eco-run itself.
//   - The hand-off file eco-stuff/<v>[/dev]/build/eco-run-<Root>-<pid>.mlir is written as bytecode,
//     in dev mode by default and in optimized mode with --optimize, and CANNOT RUN names it.
//   - Nothing of eco's own reaches stdout (the quiet style, M10).
//   - A compile error, a missing main and a refused Debug stop before any file is written.
//   - --help before the first -- is eco's; after it, it is the program's.
//   - Arguments that look meant for the program get the note about --.
//   - eco-run runs the kept file (when ECO_RUN_BIN names it; `full` always builds it).
// Each case builds in a fresh project under the system temporary directory. The package cache is
// ECO_HOME's, shared with the other suites.
// Run: cmake --build build --target run-eco-run-front-tests (`full` runs it), or
//      ECO_RUN_BIN=build/runtime/src/codegen/eco-run node --test test/scripts/eco-run-front.test.js
// ECO_RUN_FRONT_SKIP_E2E=1 skips the eco-run case when no eco-run is built; this test script is the
// only reader of that variable.
"use strict";
const test = require("node:test");
const assert = require("node:assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");

const ROOT = path.resolve(__dirname, "../..");
const ECO = path.join(ROOT, "compiler/bin/index.js");
const ECO_RUN_BIN = process.env.ECO_RUN_BIN || "";
const SKIP_E2E = process.env.ECO_RUN_FRONT_SKIP_E2E === "1";
const USAGE = "eco run <elm-file> [flags] [-- <program arguments>]";
const DIRS = [];

const ELM_JSON = {
  type: "application",
  "source-directories": ["src"],
  "elm-version": "0.19.1",
  dependencies: {
    direct: { "eco/system": "1.0.0", "elm/core": "1.0.5" },
    indirect: {
      "elm/bytes": "1.0.8", "elm/file": "1.0.5", "elm/http": "2.0.0", "elm/json": "1.1.3",
      "elm/time": "1.0.0", "elm/url": "1.0.0", "elm/virtual-dom": "1.0.3",
    },
  },
  "test-dependencies": { direct: {}, indirect: {} },
};

const SOURCES = {
  "Hello.elm": `module Hello exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\\env -> Stream.logLine "hello" env.stdout)
`,
  "DebugLog.elm": `module DebugLog exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\\env ->
            let
                _ =
                    Debug.log "debug-log" 1
            in
            Stream.logLine "hello" env.stdout
        )
`,
  "Broken.elm": `module Broken exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\\env -> Stream.logLine 1 env.stdout)
`,
  "NoMain.elm": `module NoMain exposing (value)


value : Int
value =
    1
`,
};

function clean(out) {
  return out.replace(/\x1b\[[0-9;]*m/g, "");
}

// A fresh project with every source of SOURCES; removed when the tests end.
function project(tag) {
  const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), `eco-run-front-${tag}-`)));
  DIRS.push(dir);
  fs.writeFileSync(path.join(dir, "elm.json"), JSON.stringify(ELM_JSON, null, 4));
  fs.mkdirSync(path.join(dir, "src"));
  for (const [name, text] of Object.entries(SOURCES)) fs.writeFileSync(path.join(dir, "src", name), text);
  return dir;
}

// Runs `eco <args>` (Stage 1) in `cwd`; every `run` that builds resolves eco/system from the tree
// (a --help before the first -- builds nothing).
function eco(cwd, args) {
  const sep = args.indexOf("--");
  const ownArgs = sep < 0 ? args : args.slice(0, sep);
  const full = args[0] === "run" && args.length > 1 && !ownArgs.includes("--help")
    ? [args[0], "--local-package=eco/system=" + path.join(ROOT, "system-kernel"), ...args.slice(1)]
    : args;
  const r = spawnSync(process.execPath, [ECO, ...full], {
    cwd, encoding: "utf8", timeout: 600000, maxBuffer: 1 << 26,
  });
  return { status: r.status, out: clean(r.stdout || ""), err: clean(r.stderr || "") };
}

// The hand-off files under the project's eco-stuff, as paths relative to the project.
function handOffFiles(dir) {
  const found = [];
  const walk = (d) => {
    if (!fs.existsSync(d)) return;
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) walk(p);
      else if (/^eco-run-.*\.mlir$/.test(e.name)) found.push(path.relative(dir, p));
    }
  };
  walk(path.join(dir, "eco-stuff"));
  return found;
}

// Asserts that `r` stopped at the hand-over: CANNOT RUN with the Stage 1 stub's text and the kept
// file, nothing on stdout, and exactly one hand-off file of `root`, matching `where` (a RegExp over
// the relative path), in bytecode or a bundle of bytecode fragments; returns its absolute path.
function assertHandOver(dir, r, root, where) {
  assert.strictEqual(r.status, 1, r.out + r.err);
  assert.strictEqual(r.out, "", "stdout must stay the program's: " + JSON.stringify(r.out));
  assert.match(r.err, /CANNOT RUN/);
  assert.match(r.err, /not available in the JS bootstrap/);
  const files = handOffFiles(dir);
  assert.strictEqual(files.length, 1, "hand-off files: " + JSON.stringify(files));
  const rel = files[0];
  assert.match(rel, new RegExp(`^eco-stuff/[^/]+/${where}eco-run-${root}-[0-9]+\\.mlir$`));
  const abs = path.join(dir, rel);
  assert.ok(r.err.includes(abs), "the report names " + abs + ":\n" + r.err);
  // MLIR bytecode starts with ML\xEFR; a bundle of bytecode fragments (CGEN_112, the optimized
  // default) with ECOB.
  const head = [...fs.readFileSync(abs).subarray(0, 4)];
  const bytecode = [0x4d, 0x4c, 0xef, 0x52], bundle = [0x45, 0x43, 0x4f, 0x42];
  assert.ok(
    JSON.stringify(head) === JSON.stringify(bytecode) || JSON.stringify(head) === JSON.stringify(bundle),
    "the hand-off is MLIR bytecode (ML\\xEFR) or a bundle (ECOB): " + JSON.stringify(head));
  return abs;
}

test.after(() => {
  for (const d of DIRS) fs.rmSync(d, { recursive: true, force: true });
});

test("hand-over reached, dev", () => {
  const dir = project("dev");
  const r = eco(dir, ["run", "src/Hello.elm", "--", "a"]);
  assertHandOver(dir, r, "Hello", "dev/build/");
});

test("optimized folder", () => {
  const dir = project("opt");
  const r = eco(dir, ["run", "src/Hello.elm", "--optimize"]);
  assertHandOver(dir, r, "Hello", "build/");
});

test("Debug refused in optimized mode", () => {
  const dir = project("dbg-refused");
  const r = eco(dir, ["run", "src/DebugLog.elm", "--optimize"]);
  assert.strictEqual(r.status, 1, r.out + r.err);
  assert.match(r.err, /DEBUG REMNANTS/);
  assert.deepStrictEqual(handOffFiles(dir), []);
});

test("Debug allowed in dev mode and with --optimize --debug", () => {
  const dev = project("dbg-dev");
  assertHandOver(dev, eco(dev, ["run", "src/DebugLog.elm"]), "DebugLog", "dev/build/");
  const opt = project("dbg-opt");
  assertHandOver(opt, eco(opt, ["run", "src/DebugLog.elm", "--optimize", "--debug"]), "DebugLog", "build/");
});

test("compile error", () => {
  const dir = project("broken");
  const r = eco(dir, ["run", "src/Broken.elm"]);
  assert.strictEqual(r.status, 1, r.out + r.err);
  assert.match(r.err, /TYPE MISMATCH/);
  assert.strictEqual(r.out, "");
  assert.deepStrictEqual(handOffFiles(dir), []);
});

test("no main", () => {
  const dir = project("nomain");
  const r = eco(dir, ["run", "src/NoMain.elm"]);
  assert.strictEqual(r.status, 1, r.out + r.err);
  assert.match(r.err, /NO MAIN/);
  assert.match(r.err, /NoMain/);
  assert.deepStrictEqual(handOffFiles(dir), []);
});

test("help", () => {
  const dir = project("help");
  for (const args of [["run", "--help"], ["run", "src/Hello.elm", "--help"]]) {
    const r = eco(dir, args);
    assert.strictEqual(r.status, 0, args.join(" ") + ": " + r.out + r.err);
    assert.ok((r.out + r.err).includes(USAGE), args.join(" ") + ": no usage line:\n" + r.out + r.err);
    assert.ok((r.out + r.err).includes("--optimize"), args.join(" ") + ": no --optimize:\n" + r.out + r.err);
  }
  assert.deepStrictEqual(handOffFiles(dir), []);
});

test("a --help after -- is the program's", () => {
  const dir = project("guest-help");
  assertHandOver(dir, eco(dir, ["run", "src/Hello.elm", "--", "--help"]), "Hello", "dev/build/");
});

test("overview lists run", () => {
  const dir = project("overview");
  const r = eco(dir, ["--help"]);
  assert.strictEqual(r.status, 0, r.out + r.err);
  assert.match(r.out + r.err, /eco run <elm-file>\s+Compile an Elm program and run it at once/);
});

test("arguments", () => {
  const dir = project("args");
  const none = eco(dir, ["run"]);
  assert.strictEqual(none.status, 1, none.out + none.err);
  for (const args of [["run", "a.elm", "b.elm"], ["run", "src/Hello.elm", "--verbose"]]) {
    const r = eco(dir, args);
    assert.strictEqual(r.status, 1, args.join(" ") + ": " + r.out + r.err);
    assert.match(r.err.replace(/\s+/g, " "), /Arguments for the program go after --/, args.join(" "));
  }
  assert.deepStrictEqual(handOffFiles(dir), []);
});

test("eco-run end to end on the kept file", (t) => {
  if (!ECO_RUN_BIN) {
    if (SKIP_E2E) {
      t.skip("ECO_RUN_BIN not set (ECO_RUN_FRONT_SKIP_E2E=1)");
      return;
    }
    assert.fail("ECO_RUN_BIN not set");
  }
  const dir = project("e2e");
  const mlir = assertHandOver(dir, eco(dir, ["run", "src/Hello.elm", "--optimize"]), "Hello", "build/");
  const r = spawnSync(ECO_RUN_BIN, ["-O0", "--program-name=src/Hello.elm", mlir, "--", "x"], {
    cwd: dir, encoding: "utf8", timeout: 600000, maxBuffer: 1 << 26,
  });
  // Builds with exit statistics print them on stdout after the program's output.
  const out = (r.stdout || "").split("\n=== GC Statistics ===")[0].replace(/\s+$/, "");
  assert.strictEqual(r.status, 0, (r.stdout || "") + (r.stderr || ""));
  assert.strictEqual(out, "hello");
});
