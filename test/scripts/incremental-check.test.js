// Which modules an incremental `eco make` may reuse, through the real CLI (compiler/bin/index.js, run
// against build/compiler/build-xhr/bin/guida.js); plans/incremental-build-costs-01-stale-importers.md,
// invariant BUILD_001. The cases on what an interface file holds are of
// plans/incremental-build-costs-02-interface-without-solver-indices.md, invariant LSS_031. The cases (s1) to
// (s7), on when a source counts as changed, are of plans/incremental-build-costs-07-content-hashed-sources.md,
// invariant BUILD_002. The cases (n), on what an importer depends on, are of
// plans/incremental-build-costs-06-per-name-dependencies.md, invariant CANON_007.
//
// Every case builds a small project in steps and asks for what a clean build gives: one that starts
// with no eco-stuff folder. `--no-cache` is not a clean build, since it still reads the module files.
//   (a) an importer that failed is compiled again although its import's source did not change since;
//   (b) the same for an importer that was not part of the last build (two entry points);
//   (c) a build killed after it wrote a module's files and before it wrote d.dat;
//   (d) the same, killed after it wrote an importer, with the edit then taken back;
//   (e) builds with and without --kernel-package;
//   (f) an edit that no importer can see leaves the module's interface file as it was, and only that
//       module is compiled;
//   (s1) a module, or elm.json, with other contents and the size and time it had;
//   (s2) the same for a file of a --local-package;
//   (s3) files that were touched, or edited and changed back, with no build in between;
//   (s4) an edit that was built and is then taken back;
//   (s5) a project copied to another place;
//   (s6) a module moved to another source directory;
//   (s7) a local package with a file that is not text;
//   (n) an importer is compiled again when something it asks an import for has changed, and only then;
//   (u) a project and an ECO_HOME that a compiler with another format of typed graphs wrote, and a damaged d.dat.
// The modules a build compiled are those whose .ecot file it wrote.
// Run: cmake --build build --target run-compiler-io-tests (`full` runs it), or
//      node --test test/scripts/incremental-check.test.js
"use strict";
const test = require("node:test");
const assert = require("node:assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawn, spawnSync } = require("child_process");

const ECO = path.resolve(__dirname, "../../compiler/bin/index.js");
const GUIDA = path.resolve(process.env.GUIDA_JS_PATH || path.join(__dirname, "../../build/compiler/build-xhr/bin/guida.js"));
const APP_ELM_JSON = path.resolve(__dirname, "../elm/elm.json");
// An optimized build keeps its module files only with --incremental=on.
const MAKE = ["make", "src/Main.elm", "--optimize", "--incremental=on", "--stats", "--output=out.mlir"];

// ---- projects ----

// Makes a project of `modules` (name to source). It is removed when the test passes.
function project(modules) {
  const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "eco-incremental-")));
  fs.writeFileSync(path.join(dir, "elm.json"), fs.readFileSync(APP_ELM_JSON, "utf8"));
  fs.mkdirSync(path.join(dir, "src"));
  for (const [name, source] of Object.entries(modules)) write(dir, name, source);
  return dir;
}
function write(dir, name, source) {
  fs.writeFileSync(path.join(dir, "src", name + ".elm"), source);
}
function plain(r) {
  return { status: r.status, out: ((r.stdout || "") + (r.stderr || "")).replace(/\x1b\[[0-9;]*m/g, "") };
}
// Runs `eco make` for `entry`, without --optimize when `dev` is set. `mlir` is what it wrote, or null when
// it failed.
// `home` is the ECO_HOME to use, or else that of the environment, and `guida` the compiler's JavaScript.
function build(dir, { entry = "Main", args = [], dev = false, home = null, guida = GUIDA } = {}) {
  const out = path.join(dir, "out.mlir");
  fs.rmSync(out, { force: true });
  const cmd = MAKE.filter((a) => !dev || a !== "--optimize").map((a) => (a === "src/Main.elm" ? `src/${entry}.elm` : a));
  const env = { ...process.env, GUIDA_JS_PATH: guida, ...(home ? { ECO_HOME: home } : {}) };
  const r = plain(spawnSync(process.execPath, [ECO, ...cmd, ...args], { cwd: dir, encoding: "utf8", timeout: 600000, env }));
  r.mlir = r.status === 0 ? fs.readFileSync(out) : null;
  // Every module compiled against the parts of its imports that it asks for (CANON_007).
  if (r.status === 0) assert.match(r.out, /^ASKED fallback=0$/m);
  // It used the state file that the last build left, if there is one, to the end.
  assert.doesNotMatch(r.out, /^FELL-BACK |^FACTS .*damaged-state-file/m);
  return r;
}
// The same build with no eco-stuff folder. The project keeps the folder it had.
function cleanBuild(dir, options) {
  const stuff = path.join(dir, "eco-stuff");
  const kept = path.join(dir, "eco-stuff-kept");
  fs.renameSync(stuff, kept);
  try {
    return build(dir, options);
  } finally {
    fs.rmSync(stuff, { recursive: true, force: true });
    fs.renameSync(kept, stuff);
  }
}
function assertAsClean(dir, warm, what, options) {
  const clean = cleanBuild(dir, options);
  assert.strictEqual(warm.status, clean.status, `${what}: not the status of a clean build\n${warm.out}\n--- clean:\n${clean.out}`);
  assert.ok(warm.mlir === null || warm.mlir.equals(clean.mlir), `${what}: succeeds, but not with the output of a clean build`);
}
// A file of the project's stuff folder (one version folder per compiler).
function stuff(dir, file) {
  const root = path.join(dir, "eco-stuff");
  const versions = fs.readdirSync(root);
  assert.strictEqual(versions.length, 1, versions.join(","));
  return path.join(root, versions[0], file);
}
// The modification time of a file, or 0 when there is none.
function mtime(file) {
  const s = fs.statSync(file, { throwIfNoEntry: false });
  return s ? s.mtimeMs : 0;
}
// The modules with an .ecot file in `folder` of the stuff folder, each with the file's modification time.
function ecots(dir, folder = ".") {
  const m = {};
  for (const f of fs.readdirSync(stuff(dir, folder))) {
    if (f.endsWith(".ecot")) m[f.slice(0, -".ecot".length)] = mtime(stuff(dir, path.join(folder, f)));
  }
  return m;
}
// The names of the modules written between two results of `ecots`.
function written(before, after) {
  return Object.keys(after).filter((m) => after[m] !== before[m]).sort();
}
function passes(r, what) {
  assert.strictEqual(r.status, 0, `${what}:\n${r.out}`);
}
function failsWithTypeMismatch(r, what) {
  assert.notStrictEqual(r.status, 0, `${what}: succeeds, where a clean build reports a TYPE MISMATCH`);
  assert.match(r.out, /TYPE MISMATCH/, what);
}

// ---- (a), (b): an importer that is behind its import ----

const KK = "module Kk exposing (..)\n\n\nk : Int\nk =\n    1\n";
const KK2 = KK + "\n\nk2 : Int\nk2 =\n    2\n";
const UTIL_INT = "module Util exposing (f)\n\nimport Kk\n\n\nf n =\n    n + Kk.k\n";
const UTIL_FLOAT = "module Util exposing (f)\n\nimport Kk\n\n\nf n =\n    toFloat (n + Kk.k) + 0.5\n";
const CHAIN = {
  Kk: KK,
  Util: UTIL_INT,
  Mid: "module Mid exposing (g)\n\nimport Util\n\n\ng : Int -> Int\ng x =\n    Util.f x\n",
  Main: "module Main exposing (main)\n\nimport Html\nimport Mid\n\n\nmain =\n    Html.text (String.fromInt (Mid.g 1))\n",
  Other: "module Other exposing (main)\n\nimport Html\nimport Util\n\n\nmain =\n    Html.text (always \"other\" (Util.f 1))\n",
};

test("(a) an importer that failed is compiled against its import's interface of now", () => {
  const dir = project(CHAIN);
  passes(build(dir), "build 1");
  write(dir, "Util", UTIL_FLOAT);
  failsWithTypeMismatch(build(dir), "build 2");
  write(dir, "Kk", KK2);
  failsWithTypeMismatch(build(dir), "build 3");
  fs.rmSync(dir, { recursive: true });
});

test("(b) an importer that another entry point's build left out is compiled again", () => {
  const dir = project(CHAIN);
  passes(build(dir), "build 1, of Main");
  write(dir, "Util", UTIL_FLOAT);
  passes(build(dir, { entry: "Other" }), "build 2, of Other");
  write(dir, "Kk", KK2);
  failsWithTypeMismatch(build(dir), "build 3, of Main");
  fs.rmSync(dir, { recursive: true });
});

// ---- (c), (d): a build that is killed ----

// `f` returns another type after the edit. No importer names the type, so each importer compiles against
// either version, but the type of its own `g` follows, and an old importer beside a new Util is wrong.
const SHOW_INT = "module Util exposing (f, show)\n\n\nf : Int -> Int\nf n =\n    n + 1\n\n\nshow : Int -> String\nshow =\n    String.fromInt\n";
const SHOW_FLOAT = "module Util exposing (f, show)\n\n\nf : Int -> Float\nf n =\n    toFloat n + 0.5\n\n\nshow : Float -> String\nshow =\n    String.fromFloat\n";
const WIDTH = 30;

// Main imports Mid and WIDTH modules more. All of them import Util, which gives the kill time to hit.
function wide() {
  const modules = { Util: SHOW_INT };
  const names = ["Mid"];
  for (let i = 0; i < WIDTH; i++) names.push("P" + i);
  names.forEach((name, i) => {
    modules[name] = `module ${name} exposing (g)\n\nimport Util\n\n\ng x =\n    Util.f (x + ${i})\n`;
  });
  modules.Main = "module Main exposing (main)\n\nimport Html\nimport Util\n" + names.map((n) => `import ${n}\n`).join("")
    + "\n\nmain =\n    Html.text (String.concat [ " + names.map((n) => `Util.show (${n}.g 1)`).join(", ") + " ])\n";
  return modules;
}

// Builds and sends SIGKILL as soon as `file` of the stuff folder has new contents. Returns whether that
// was after the file was written and before d.dat was. A file is emptied before it is written, and a kill
// between the two would leave a file that no build can read, so an empty one does not count.
function buildAndKill(dir, file) {
  return new Promise((resolve) => {
    const watched = stuff(dir, file);
    const details = stuff(dir, "d.dat");
    const [watchedBefore, detailsBefore] = [mtime(watched), mtime(details)];
    const isWritten = () => mtime(watched) !== watchedBefore && fs.statSync(watched).size > 0;
    const child = spawn(process.execPath, [ECO, ...MAKE], { cwd: dir, stdio: "ignore" });
    const timer = setInterval(() => {
      if (isWritten()) {
        clearInterval(timer);
        child.kill("SIGKILL");
      }
    }, 1);
    child.on("exit", () => {
      clearInterval(timer);
      resolve(isWritten() && mtime(details) === detailsBefore);
    });
  });
}

// A built project whose Util was then edited and whose next build was killed when `file` was written.
async function killedProject(file) {
  const dir = project(wide());
  passes(build(dir), "the first build");
  const [folder, kept] = [path.join(dir, "eco-stuff"), path.join(dir, "eco-stuff-first")];
  fs.cpSync(folder, kept, { recursive: true, preserveTimestamps: true });
  write(dir, "Util", SHOW_FLOAT);
  for (let i = 0; i < 10; i++) {
    if (await buildAndKill(dir, file)) return dir;
    fs.rmSync(folder, { recursive: true });
    fs.cpSync(kept, folder, { recursive: true, preserveTimestamps: true });
  }
  return assert.fail(`no try of 10 killed the build between ${file} and d.dat: nothing was tested`);
}

test("(c) nothing that a killed build wrote is trusted", async () => {
  // Util.ecot is written after Util.eci, so the new interface is whole when the kill comes.
  const dir = await killedProject("Util.ecot");
  assertAsClean(dir, build(dir), "the build after the killed one");
  assertAsClean(dir, build(dir), "the build after that");
  fs.rmSync(dir, { recursive: true });
});

test("(d) nor when the edit it was compiling is taken back", async () => {
  const dir = await killedProject("Mid.ecot");
  write(dir, "Util", SHOW_INT);
  assertAsClean(dir, build(dir), "the build after the killed one");
  fs.rmSync(dir, { recursive: true });
});

test("only the modules whose files a killed build replaced are compiled again", () => {
  const dir = project(CHAIN);
  passes(build(dir), "build 1");
  const details = fs.readFileSync(stuff(dir, "d.dat"));
  write(dir, "Util", CHAIN.Util.replace("module Util", "-- a comment\nmodule Util"));
  passes(build(dir), "build 2");
  // The kill came after Util.ecot was written, and then the edit was taken back.
  fs.writeFileSync(stuff(dir, "d.dat"), details);
  write(dir, "Util", CHAIN.Util);
  const before = ecots(dir);
  // Another output has to be made, so that the files are read.
  const r = build(dir, { args: ["--text-mlir"] });
  assertAsClean(dir, r, "build 3", { args: ["--text-mlir"] });
  assert.deepStrictEqual(written(before, ecots(dir)), ["Util"]);
  fs.rmSync(dir, { recursive: true });
});

// ---- (e): the package the modules belong to ----

test("(e) entries are used only with the --kernel-package they were made with", () => {
  const dir = project(CHAIN);
  for (const [i, args] of [[], ["--kernel-package", "foo/bar"], []].entries()) {
    const what = `build ${i + 1} (${args.join(" ") || "no option"})`;
    const r = build(dir, { args });
    assertAsClean(dir, r, what, { args });
    passes(r, what);
  }
  fs.rmSync(dir, { recursive: true });
});

// ---- (f): what an interface file holds ----

const AREA = {
  Util: "module Util exposing (area, scale)\n\n\narea : Int -> Int -> Int\narea w h =\n    helper (w * h)\n\n\n"
    + "scale : Int -> Int -> Int\nscale k n =\n    k * n\n\n\nhelper n =\n    n + 1\n",
  Mid: "module Mid exposing (g)\n\nimport Util\n\n\ng : Int -> Int\ng x =\n    Util.scale 2 (Util.area x 3)\n",
  Main: CHAIN.Main,
};

// Builds AREA, replaces `from` by `to` in Util and builds again. The second build must give what a clean
// build gives, change Util.eci only if `changes` is set, and compile exactly the modules `compiled`.
function editUtil(from, to, { changes = false, compiled = ["Util"], dev = false } = {}) {
  const folder = dev ? "dev" : ".";
  const dir = project(AREA);
  const interfaceFile = () => fs.readFileSync(stuff(dir, path.join(folder, "Util.eci")));
  passes(build(dir, { dev }), "build 1");
  const [interfaceBefore, before] = [interfaceFile(), ecots(dir, folder)];
  assert.strictEqual(AREA.Util.split(from).length, 2, `not once in Util: ${from}`);
  write(dir, "Util", AREA.Util.replace(from, to));
  const r = build(dir, { dev });
  passes(r, "build 2");
  assert.strictEqual(!interfaceFile().equals(interfaceBefore), changes, "whether Util.eci changed");
  assert.deepStrictEqual(written(before, ecots(dir, folder)), compiled, "the modules compiled");
  assertAsClean(dir, r, "build 2", { dev });
  fs.rmSync(dir, { recursive: true });
}

const HELPER_GROWS = ["    n + 1\n", "    (n + 2) * (n - 3)\n"];

test("(f) the body of a private function is not in the interface", () => {
  editUtil(...HELPER_GROWS);
});

test("(f) the same without --optimize", () => {
  editUtil(...HELPER_GROWS, { dev: true });
});

test("(f) the body of an exposed function is not in the interface", () => {
  editUtil("    helper (w * h)\n", "    helper (w * h) + (w - h) * helper w\n");
});

test("(f) a private function added first in the file is not in the interface", () => {
  editUtil("\n\n\narea :", "\n\n\nfirst a b =\n    a * b + 1\n\n\narea :");
});

test("(f) one more exposed function is in the interface, and an importer that does not write it is reused", () => {
  editUtil("exposing (area, scale)", "exposing (area, helper, scale)", { changes: true });
});

// ---- (s1) to (s7): when a source counts as changed ----

// Writes `text` to `file` and gives the file the times it had.
function writeKeepingTimes(file, text) {
  const { atime, mtime: at } = fs.statSync(file);
  fs.writeFileSync(file, text);
  fs.utimesSync(file, atime, at);
}
// Gives a file a modification time an hour later than it had.
function touch(file) {
  const at = new Date(mtime(file) + 3600 * 1000);
  fs.utimesSync(file, at, at);
}

test("(s1) a module with other contents and the same size and time is compiled again", () => {
  const dir = project(CHAIN);
  const first = build(dir);
  passes(first, "build 1");
  writeKeepingTimes(path.join(dir, "src", "Kk.elm"), KK.replace("    1\n", "    2\n"));
  const r = build(dir);
  passes(r, "build 2");
  assertAsClean(dir, r, "build 2");
  assert.ok(!r.mlir.equals(first.mlir), "the edit does not show in the output: nothing was tested");
  fs.rmSync(dir, { recursive: true });
});

test("(s1) elm.json with another dependency and the same time makes new details", () => {
  const dir = project({ Main: "module Main exposing (main)\n\nimport Bytes\nimport Html\n\n\nmain =\n    Html.text (always \"bytes\" Bytes.width)\n" });
  const file = path.join(dir, "elm.json");
  const whole = JSON.parse(fs.readFileSync(file, "utf8"));
  const without = JSON.parse(JSON.stringify(whole));
  delete without.dependencies.direct["elm/bytes"];
  writeKeepingTimes(file, JSON.stringify(without));
  const r = build(dir);
  assert.notStrictEqual(r.status, 0, "build 1 finds elm/bytes, which elm.json does not list");
  assert.match(r.out, /MODULE NOT FOUND/);
  writeKeepingTimes(file, JSON.stringify(whole));
  passes(build(dir), "build 2");
  fs.rmSync(dir, { recursive: true });
});

// A project whose Main shows `Foo.x` of the package some-one/foo at `pkg`, with an ECO_HOME of its own: a copy,
// so that the package stays out of the user's cache. `options` are those of `build`, and `copies` lists the
// package's folders in that ECO_HOME.
const FOO = "module Foo exposing (x)\n\n\nx : Int\nx =\n    1\n";
function withPackage(files = {}) {
  const dir = project({ Main: "module Main exposing (main)\n\nimport Foo\nimport Html\n\n\nmain =\n    Html.text (String.fromInt Foo.x)\n" });
  const app = JSON.parse(fs.readFileSync(path.join(dir, "elm.json"), "utf8"));
  app.dependencies.direct["some-one/foo"] = "1.0.0";
  fs.writeFileSync(path.join(dir, "elm.json"), JSON.stringify(app));
  const pkg = path.join(dir, "foo");
  fs.mkdirSync(path.join(pkg, "src"), { recursive: true });
  fs.writeFileSync(path.join(pkg, "elm.json"), JSON.stringify({
    type: "package", name: "some-one/foo", summary: "A test package", license: "BSD-3-Clause", version: "1.0.0",
    "exposed-modules": ["Foo"], "elm-version": "0.19.0 <= v < 0.20.0",
    dependencies: { "elm/core": "1.0.0 <= v < 2.0.0" }, "test-dependencies": {},
  }));
  for (const [name, contents] of Object.entries({ "Foo.elm": FOO, ...files })) fs.writeFileSync(path.join(pkg, "src", name), contents);
  const home = path.join(dir, "eco-home");
  const realHome = process.env.ECO_HOME || path.join(os.homedir(), ".eco");
  if (fs.existsSync(realHome)) fs.cpSync(realHome, home, { recursive: true });
  const options = { args: ["--local-package", `some-one/foo=${pkg}`], home };
  const folders = () => fs.readdirSync(home).map((v) => path.join(home, v, "packages", "some-one", "foo")).filter((f) => fs.existsSync(f));
  const copies = () => folders().flatMap((f) => fs.readdirSync(f).map((name) => path.join(f, name))).sort();
  return { dir, pkg, options, folders, copies };
}

test("(s2) a local package's file with other contents and the same size and time is used", () => {
  const { dir, pkg, options, folders } = withPackage();
  const first = build(dir, options);
  passes(first, "build 1");
  writeKeepingTimes(path.join(pkg, "src", "Foo.elm"), FOO.replace("    1\n", "    2\n"));
  const r = build(dir, options);
  passes(r, "build 2");
  assert.strictEqual(folders().length, 1, "the package's folder in ECO_HOME");
  folders().forEach((f) => fs.rmSync(f, { recursive: true }));
  assertAsClean(dir, r, "build 2", options);
  assert.ok(!r.mlir.equals(first.mlir), "the edit does not show in the output");
  fs.rmSync(dir, { recursive: true });
});

test("(s3) a touched file of a local package makes no new copy and compiles nothing", () => {
  const { dir, pkg, options, copies } = withPackage();
  passes(build(dir, options), "build 1");
  const [before, copied] = [ecots(dir), copies()];
  assert.strictEqual(copied.length, 1, copied.join(","));
  touch(path.join(pkg, "src", "Foo.elm"));
  touch(path.join(pkg, "elm.json"));
  passes(build(dir, options), "build 2");
  assert.deepStrictEqual(copies(), copied, "the copies of the package");
  assert.deepStrictEqual(written(before, ecots(dir)), []);
  fs.rmSync(dir, { recursive: true });
});

test("(s7) a local package with a file that is not text is copied as it is, and once", () => {
  const data = Buffer.from([0xff, 0xfe, 0x00, 0xc3, 0x28, 0x80]);
  const { dir, options, copies } = withPackage({ "data.bin": data });
  passes(build(dir, options), "build 1");
  const [before, copied] = [ecots(dir), copies()];
  assert.strictEqual(copied.length, 1, copied.join(","));
  assert.ok(fs.readFileSync(path.join(copied[0], "src", "data.bin")).equals(data), "the copy has other bytes");
  const made = mtime(path.join(copied[0], "eco-local-fingerprint"));
  passes(build(dir, options), "build 2");
  assert.deepStrictEqual(written(before, ecots(dir)), []);
  // Other text in elm.json makes new details, which look at the copy again.
  fs.appendFileSync(path.join(dir, "elm.json"), "\n");
  passes(build(dir, options), "build 3");
  assert.deepStrictEqual(copies(), copied);
  assert.strictEqual(mtime(path.join(copied[0], "eco-local-fingerprint")), made, "the package was copied again");
  fs.rmSync(dir, { recursive: true });
});

// Builds CHAIN, does `change` to the project, builds again and asks that the second build compiles nothing
// and gives the output of the first. `change` may return another folder, where the project is from then on.
function compilesNothingAfter(change, { elmJson = null } = {}) {
  const dir = project(CHAIN);
  if (elmJson) fs.writeFileSync(path.join(dir, "elm.json"), elmJson(dir));
  const first = build(dir);
  passes(first, "build 1");
  const place = change(dir) || dir;
  const before = ecots(place);
  assert.deepStrictEqual(Object.keys(before).sort(), ["Kk", "Main", "Mid", "Util"]);
  const r = build(place);
  passes(r, "build 2");
  assert.deepStrictEqual(written(before, ecots(place)), [], "the modules compiled");
  assert.ok(r.mlir.equals(first.mlir), "not the output of the first build");
  for (const d of new Set([dir, place])) fs.rmSync(d, { recursive: true });
}

test("(s3) a touched module is not compiled", () => {
  compilesNothingAfter((dir) => touch(path.join(dir, "src", "Util.elm")));
});

test("(s3) nor one that was edited and changed back with no build in between", () => {
  compilesNothingAfter((dir) => {
    write(dir, "Util", UTIL_FLOAT);
    write(dir, "Util", UTIL_INT);
    touch(path.join(dir, "src", "Util.elm"));
  });
});

test("(s3) a touched elm.json compiles nothing", () => {
  compilesNothingAfter((dir) => touch(path.join(dir, "elm.json")));
});

test("(s4) an edit that was built and is then taken back compiles that one module", () => {
  const dir = project(CHAIN);
  const first = build(dir);
  passes(first, "build 1");
  write(dir, "Util", UTIL_INT.replace("n + Kk.k", "n + Kk.k + Kk.k"));
  passes(build(dir), "build 2");
  const before = ecots(dir);
  write(dir, "Util", UTIL_INT);
  const r = build(dir);
  passes(r, "build 3");
  assert.deepStrictEqual(written(before, ecots(dir)), ["Util"]);
  assert.ok(r.mlir.equals(first.mlir), "not the output of the first build");
  fs.rmSync(dir, { recursive: true });
});

test("(s5) a copy of the project compiles nothing in another place", () => {
  compilesNothingAfter((dir) => {
    const copy = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "eco-incremental-")));
    fs.cpSync(dir, copy, { recursive: true, preserveTimestamps: true });
    return copy;
  });
});

