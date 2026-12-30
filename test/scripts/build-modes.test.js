// Tests the build modes of `eco make` through the real CLI (compiler/bin/index.js, run against the
// built build/compiler/build-xhr/bin/guida.js); plans/dev-and-optimized-modes.md, phase 1.
// Unit tests of the same rules: compiler/tests/Terminal/MakeModeTest.elm and
// compiler/tests/Compiler/ConfigModeDefaultsTest.elm.
//
// What the tests establish, building MLIR (`--output=*.mlir`) for a program that uses Debug.log:
//   - `--optimize` refuses it with DEBUG REMNANTS naming the module; `--optimize --debug` and a
//     dev build (no flag, or `--debug`) accept it.
//   - `--optimize --debug` is still refused for JavaScript output.
//   - A dev build keeps its build state in eco-stuff/<version>/dev (and <builddir>/dev), an
//     optimized build in eco-stuff/<version> (and <builddir>): alternating the two recompiles
//     nothing, as the unchanged .ecot files of each folder show.
//   - An optimized build writes module files only with `--incremental=on` or ECO_INCREMENTAL, and a dev
//     build unless it has `--incremental=off`; `--no-cache` wins over the flag. The output is the same
//     bytes either way, and a build that keeps nothing leaves the files of an earlier one alone.
// Run: node --test test/scripts/build-modes.test.js
"use strict";
const test = require("node:test");
const assert = require("node:assert");
const fs = require("fs");
const path = require("path");
const { spawnSync } = require("child_process");

const ECO = path.resolve(__dirname, "../../compiler/bin/index.js");
const APP_ELM_JSON = path.resolve(__dirname, "../elm/elm.json");
const MAIN =
  "module Main exposing (main)\n\nimport Html\nimport Helper\n\n\nmain =\n    Html.text (Helper.label 1)\n";
const HELPER =
  "module Helper exposing (label)\n\n\nlabel : Int -> String\nlabel n =\n    Debug.log \"n\" (String.fromInt n)\n";

