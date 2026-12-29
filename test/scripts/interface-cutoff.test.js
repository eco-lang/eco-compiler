// Tests of which modules `eco make` compiles again after an edit, run against the built Stage 1
// compiler (compiler/bin/index.js, GUIDA_JS_PATH). A module is compiled again when the interface
// (`.eci`) of a module it imports changed. An interface holds each alias's body once and no numbers
// from the type checker's run (plans/typecheck-type-interning.md, part A), so these pin both sides:
//   1. A changed field in A's alias recompiles N, which imports only M, whose values mention the alias.
//      N's use of the old field type is then an error.
//   2. The same edit, with N still correct, gives N new artifacts.
//   3. A private edit of M that makes the type checker number its variables differently leaves M's .eci
//      as it was, byte for byte, and does not recompile N.
//   4. The argument order of an imported record alias constructor is that of the declaration.
//   5. An interface over a large record used by many functions is small.
// Each case runs for JavaScript output (untyped path) and for MLIR output (typed path).
// Run: node --test test/scripts/interface-cutoff.test.js
"use strict";
const test = require("node:test");
const assert = require("node:assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");

const ECO = path.resolve(__dirname, "../../compiler/bin/index.js");
const APP_ELM_JSON = path.resolve(__dirname, "../elm/elm.json");

const A = "module A exposing (..)\n\n\ntype alias Model =\n    { zeta : Int, count : Int, name : String }\n";
const M = "module M exposing (start, step)\n\nimport A\n\n\nstart : A.Model\nstart =\n    A.Model 1 2 \"three\"\n\n\nstep : A.Model -> A.Model\nstep m =\n    { m | count = helper m.count }\n\n\nhelper n =\n    n + 1\n";
const N = "module N exposing (text)\n\nimport M\n\n\ntext =\n    String.fromInt (M.step M.start).count\n";
const MAIN = "module Main exposing (main)\n\nimport Html\nimport N\n\n\nmain =\n    Html.text N.text\n";

function project(t, files) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "eco-interface-cutoff-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  fs.copyFileSync(APP_ELM_JSON, path.join(dir, "elm.json"));
  fs.mkdirSync(path.join(dir, "src"));
  for (const [name, text] of Object.entries(files)) write(dir, name, text);
  return dir;
}
function write(dir, name, text) {
  fs.writeFileSync(path.join(dir, "src", name + ".elm"), text);
}
function make(dir, output) {
  const r = spawnSync(process.execPath, ["--stack-size=65536", ECO, "make", "--optimize", "src/Main.elm", "--output=" + output],
    { cwd: dir, encoding: "utf8", timeout: 300000 });
  return { status: r.status, out: ((r.stdout || "") + (r.stderr || "")).replace(/\x1b\[[0-9;]*m/g, "") };
}
function makeOk(dir, output) {
  const r = make(dir, output);
  assert.strictEqual(r.status, 0, r.out);
}
// The one file of the given name under eco-stuff.
function artifact(dir, name) {
  const found = fs.readdirSync(path.join(dir, "eco-stuff"), { recursive: true }).filter((f) => path.basename(f) === name);
  assert.strictEqual(found.length, 1, name + ": " + found.join(", "));
  return path.join(dir, "eco-stuff", found[0]);
}
function snapshot(file) {
  return { bytes: fs.readFileSync(file), mtime: fs.statSync(file).mtimeMs };
}

// The typed path keeps a module's code in `.ecot`, the untyped path in `.eco`.
for (const [output, code] of [["out.js", "N.eco"], ["out.mlir", "N.ecot"]]) {
  test(output + ": a changed field type reaches a module that imports the alias's module only indirectly", (t) => {
    const dir = project(t, { A, M, N, Main: MAIN });
    makeOk(dir, output);
    write(dir, "A", A.replace("count : Int", "count : Float"));
    const r = make(dir, output);
    assert.notStrictEqual(r.status, 0, r.out);
    assert.match(r.out, /TYPE MISMATCH/);
    assert.match(r.out, /N\.elm/);
  });

  test(output + ": a changed field elsewhere in the alias recompiles the indirect importer", (t) => {
    const dir = project(t, { A, M, N, Main: MAIN });
    makeOk(dir, output);
    const eci = snapshot(artifact(dir, "M.eci"));
    const eco = snapshot(artifact(dir, code));
    write(dir, "A", A.replace("zeta : Int", "zeta : Float"));
    makeOk(dir, output);
    assert.notDeepStrictEqual(snapshot(artifact(dir, "M.eci")).bytes, eci.bytes);
    assert.notStrictEqual(snapshot(artifact(dir, code)).mtime, eco.mtime);
  });

  test(output + ": a private edit leaves the interface and the importers alone", (t) => {
    const dir = project(t, { A, M, N, Main: MAIN });
    makeOk(dir, output);
    const eci = snapshot(artifact(dir, "M.eci"));
    const eco = snapshot(artifact(dir, code));
    write(dir, "M", M.replace("import A\n", "import A\n\n\nfirst f g x =\n    ( f (g x), \\y -> f y )\n"));
    makeOk(dir, output);
    assert.deepStrictEqual(snapshot(artifact(dir, "M.eci")).bytes, eci.bytes);
    assert.strictEqual(snapshot(artifact(dir, code)).mtime, eco.mtime);
  });
}

test("an imported record constructor takes its arguments in declaration order", (t) => {
  const main = "module Main exposing (main)\n\nimport A exposing (Model)\nimport Html\n\n\nmain =\n    let\n        m =\n            Model 1 2 \"three\"\n    in\n    Html.text (m.name ++ String.fromInt (m.zeta - m.count))\n";
  const dir = project(t, { A, Main: main });
  makeOk(dir, "out.js");
  write(dir, "Main", main.replace("Model 1 2 \"three\"", "Model \"three\" 1 2"));
  assert.match(make(dir, "out.js").out, /TYPE MISMATCH/);
});

test("the interface of 200 functions over a 100-field record is small", (t) => {
  const fields = Array.from({ length: 100 }, (_, i) => "field" + i + " : Int").join(", ");
  const functions = Array.from({ length: 200 }, (_, i) => "f" + i + " : Big -> Big\nf" + i + " x =\n    x\n").join("\n\n");
  const dir = project(t, {
    Big: "module Big exposing (..)\n\n\ntype alias Big =\n    { " + fields + " }\n\n\n" + functions,
    Main: "module Main exposing (main)\n\nimport Big\nimport Html\n\n\nmain =\n    Html.text \"a\"\n",
  });
  makeOk(dir, "out.js");
  const size = fs.statSync(artifact(dir, "Big.eci")).size;
  assert.ok(size < 20000, "Big.eci is " + size + " bytes");
});