test("(s6) a module moved to another source directory is not compiled", () => {
  compilesNothingAfter(
    (dir) => fs.renameSync(path.join(dir, "src", "Util.elm"), path.join(dir, "lib", "Util.elm")),
    { elmJson: (dir) => {
      fs.mkdirSync(path.join(dir, "lib"));
      const app = JSON.parse(fs.readFileSync(path.join(dir, "elm.json"), "utf8"));
      app["source-directories"].push("lib");
      return JSON.stringify(app);
    } });
});

// ---- (n): what an importer depends on ----

const USER_MAIN = "module Main exposing (main)\n\nimport Html\nimport User\n\n\nmain =\n    Html.text (String.fromInt User.g)\n";

// A module: its `exposing` list, its imports (one per line) and its declarations.
function moduleText(name, exposes, imports, ...declarations) {
  return [`module ${name} exposing (${exposes})`, imports, ...declarations.map((d) => "\n" + d)].filter(Boolean).join("\n\n") + "\n";
}
const user = (imports, ...declarations) => moduleText("User", "..", imports, ...declarations);
const lib = (exposes, ...declarations) => moduleText("Lib", exposes, "", ...declarations);
const lib2 = (exposes, ...declarations) => moduleText("Lib2", exposes, "", ...declarations);
const int = (name, n = 1) => `${name} : Int\n${name} =\n    ${n}`;
// What a failed build printed of its errors.
function errorText(r) {
  const start = r.out.search(/^-- /m);
  assert.ok(start >= 0, `no error report in\n${r.out}`);
  return r.out.slice(start).split("\nFront-end timing")[0].trimEnd();
}