function project() {
  fs.mkdirSync("/tmp/build-modes", { recursive: true });
  const dir = fs.mkdtempSync("/tmp/build-modes/t-");
  fs.writeFileSync(path.join(dir, "elm.json"), fs.readFileSync(APP_ELM_JSON, "utf8"));
  fs.mkdirSync(path.join(dir, "src"));
  fs.writeFileSync(path.join(dir, "src/Main.elm"), MAIN);
  fs.writeFileSync(path.join(dir, "src/Helper.elm"), HELPER);
  return dir;
}
function eco(dir, args, env = {}) {
  const r = spawnSync(process.execPath, [ECO, "make", "src/Main.elm", ...args], {
    cwd: dir, encoding: "utf8", timeout: 600000, env: { ...process.env, ...env },
  });
  return { status: r.status, out: ((r.stdout || "") + (r.stderr || "")).replace(/\x1b\[[0-9;]*m/g, "") };
}
// The eco-stuff/<version> folder of a project (one version folder per compiler).
function stuff(dir) {
  const root = path.join(dir, "eco-stuff");
  const versions = fs.readdirSync(root);
  assert.strictEqual(versions.length, 1, versions.join(","));
  return path.join(root, versions[0]);
}
// mtimes of the .ecot files directly in folder `d`, by name.
function ecots(d) {
  const m = {};
  for (const f of fs.readdirSync(d)) if (f.endsWith(".ecot")) m[f] = fs.statSync(path.join(d, f)).mtimeMs;
  return m;
}

test("--optimize refuses Debug for MLIR output, naming the module", () => {
  const r = eco(project(), ["--optimize", "--output=out.mlir"]);
  assert.notStrictEqual(r.status, 0, r.out);
  assert.match(r.out, /DEBUG REMNANTS/, r.out);
  assert.match(r.out, /Helper/, r.out);
});

for (const flags of [["--optimize", "--debug"], [], ["--debug"]]) {
  test(`${flags.join(" ") || "no flag"} accepts Debug for MLIR output`, () => {
    const dir = project();
    const r = eco(dir, [...flags, "--output=out.mlir"]);
    assert.strictEqual(r.status, 0, r.out);
    assert.ok(fs.existsSync(path.join(dir, "out.mlir")));
  });
}

test("--optimize --debug is still refused for JavaScript output", () => {
  const r = eco(project(), ["--optimize", "--debug", "--output=out.js"]);
  assert.notStrictEqual(r.status, 0, r.out);
  assert.match(r.out, /--optimize/, r.out);
  assert.doesNotMatch(r.out, /DEBUG REMNANTS/, r.out);
});

for (const builddir of [null, "b"]) {
  test(`dev and optimized builds keep separate cache folders${builddir ? " (--builddir)" : ""}`, () => {
    const dir = project();
    const bd = builddir ? [`--builddir=${builddir}`] : [];
    const run = (flags) => {
      const r = eco(dir, [...flags, ...bd, "--output=out.mlir"]);
      assert.strictEqual(r.status, 0, r.out);
    };
    run([]);
    const base = builddir ? path.join(stuff(dir), builddir) : stuff(dir);
    const devDir = path.join(base, "dev");
    assert.ok(fs.existsSync(path.join(devDir, "d.dat")), "dev d.dat");
    assert.ok(!fs.existsSync(path.join(base, "d.dat")), "no optimized d.dat after a dev build");
    run(["--optimize", "--debug", "--incremental=on"]);
    assert.ok(fs.existsSync(path.join(base, "d.dat")), "optimized d.dat");
    const dev1 = ecots(devDir);
    const opt1 = ecots(base);
    assert.ok(Object.keys(dev1).length >= 2 && Object.keys(opt1).length >= 2, JSON.stringify([dev1, opt1]));
    run([]);
    run(["--optimize", "--debug", "--incremental=on"]);
    assert.deepStrictEqual(ecots(devDir), dev1, "a dev build after an optimized one recompiled");
    assert.deepStrictEqual(ecots(base), opt1, "an optimized build after a dev one recompiled");
  });
}

test("an optimized build keeps module caches only with incremental on, a dev build unless it is off", () => {
  const dir = project();
  // Builds and returns the output. The .ecot files of a folder stand for the module caches in it.
  const run = (flags, env) => {
    const out = path.join(dir, "out.mlir");
    fs.rmSync(out, { force: true });
    const r = eco(dir, [...flags, "--output=out.mlir"], { ECO_INCREMENTAL: "", ...env });
    assert.strictEqual(r.status, 0, r.out);
    return fs.readFileSync(out);
  };
  const OPT = ["--optimize", "--debug"];
  const kept = (d) => (fs.existsSync(d) ? ecots(d) : {});
  const count = (d) => Object.keys(kept(d)).length;

  const none = run(OPT);
  const base = stuff(dir);
  assert.strictEqual(count(base), 0, "--optimize wrote module caches");
  assert.ok(run([...OPT, "--incremental=on"]).equals(none), "--incremental=on changed the output");
  assert.ok(count(base) >= 2, "--incremental=on wrote no module caches");

  const before = kept(base);
  assert.ok(run(OPT).equals(none), "a build over an earlier build's caches has another output");
  assert.deepStrictEqual(kept(base), before, "a build that keeps nothing changed an earlier build's caches");

  const fresh = () => fs.renameSync(path.join(dir, "eco-stuff"), fs.mkdtempSync(path.join(dir, "old-")) + "/eco-stuff");
  fresh();
  run(OPT, { ECO_INCREMENTAL: "1" });
  assert.ok(count(stuff(dir)) >= 2, "ECO_INCREMENTAL=1 wrote no module caches");
  fresh();
  run([...OPT, "--incremental=on", "--no-cache"]);
  assert.strictEqual(count(stuff(dir)), 0, "--no-cache does not win over --incremental=on");
  fresh();
  run(["--incremental=off"]);
  assert.strictEqual(count(path.join(stuff(dir), "dev")), 0, "a dev build with --incremental=off wrote module caches");
  run([]);
  assert.ok(count(path.join(stuff(dir), "dev")) >= 2, "a dev build wrote no module caches");
});
