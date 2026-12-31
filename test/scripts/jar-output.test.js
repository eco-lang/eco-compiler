// `eco make --output=x.jar` through the JavaScript-hosted compiler (plans/jvm-phase2-08-driver.md,
// T-DRIVER host 1). The program is test/elm/src/AddTest.elm, built in a throwaway project with
// test/elm's elm.json and a link to its src/.
//
// Always run (no JVM tools needed; `run-compiler-io-tests` runs this file):
//   - test/jvm/eco-jvm-profile.json is the JSON the compiler embeds as Config.jvmProfile (the copy
//     in compiler/tests/Compiler/ConfigJvmProfileTest.elm, which checks it against the constant);
//   - without eco-jvmc the build fails with the JVM LOWERING ERROR report and keeps its MLIR;
//   - a project eco-config.json that sets a profile key the other way gives a warning, not an error;
//   - a jar build uses its own build dir (eco-stuff/<v>/jvm), so a later default build of the same
//     project recompiles nothing.
// Run when eco-jvmc, the runtime jar and java exist (`run-jar-output-tests` builds them):
//   - the jar runs with `java -jar` and prints what the program logs, with no JVM warning;
//   - its manifest has Main-Class and no Enable-Native-Access (the kernels make no native calls);
//   - building it twice gives the same bytes;
//   - it equals eco-jvmc --bundle-runtime run by hand on the MLIR that `--output=x.mlir
//     --config=test/jvm/eco-jvm-profile.json` writes (driver = tool, profile = embedded profile);
//   - a missing runtime jar fails with the JVM LOWERING ERROR report.
// Environment: GUIDA_JS_PATH (default build/compiler/build-xhr/bin/guida.js), ECO_BUILD_DIR
// (default build/), ECO_JAVA (default <build>/toolchain/jdk/bin/java). ECO_* variables other than
// ECO_HOME are removed from the compiler's environment.
// Run: cmake --build build --target run-jar-output-tests, or node --test test/scripts/jar-output.test.js
"use strict";
const test = require("node:test");
const assert = require("node:assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");

const ROOT = path.resolve(__dirname, "../..");
const ECO = path.join(ROOT, "compiler/bin/index.js");
const BUILD = process.env.ECO_BUILD_DIR || path.join(ROOT, "build");
const GUIDA = process.env.GUIDA_JS_PATH || path.join(BUILD, "compiler/build-xhr/bin/guida.js");
const JVMC = path.join(BUILD, "runtime/src/codegen/jvm/eco-jvmc");
const RUNTIME_JAR = path.join(BUILD, "jvm/eco-runtime.jar");
const JAVA = process.env.ECO_JAVA || path.join(BUILD, "toolchain/jdk/bin/java");
const PROFILE = path.join(ROOT, "test/jvm/eco-jvm-profile.json");
const HAVE_JVM = [JVMC, RUNTIME_JAR, JAVA].every((f) => fs.existsSync(f));
const jvmOnly = HAVE_JVM ? {} : { skip: "eco-jvmc, eco-runtime.jar or java not built" };

function clean(out) {
  return out.replace(/\x1b\[[0-9;]*m/g, "");
}

// A fresh project: test/elm's elm.json and a link to its sources.
function project(tag) {
  const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), `eco-jar-${tag}-`)));
  fs.copyFileSync(path.join(ROOT, "test/elm/elm.json"), path.join(dir, "elm.json"));
  fs.symlinkSync(path.join(ROOT, "test/elm/src"), path.join(dir, "src"));
  return dir;
}

// The compiler's environment: only ECO_HOME of the ECO_* variables, plus `extra`.
function env(extra) {
  const e = {};
  for (const [k, v] of Object.entries(process.env)) {
    if (!k.startsWith("ECO_") || k === "ECO_HOME") e[k] = v;
  }
  e.GUIDA_JS_PATH = GUIDA;
  return Object.assign(e, extra || {});
}

function make(cwd, args, extraEnv, guida) {
  const e = env(extraEnv);
  if (guida) e.GUIDA_JS_PATH = guida;
  const r = spawnSync(process.execPath, [ECO, "make", ...args], {
    cwd, env: e, encoding: "utf8", timeout: 600000, maxBuffer: 1 << 26,
  });
  return { status: r.status, out: clean(r.stdout || ""), err: clean(r.stderr || "") };
}