// Builds Main -> User -> Lib, with `others` beside them, gives Lib the text `after` and builds again.
// The second build must give what a clean build gives: the output, or the errors when `fails`, which they
// must match. `compiled` are the modules it must have compiled; without it only `User` is looked at, and
// must be among them.
function editLib({ before, after, user: userText, others = {}, compiled = null, fails = null, anyModules = false }) {
  const dir = project({ Lib: before, User: userText, Main: USER_MAIN, ...others });
  passes(build(dir), "build 1");
  const old = ecots(dir);
  write(dir, "Lib", after);
  const r = build(dir);
  if (fails) {
    assert.notStrictEqual(r.status, 0, "build 2 succeeds, where a clean build has errors");
    assert.match(r.out, fails);
    assert.strictEqual(errorText(r), errorText(cleanBuild(dir)), "not the errors of a clean build");
  } else {
    passes(r, "build 2");
    assertAsClean(dir, r, "build 2");
    const modules = written(old, ecots(dir));
    if (compiled) assert.deepStrictEqual(modules, compiled, "the modules compiled");
    else if (!anyModules) assert.ok(modules.includes("User"), `User was reused; compiled: ${modules.join(",")}`);
  }
  fs.rmSync(dir, { recursive: true });
}
const REUSED = { compiled: ["Lib"] };

test("(n) reused: a new value is exposed that the importer does not write", () => {
  const text = (exposes) => lib(exposes, int("a"), int("b"));
  editLib({ before: text("a"), after: text("a, b"), user: user("import Lib", int("g", "Lib.a")), ...REUSED });
});

test("(n) reused: a value that it does not write has another type", () => {
  editLib({
    before: lib("a, b", int("a"), int("b")), after: lib("a, b", int("a"), 'b : String\nb =\n    "b"'),
    user: user("import Lib", int("g", "Lib.a")), ...REUSED,
  });
});

test("(n) reused: a new private alias", () => {
  editLib({
    before: lib("a", int("a")), after: lib("a", int("a"), "type alias P =\n    { x : Int }"),
    user: user("import Lib", int("g", "Lib.a")), ...REUSED,
  });
});

// A type T with the constructor `first` and those of `more`.
const withType = (exposed, first, more = "") => lib(`${exposed}, make, run`, `type T\n    = ${first} Int${more && "\n    | " + more}`,
  `make : Int -> T\nmake =\n    ${first}`, `run : T -> Int\nrun t =\n    case t of\n        ${first} n ->\n            n${more && `\n\n        ${more} ->\n            0`}`);
const NAMES_T = user("import Lib exposing (T)", "h : T -> Lib.T\nh t =\n    t", int("g", "Lib.run (h (Lib.make 1))"));