// A copy of the compiler bundle outside the build tree, so that eco-jvmc is not found beside it.
let isolated = null;
function isolatedGuida() {
  if (!isolated) {
    const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "eco-jar-guida-")));
    isolated = path.join(dir, "guida.js");
    fs.copyFileSync(GUIDA, isolated);
  }
  return isolated;
}
// No eco-jvmc anywhere: the isolated bundle, ECO_JVMC unset, PATH holding only node's directory.
const NO_JVMC = { PATH: path.dirname(process.execPath) };

function stuffDir(proj) {
  const base = path.join(proj, "eco-stuff");
  return path.join(base, fs.readdirSync(base)[0]);
}

// ---- always ----

test("the profile file is the JSON the compiler embeds", () => {
  const src = fs.readFileSync(path.join(ROOT, "compiler/tests/Compiler/ConfigJvmProfileTest.elm"), "utf8");
  const m = /-- BEGIN test\/jvm\/eco-jvm-profile\.json\s*"""([\s\S]*?)"""/.exec(src);
  assert.ok(m, "ConfigJvmProfileTest.elm has no profile copy between its markers");
  assert.deepStrictEqual(JSON.parse(m[1]), JSON.parse(fs.readFileSync(PROFILE, "utf8")));
});

test("without eco-jvmc the build fails with the JVM lowering report and leaves no MLIR", () => {
  const p = project("nojvmc");
  const r = make(p, ["src/AddTest.elm", "--output=app.jar"], NO_JVMC, isolatedGuida());
  assert.notStrictEqual(r.status, 0);
  const all = r.out + r.err;
  assert.match(all, /-- JVM LOWERING ERROR/);
  assert.match(all, /Eco\.NativeDriver\.lowerToJar: eco-jvmc not found \(set ECO_JVMC\)/);
  assert.ok(!fs.existsSync(path.join(p, "app.jar")));
  const temporary = () => fs.readdirSync(path.join(stuffDir(p), "jvm/build"));
  assert.deepStrictEqual(temporary(), [], "the temporary MLIR is removed");
  // Those of builds that were killed: one of two days ago goes, one of now may be in use.
  const old = path.join(stuffDir(p), "jvm/build/eco-app.jar-1.mlir");
  const twoDaysAgo = Date.now() / 1000 - 2 * 24 * 60 * 60;
  fs.writeFileSync(old, "");
  fs.utimesSync(old, twoDaysAgo, twoDaysAgo);
  fs.writeFileSync(path.join(stuffDir(p), "jvm/build/eco-app.jar-2.mlir"), "");
  assert.notStrictEqual(make(p, ["src/AddTest.elm", "--output=app.jar"], NO_JVMC, isolatedGuida()).status, 0);
  assert.deepStrictEqual(temporary(), ["eco-app.jar-2.mlir"]);
});

test("a profile key set the other way in eco-config.json is a warning, not an error", () => {
  const p = project("warn");
  fs.writeFileSync(path.join(p, "eco-config.json"),
    JSON.stringify({ repr: { taggedUnions: true }, list: { chunks: false }, inline: { report: false } }));
  const r = make(p, ["src/AddTest.elm", "--output=app.jar"], NO_JVMC, isolatedGuida());
  assert.match(r.err, new RegExp("eco: ignoring repr\\.taggedUnions=true from " + p.replace(/[.*+?^${}()|[\]\\]/g, "\\$&") +
    "/eco-config\\.json for \\.jar output \\(the JVM backend needs false\\)\\."));
  assert.match(r.err, /eco: ignoring list\.chunks=false from .* \(the JVM backend needs true\)\./);
  assert.strictEqual((r.err.match(/eco: ignoring/g) || []).length, 2, "only the two forced keys warn:\n" + r.err);
  // The build itself went on to the lowering (which fails here only for want of eco-jvmc).
  assert.match(r.out + r.err, /JVM LOWERING ERROR/);
});