test("(n) reused: a new constructor of an opaque type that it writes", () => {
  editLib({ before: withType("T", "A"), after: withType("T", "A", "B"), user: NAMES_T, ...REUSED });
});

test("(n) reused: a new constructor of an open type of which it writes only the type", () => {
  editLib({ before: withType("T(..)", "A"), after: withType("T(..)", "A", "B"), user: NAMES_T, ...REUSED });
});

test("(n) reused: the same when a constructor has the type's name", () => {
  editLib({ before: withType("T(..)", "T"), after: withType("T(..)", "T", "B"), user: NAMES_T, ...REUSED });
});

test("(n) reused: a new value is exposed, and the importer uses nothing of the import", () => {
  const text = (exposes) => lib(exposes, int("a"), int("b"));
  editLib({ before: text("a"), after: text("a, b"), user: user("import Lib", int("g")), ...REUSED });
});

// Main -> User -> Lib and Other -> Lib, built, then an edit of Lib that User cannot see and a build of Other,
// so that User's entry is behind Lib. `eci` is Lib's interface file.
function behindLib() {
  const text = (exposes) => lib(exposes, int("a"), int("b"));
  const dir = project({
    Lib: text("a"), User: user("import Lib", int("g", "Lib.a")), Main: USER_MAIN,
    Other: "module Other exposing (main)\n\nimport Html\nimport Lib\n\n\nmain =\n    Html.text (String.fromInt Lib.a)\n",
  });
  passes(build(dir), "build 1, of Main");
  write(dir, "Lib", text("a, b"));
  passes(build(dir, { entry: "Other" }), "build 2, of Other");
  return { dir, eci: stuff(dir, "Lib.eci"), before: ecots(dir) };
}

test("(n) an interface that must be looked into and cannot be read is made again", () => {
  const { dir, eci, before } = behindLib();
  const good = fs.readFileSync(eci);
  fs.writeFileSync(eci, "garbage");
  const r = build(dir);
  passes(r, "build 3, of Main, with a corrupt Lib.eci");
  assert.deepStrictEqual(written(before, ecots(dir)), ["Lib"]);
  assert.deepStrictEqual(fs.readFileSync(eci), good);
  assertAsClean(dir, r, "build 3");
  fs.rmSync(dir, { recursive: true });
});

// An entry that got the new hash is up to date without a look into the interface, so a corrupt one is not seen.
test("(n) the interface is looked into once: the entry of a reused module gets the new hash", () => {
  const { dir, eci, before } = behindLib();
  passes(build(dir), "build 3, of Main");
  fs.writeFileSync(eci, "garbage");
  passes(build(dir), "build 4, with a corrupt Lib.eci");
  assert.deepStrictEqual(written(before, ecots(dir)), []);
  fs.rmSync(dir, { recursive: true });
});

test("(n) the same when the build that compiled the import reused the importer", () => {
  const text = (exposes) => lib(exposes, int("a"), int("b"));
  const dir = project({ Lib: text("a"), User: user("import Lib", int("g", "Lib.a")), Main: USER_MAIN });
  passes(build(dir), "build 1");
  const before = ecots(dir);
  write(dir, "Lib", text("a, b"));
  passes(build(dir), "build 2");
  passes(build(dir), "build 3");
  fs.writeFileSync(stuff(dir, "Lib.eci"), "garbage");
  passes(build(dir), "build 4, with a corrupt Lib.eci");
  assert.deepStrictEqual(written(before, ecots(dir)), ["Lib"]);
  // A later edit that User does see is compared with the part it was compiled against.
  write(dir, "Lib", text("a, b").replace("a : Int\na =\n    1", 'a : String\na =\n    "a"'));
  failsWithTypeMismatch(build(dir), "build 5");
  fs.rmSync(dir, { recursive: true });
});