// The MLIR builds here are optimized (`--optimize --debug`, as every test build is; CLAUDE.md), so
// they use the build dir itself, like the jar build's settings (Make.settingsMode); a dev-mode build
// would keep its modules in eco-stuff/<v>/dev instead. An optimized build keeps modules only with
// --incremental=on.
test("a jar build has its own build dir and leaves the default one's cache alone", () => {
  const p = project("builddir");
  const first = make(p, ["src/AddTest.elm", "--optimize", "--debug", "--incremental=on", "--output=app.mlir"]);
  assert.strictEqual(first.status, 0, first.out + first.err);
  const stuff = stuffDir(p);
  const snapshot = () => Object.fromEntries(fs.readdirSync(stuff)
    .filter((f) => /\.(eci|ecot|eco)$/.test(f))
    .map((f) => [f, fs.statSync(path.join(stuff, f)).mtimeMs]));
  const before = snapshot();
  assert.ok(Object.keys(before).length > 0, "the default build wrote module artifacts");
  make(p, ["src/AddTest.elm", "--output=app.jar"], NO_JVMC, isolatedGuida());
  assert.ok(fs.existsSync(path.join(stuff, "jvm")), "the jar build used eco-stuff/<v>/jvm");
  const again = make(p, ["src/AddTest.elm", "--optimize", "--debug", "--incremental=on", "--output=app.mlir"]);
  assert.strictEqual(again.status, 0, again.out + again.err);
  assert.deepStrictEqual(snapshot(), before, "the default build dir's modules were not rebuilt");
});

// ---- with eco-jvmc, the runtime jar and java ----

let built = null;
function builtJar() {
  if (!built) {
    const p = project("run");
    const r = make(p, ["src/AddTest.elm", "--output=out/app.jar"]);
    assert.strictEqual(r.status, 0, r.out + r.err);
    built = { proj: p, jar: path.join(p, "out/app.jar"), report: r };
  }
  return built;
}

test("the jar runs with java -jar, with no JVM warning", jvmOnly, () => {
  const { jar, report } = builtJar();
  assert.match(report.out, /AddTest ───> out\/app\.jar/);
  assert.match(report.out, /Run it with: java -jar out\/app\.jar/);
  const r = spawnSync(JAVA, ["-jar", jar], { encoding: "utf8", timeout: 120000 });
  assert.strictEqual(r.status, 0, r.stderr);
  assert.match(r.stdout + r.stderr, /AddTest: 42/);
  assert.doesNotMatch(r.stderr, /WARNING/);
});

test("the manifest has Main-Class and no Enable-Native-Access", jvmOnly, () => {
  const bytes = fs.readFileSync(builtJar().jar).toString("latin1");
  assert.match(bytes, /Main-Class: eco\.program\.Main\r\n/);
  assert.doesNotMatch(bytes, /Enable-Native-Access/);
});

test("building the jar twice gives the same bytes", jvmOnly, () => {
  const { proj, jar } = builtJar();
  const r = make(proj, ["src/AddTest.elm", "--output=again.jar"]);
  assert.strictEqual(r.status, 0, r.out + r.err);
  assert.ok(fs.readFileSync(jar).equals(fs.readFileSync(path.join(proj, "again.jar"))));
});

test("the jar equals eco-jvmc on the MLIR of the profile file", jvmOnly, () => {
  const { proj, jar } = builtJar();
  const r = make(proj, ["src/AddTest.elm", "--optimize", "--debug", "--output=prof.mlir", "--config=" + PROFILE, "--builddir=prof"]);
  assert.strictEqual(r.status, 0, r.out + r.err);
  const t = spawnSync(JVMC, [path.join(proj, "prof.mlir"), "-o", path.join(proj, "tool.jar"),
    "--bundle-runtime", RUNTIME_JAR], { encoding: "utf8" });
  assert.strictEqual(t.status, 0, t.stderr);
  assert.ok(fs.readFileSync(jar).equals(fs.readFileSync(path.join(proj, "tool.jar"))),
    "driver jar and tool jar differ");
});

test("a missing runtime jar is a JVM lowering error", jvmOnly, () => {
  const p = project("noruntime");
  const r = make(p, ["src/AddTest.elm", "--output=app.jar"], { ECO_JVM_RUNTIME_JAR: "/nonexistent/eco-runtime.jar" });
  assert.notStrictEqual(r.status, 0);
  assert.match(r.out + r.err, /-- JVM LOWERING ERROR/);
  assert.match(r.out + r.err,
    /Eco\.NativeDriver\.lowerToJar: eco-jvmc: eco-runtime\.jar not found at \/nonexistent\/eco-runtime\.jar \(set ECO_JVM_RUNTIME_JAR\)/);
});