test("(n) a new constructor is missing from a case", () => {
  editLib({
    before: withType("T(..)", "A"), after: withType("T(..)", "A", "B"),
    user: user("import Lib", int("g", "case Lib.make 1 of\n        Lib.A n ->\n            n")), fails: /MISSING PATTERNS/,
  });
});

test("(n) compiled again: a value that it uses has another type", () => {
  editLib({
    before: lib("a", int("a")), after: lib("a", 'a : String\na =\n    "a"'),
    user: user("import Lib", "h =\n    Lib.a", int("g")),
  });
});

test("(n) the same, when the importer cannot use the new type", () => {
  editLib({
    before: lib("a", int("a")), after: lib("a", 'a : String\na =\n    "a"'),
    user: user("import Lib", int("g", "Lib.a")), fails: /TYPE MISMATCH/,
  });
});

test("(n) a type variable that is renamed to comparable", () => {
  const text = (v) => lib("same", `same : ${v} -> ${v} -> Int\nsame _ _ =\n    1`);
  editLib({ before: text("a"), after: text("comparable"), user: user("import Lib", int("g", "Lib.same identity identity")), fails: /TYPE MISMATCH/ });
});

// `r` of a record alias with the fields `fields`.
const withAlias = (...fields) => lib("R, r, rx", `type alias R =\n    { ${fields.map((f) => f + " : Int").join(", ")} }`,
  `r : R\nr =\n    { ${fields.map((f) => f + " = 1").join(", ")} }`, "rx : R -> Int\nrx v =\n    v.x");

test("(n) compiled again: a new field of an alias, when it uses only values of that type", () => {
  editLib({ before: withAlias("x"), after: withAlias("a", "x"), user: user("import Lib", "h =\n    Lib.r", int("g", "Lib.rx h")) });
});

test("(n) the same with a module between them", () => {
  editLib({
    before: withAlias("x"), after: withAlias("a", "x"),
    others: { Mid: moduleText("Mid", "m, run", "import Lib", "m : Lib.R\nm =\n    Lib.r", "run : Lib.R -> Int\nrun =\n    Lib.rx") },
    user: user("import Mid", "h =\n    Mid.m", int("g", "Mid.run h")),
  });
});

const OPEN_BOTH = "import Lib exposing (..)\nimport Lib2 exposing (..)";

test("(n) a clash of two values, imported with exposing (..)", () => {
  const text = (exposes) => lib(exposes, int("x"), int("y"));
  editLib({ before: text("y"), after: text("x, y"), others: { Lib2: lib2("x", int("x")) }, user: user(OPEN_BOTH, int("g", "x + y")), fails: /AMBIGUOUS NAME/ });
});

test("(n) a clash of two types", () => {
  const text = (exposes) => lib(exposes, "type Z\n    = Z1", int("y"));
  editLib({
    before: text("y"), after: text("Z, y"), others: { Lib2: lib2("Z", "type Z\n    = Z2") },
    user: user(OPEN_BOTH, "h : Z -> Int\nh _ =\n    1", int("g", "y")), fails: /AMBIGUOUS NAME/,
  });
});

const CTOR_CLASH = {
  before: lib("T(..), y", "type T\n    = A", int("y")), after: lib("T(..), y", "type T\n    = A\n    | Z", int("y")),
  others: { Lib2: lib2("U(..)", "type U\n    = Z") }, fails: /AMBIGUOUS NAME/,
};

test("(n) a clash of two constructors in an expression", () => {
  editLib({ ...CTOR_CLASH, user: user(OPEN_BOTH, "h =\n    Z", int("g", "y")) });
});

test("(n) a clash of two constructors in a pattern", () => {
  editLib({ ...CTOR_CLASH, user: user(OPEN_BOTH, "h u =\n    case u of\n        Z ->\n            1", int("g", "y")) });
});

test("(n) a clash of two values under one prefix", () => {
  const text = (exposes) => lib(exposes, int("x"), int("y"));
  editLib({
    before: text("y"), after: text("x, y"), others: { Lib2: lib2("x", int("x")) },
    user: user("import Lib as L\nimport Lib2 as L", int("g", "L.x + L.y")), fails: /AMBIGUOUS NAME/,
  });
});

test("(n) no clash with a name of its own", () => {
  const text = (exposes) => lib(exposes, int("x"), int("y"));
  editLib({ before: text("y"), after: text("x, y"), others: { Lib2: lib2("x", int("x", 3)) }, user: user(OPEN_BOTH, int("x", 2), int("g", "x + y")), anyModules: true });
});

test("(n) a value that is only listed in its import is not exposed any more", () => {
  const text = (exposes) => lib(exposes, int("x"), int("y"));
  editLib({ before: text("x, y"), after: text("y"), user: user("import Lib exposing (x)", int("g", "Lib.y")), fails: /BAD IMPORT/ });
});

test("(n) an error that an edit of the import made is reported until it is gone", () => {
  const text = (a, b) => lib("a, b", a, int("b", b));
  const dir = project({ Lib: text(int("a"), 1), User: user("import Lib", int("g", "Lib.a")), Main: USER_MAIN });
  passes(build(dir), "build 1");
  const broken = 'a : String\na =\n    "a"';
  write(dir, "Lib", text(broken, 1));
  failsWithTypeMismatch(build(dir), "build 2");
  write(dir, "Lib", text(broken, 2));
  failsWithTypeMismatch(build(dir), "build 3");
  write(dir, "Lib", text(broken, 2) + "\n\ntype alias P =\n    { x : Int }\n");
  failsWithTypeMismatch(build(dir), "build 4");
  write(dir, "Lib", text(int("a", 5), 2));
  const r = build(dir);
  passes(r, "build 5");
  assertAsClean(dir, r, "build 5");
  fs.rmSync(dir, { recursive: true });
});

// ---- (u): the files of another compiler ----

const CORRUPT_FILE = /Corrupt File/;

// The compiler with an older version of the format of typed graphs. It writes the same layout under that version.
function olderCompiler(dir) {
  const source = fs.readFileSync(GUIDA, "utf8");
  const older = source.replace(/(typedGraphFormatVersion = )(\d+);/, (_, name, version) => `${name}${version - 1};`);
  assert.notStrictEqual(older, source, "the version of the format is not found in the compiler");
  const file = path.join(dir, "older.js");
  fs.writeFileSync(file, older);
  return file;
}

// The project's own files are d.dat and the .ecot files; those of its packages are typed-artifacts.dat in the ECO_HOME.
test("(u) what a compiler with another format of typed graphs wrote is made again, and nothing is said of it", () => {
  const dir = project(CHAIN);
  const home = path.join(dir, "eco-home");
  const realHome = process.env.ECO_HOME || path.join(os.homedir(), ".eco");
  if (fs.existsSync(realHome)) fs.cpSync(realHome, home, { recursive: true });
  passes(build(dir, { home, guida: olderCompiler(dir) }), "build 1");
  const before = ecots(dir);
  const packages = path.join(home, fs.readdirSync(path.join(dir, "eco-stuff"))[0], "packages", "elm");
  const typed = () => fs.readdirSync(packages).flatMap((p) => fs.readdirSync(path.join(packages, p)).map((v) => mtime(path.join(packages, p, v, "typed-artifacts.dat"))));
  const packagesBefore = typed();
  const r = build(dir, { home });
  passes(r, "build 2");
  assert.doesNotMatch(r.out, CORRUPT_FILE);
  assert.deepStrictEqual(written(before, ecots(dir)), ["Kk", "Main", "Mid", "Util"]);
  assert.notDeepStrictEqual(typed(), packagesBefore, "no package was made again: nothing was tested");
  assertAsClean(dir, r, "build 2", { home });
  fs.rmSync(dir, { recursive: true });
});

test("(u) a damaged d.dat of the version of now is reported and made again", () => {
  const dir = project(CHAIN);
  passes(build(dir), "build 1");
  const file = stuff(dir, "d.dat");
  fs.writeFileSync(file, fs.readFileSync(file).subarray(0, 40));
  const r = build(dir);
  passes(r, "build 2");
  assert.match(r.out, CORRUPT_FILE);
  assertAsClean(dir, r, "build 2");
  fs.rmSync(dir, { recursive: true });
});

// ---- what is reused ----

test("a build with no edit compiles nothing", () => {
  const dir = project(CHAIN);
  passes(build(dir), "build 1");
  const before = ecots(dir);
  assert.deepStrictEqual(Object.keys(before).sort(), ["Kk", "Main", "Mid", "Util"]);
  passes(build(dir), "build 2");
  assert.deepStrictEqual(written(before, ecots(dir)), []);
  fs.rmSync(dir, { recursive: true });
});

test("an importer is reused when its import's interface is again the one it was compiled against", () => {
  const dir = project(CHAIN);
  passes(build(dir), "build 1");
  const before = ecots(dir);
  write(dir, "Util", UTIL_FLOAT);
  failsWithTypeMismatch(build(dir), "build 2");
  write(dir, "Util", UTIL_INT);
  const r = build(dir);
  assertAsClean(dir, r, "build 3");
  assert.deepStrictEqual(written(before, ecots(dir)), ["Util"]);
  fs.rmSync(dir, { recursive: true });
});
