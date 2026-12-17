// JS kernel overrides (plans/js-kernel-overrides.md): what eco's JavaScript backend emits between the
// kernel code and the Elm code, and the source-map offset that must count it.
//
// The programs are compiled with the Stage 1 compiler (compiler/bin/index.js running guida.js) in a
// private ECO_HOME, as cli-sourcemap-sources.test.js does, because `eco make --sourcemaps` needs an
// `st.src` link in each package.
//
// Run: node --test test/scripts/js-kernel-overrides.test.js   (target run-js-kernel-override-tests)
"use strict";
const test = require("node:test");
const assert = require("node:assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");

const REPO = path.resolve(__dirname, "../..");
const ECO = path.join(REPO, "compiler/bin/index.js");
const ELM_JSON = {
  type: "application",
  "source-directories": ["src"],
  "elm-version": "0.19.1",
  dependencies: {
    direct: { "elm/bytes": "1.0.8", "elm/core": "1.0.5", "elm/html": "1.0.0", "elm/json": "1.1.3" },
    indirect: { "elm/virtual-dom": "1.0.3" },
  },
  "test-dependencies": { direct: {}, indirect: {} },
};

// A private eco home with the dependencies of `elmJson` copied from the real one, each with an `st.src`
// link. A local package (eco/system, eco/experimental) is passed with --local-package and is not copied.
function privateEcoHome(elmJson) {
  const realHome = process.env.ECO_HOME || path.join(os.homedir(), ".eco");
  const home = fs.mkdtempSync(path.join(os.tmpdir(), "eco-ko-home-"));
  const deps = Object.assign({}, elmJson.dependencies.direct, elmJson.dependencies.indirect);
  for (const ver of fs.readdirSync(realHome)) {
    const pkgs = path.join(realHome, ver, "packages");
    if (!fs.existsSync(pkgs)) continue;
    for (const [name, version] of Object.entries(deps)) {
      const src = path.join(pkgs, name, version);
      if (!fs.existsSync(src)) continue;
      const dst = path.join(home, ver, "packages", name, version);
      fs.mkdirSync(path.dirname(dst), { recursive: true });
      fs.cpSync(src, dst, { recursive: true });
      fs.symlinkSync("src", path.join(dst, "st.src"));
    }
  }
  return home;
}

const ecoHomes = new Map();

// Compiles `main` (the text of src/Main.elm) with `elmJson` and returns the generated JavaScript.
// `files` maps further paths below the project directory (such as src/Eco/Kernel/X.js) to their text.
function compile(main, extraArgs = [], elmJson = ELM_JSON, files = {}) {
  const key = JSON.stringify(elmJson.dependencies);
  if (!ecoHomes.has(key)) ecoHomes.set(key, privateEcoHome(elmJson));
  const ecoHome = ecoHomes.get(key);
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "eco-ko-"));
  fs.writeFileSync(path.join(dir, "elm.json"), JSON.stringify(elmJson, null, 4));
  fs.mkdirSync(path.join(dir, "src"));
  fs.writeFileSync(path.join(dir, "src/Main.elm"), main);
  for (const [file, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(dir, file)), { recursive: true });
    fs.writeFileSync(path.join(dir, file), text);
  }
  const env = Object.assign({}, process.env, { ECO_HOME: ecoHome });
  const make = spawnSync(process.execPath, [ECO, "make", "src/Main.elm", "--output=o.js", ...extraArgs],
    { cwd: dir, env, encoding: "utf8", timeout: 300000 });
  assert.strictEqual(make.status, 0, make.stdout + make.stderr);
  return fs.readFileSync(path.join(dir, "o.js"), "utf8");
}

// Decodes a source map's `mappings` into [generatedLine (1-based), sourceIndex, sourceLine (1-based)].
function decodeMappings(map) {
  const chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const vlq = (s) => {
    const out = [];
    let v = 0;
    let shift = 0;
    for (const c of s) {
      let d = chars.indexOf(c);
      const more = d & 32;
      d &= 31;
      v += d << shift;
      if (more) shift += 5;
      else {
        out.push(v & 1 ? -(v >> 1) : v >> 1);
        v = 0;
        shift = 0;
      }
    }
    return out;
  };
  const result = [];
  let src = 0;
  let line = 0;
  map.mappings.split(";").forEach((segments, gen) => {
    if (!segments) return;
    for (const seg of segments.split(",")) {
      const d = vlq(seg);
      if (d.length >= 4) {
        src += d[1];
        line += d[2];
        result.push([gen + 1, src, line + 1]);
      }
    }
  });
  return result;
}

const SOURCE_MAP_MAIN = `module Main exposing (main)

import Html exposing (text)


markerValue : Int -> Int
markerValue n =
    n * 7919


main =
    text (String.fromInt (markerValue 3))
`;

test("source map points an Elm line at the generated line that holds it", () => {
  const js = compile(SOURCE_MAP_MAIN, ["--sourcemaps"]);
  const lines = js.split("\n");
  const generated = lines.findIndex((l) => l.includes("7919")) + 1;
  assert.ok(generated > 0, "the marker expression is not in the output");
  const m = js.match(/sourceMappingURL=data:application\/json;base64,(\S+)/);
  assert.ok(m, "no inline source map");
  const map = JSON.parse(Buffer.from(m[1], "base64").toString("utf8"));
  const main = map.sources.findIndex((s) => /Main/.test(s));
  assert.ok(main >= 0, "no Main source in " + JSON.stringify(map.sources));
  // Main.elm line 8 is `n * 7919`.
  const mapped = decodeMappings(map).filter(([, s, l]) => s === main && l === 8).map(([g]) => g);
  assert.ok(mapped.length > 0, "Main.elm line 8 has no mapping");
  assert.deepStrictEqual([...new Set(mapped)], [generated],
    "Main.elm line 8 maps to generated line(s) " + [...new Set(mapped)].join(",") + ", but it is on line " + generated);
});

const MARKER = require("../../compiler/scripts/kernel-overrides-lib.js").MARKER;

// Runs the compiled program `js` in this process and returns its `Elm` object.
function load(js) {
  const scope = {};
  new Function(js).call(scope);
  return scope.Elm;
}

const count = (text, needle) => text.split(needle).length - 1;

// A worker with Bytes ports both ways: it sends `héllo €` out as Bytes, and decodes the Bytes it
// receives as a String, which it sends back. Out uses _Json_encodeBytes, in uses _Json_decodeBytes
// (BytesForPorts.js), and decoding uses the rebound _Bytes_read_string (BytesReadString.js).
const PORTS_MAIN = `port module Main exposing (main)

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode


port bytesOut : Bytes -> Cmd msg


port stringOut : String -> Cmd msg


port bytesIn : (Bytes -> msg) -> Sub msg


main : Program () () Bytes
main =
    Platform.worker
        { init = \\_ -> ( (), bytesOut (Encode.encode (Encode.string "h\u{00E9}llo \u{20AC}")) )
        , update =
            \\bytes model ->
                ( model
                , stringOut
                    (Decode.decode (Decode.string (Bytes.width bytes)) bytes |> Maybe.withDefault "<none>")
                )
        , subscriptions = \\_ -> bytesIn identity
        }
`;

test("a program using the Bytes and Json kernels gets both overrides once, and they work", async () => {
  const js = compile(PORTS_MAIN);
  assert.strictEqual(count(js, MARKER), 1, "the override marker must appear once");
  assert.strictEqual(count(js, "\n_Bytes_read_string = F3("), 1, "BytesReadString.js must be emitted once");
  assert.strictEqual(count(js, "\nvar _Json_decodeBytes = "), 1, "BytesForPorts.js must be emitted once");
  // Every kernel definition comes before the marker, every Elm definition after it.
  const at = js.indexOf(MARKER);
  assert.ok(js.indexOf("\nvar _Bytes_read_string = ") < at, "the stock definition precedes the override");
  assert.ok(js.indexOf("\nvar $") > at, "no Elm definition precedes the override section");

  const app = load(js).Main.init();
  const out = await new Promise((resolve) => app.ports.bytesOut.subscribe(resolve));
  assert.ok(out instanceof Uint8Array, "a Bytes port gives a Uint8Array");
  assert.strictEqual(Buffer.from(out).toString("utf8"), "h\u00e9llo \u20ac");
  const back = new Promise((resolve) => app.ports.stringOut.subscribe(resolve));
  app.ports.bytesIn.send(new Uint8Array(Buffer.from("a\u00e9\u20ac\ud834\udd1e", "utf8")));
  assert.strictEqual(await back, "a\u00e9\u20ac\ud834\udd1e", "the rebound _Bytes_read_string decodes 1- to 4-byte UTF-8");
});

const NO_BYTES_MAIN = `module Main exposing (main)


main : Program () () ()
main =
    Platform.worker
        { init = \\_ -> ( (), Cmd.none )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
`;

test("a program without the Bytes kernel gets no _Bytes_read_string override", () => {
  const js = compile(NO_BYTES_MAIN);
  assert.strictEqual(count(js, "_Bytes_read_string"), 0, "no Bytes kernel, so no Bytes override");
  assert.strictEqual(count(js, "\nvar _Json_decodeBytes = "), 1, "the Json kernel is in every program, so BytesForPorts.js is");
  load(js).Main.init();
});

// ====== A kernel in a kernel application's own source directory ======

// plans/eco-0.3.0-elm-exp-issue-fixes.md F7 (reduced from spikes/tensor-max): a kernel application
// (`--kernel-package`) whose src/ holds Eco/Kernel/Probe.js and a module calling it. The JS backend
// crashed with "Map.!: given key is not an element in the map": Builder.Build parsed the kernel file
// only to check it, so the generated graph had no node for it.
const LOCAL_KERNEL_FILES = {
  "src/Eco/Kernel/Probe.js": `/*

import Elm.Kernel.Utils exposing (Tuple2)

*/

var _Probe_scale = F2(function(k, n)
{
	return __Utils_Tuple2(k * n + 1, 'local kernel');
});
`,
  "src/Probe.elm": `module Probe exposing (scale)

import Eco.Kernel.Probe


scale : Int -> Int -> ( Int, String )
scale k n =
    Eco.Kernel.Probe.scale k n
`,
};

const LOCAL_KERNEL_MAIN = `port module Main exposing (main)

import Probe


port results : ( Int, String ) -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \\_ -> ( (), results (Probe.scale 6 7) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
`;

for (const [label, args] of [["development", []], ["--optimize", ["--optimize"]]]) {
  test(`a kernel application's own kernel module is linked into a ${label} build`, async () => {
    const js = compile(LOCAL_KERNEL_MAIN, [...args, "--kernel-package", "eco/local-kernel-test"], ELM_JSON,
      LOCAL_KERNEL_FILES);
    assert.strictEqual(count(js, "\nvar _Eco_Probe_scale = "), 1, "the local kernel's code must be emitted once (an Eco.Kernel module's names take the _Eco_ prefix)");
    const app = load(js).Main.init();
    const got = await new Promise((resolve) => app.ports.results.subscribe(resolve));
    assert.deepStrictEqual(got, [43, "local kernel"]);
  });
}

// ====== SeqDict `==` (compiler/kernel-overrides/SeqDictEquality.js, plans/js-kernel-overrides.md §5) ======

// test/eco-system's dependencies, with eco/system and eco/experimental as local packages, as
// run-js-e2e.js compiles it.
const SYSTEM_ELM_JSON = JSON.parse(fs.readFileSync(path.join(REPO, "test/eco-system/elm.json"), "utf8"));
const SYSTEM_PACKAGE = ["--local-package", "eco/system=" + path.join(REPO, "system-kernel"),
    "--local-package", "eco/experimental=" + path.join(REPO, "experimental-kernel")];

// No Debug (--optimize rejects it): the results go out through a port. `checks` is a top-level value,
// built when the program loads, after the override section.
const SEQDICT_EQ_MAIN = `port module Main exposing (main)

import SeqDict
import SeqSet


port results : List Bool -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \\_ -> ( (), results checks )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }


checks : List Bool
checks =
    let
        withHole =
            SeqDict.fromList [ ( 1, "a" ), ( 2, "b" ), ( 3, "c" ) ] |> SeqDict.remove 2

        withoutHole =
            SeqDict.fromList [ ( 1, "a" ), ( 3, "c" ) ]

        compacted =
            List.foldl SeqDict.remove (SeqDict.fromList (List.map (\\i -> ( i, i )) (List.range 1 1000))) (List.range 1 900)

        fresh =
            SeqDict.fromList (List.map (\\i -> ( i, i )) (List.range 901 1000))
    in
    [ withHole == withoutHole
    , withoutHole == SeqDict.fromList [ ( 3, "c" ), ( 1, "a" ) ]
    , withHole == SeqDict.fromList [ ( 1, "a" ), ( 3, "x" ) ]
    , ( withHole, [ withHole ] ) == ( withoutHole, [ withoutHole ] )
    , SeqSet.remove 2 (SeqSet.fromList [ 1, 2, 3 ]) == SeqSet.fromList [ 1, 3 ]
    , SeqSet.fromList [ 1, 2 ] == SeqSet.fromList [ 2, 1 ]
    , SeqDict.get withoutHole (SeqDict.singleton withHole "s") == Just "s"
    , compacted == fresh
    , Just withHole /= Just withoutHole
    ]
`;

// hole, order, value, nested, SeqSet hole, SeqSet order, SeqDict key, compacted, /=
const SEQDICT_EQ_EXPECTED = [true, false, false, true, true, false, true, true, false];

for (const [label, args] of [["development", []], ["--optimize", ["--optimize"]]]) {
  test(`SeqDict == compares entries in a ${label} build`, async () => {
    const js = compile(SEQDICT_EQ_MAIN, [...args, ...SYSTEM_PACKAGE], SYSTEM_ELM_JSON);
    assert.strictEqual(count(js, "\nvar _KernelOverride_stockEqHelp = _Utils_eqHelp;"), 1, "SeqDictEquality.js must be emitted once");
    if (args.includes("--optimize")) {
      assert.match(js, /\$: -3\b/, "an --optimize build tags SeqDict_elm_builtin -3 (ctorToInt)");
    }
    const app = load(js).Main.init();
    const got = await new Promise((resolve) => app.ports.results.subscribe(resolve));
    assert.deepStrictEqual(got, SEQDICT_EQ_EXPECTED);
  });
}

// ====== Bytes `==` (compiler/kernel-overrides/BytesEquality.js) and Hash.hashed (src/Eco/Kernel/FNV.js) ======

// Bytes compare and hash by content, through a window's own offset; `hashed` follows `==` for lists past
// 16 cells, Dicts of another tree shape, records and tuples, in both build modes (an --optimize build
// tags list cells 1 and has no `$` on tuples). `sameHash` is a SeqSet lookup, which compares hashes first.
const HASHED_MAIN = `port module Main exposing (main)

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode
import Dict
import Hash exposing (hashed)
import SeqSet


port results : List Bool -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \\_ -> ( (), results checks )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }


bytesOf : List Int -> Bytes
bytesOf xs =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 xs))


sameHash : a -> a -> Bool
sameHash a b =
    SeqSet.member b (SeqSet.insert a SeqSet.empty)


checks : List Bool
checks =
    let
        payload =
            List.range 0 39

        reversed =
            bytesOf (List.reverse payload)

        window =
            Decode.decode (Decode.map2 (\\_ b -> b) (Decode.bytes 8) (Decode.bytes 40)) (bytesOf (List.range 1 8 ++ payload))
                |> Maybe.withDefault reversed

        long =
            List.range 0 399

        rebuilt =
            List.foldr (::) [] (List.map identity long)

        dictOf keys =
            Dict.fromList (List.map (\\k -> ( k, String.fromInt k )) keys)

        record =
            { b = 1, a = "x", c = ( 1, [ 2 ] ) }
    in
    [ bytesOf payload == reversed
    , hashed (bytesOf payload) == hashed reversed
    , bytesOf payload == window
    , hashed (bytesOf payload) == hashed window
    , sameHash (bytesOf payload) window
    , hashed long == hashed rebuilt
    , hashed (dictOf long) == hashed (dictOf (List.reverse long))
    , hashed record == hashed { record | b = 1 }
    , hashed ( long, record ) == hashed ( rebuilt, { a = "x", b = 1, c = ( 1, [ 2 ] ) } )
    , hashed long == hashed (List.drop 1 long)
    ]
`;

// different, its Hashed, window, its Hashed, window sameHash, long list, Dict shape, record, tuple, unequal
const HASHED_EXPECTED = [false, false, true, true, true, true, true, true, true, false];

for (const [label, args] of [["development", []], ["--optimize", ["--optimize"]]]) {
  test(`Bytes == and Hash.hashed follow content in a ${label} build`, async () => {
    const js = compile(HASHED_MAIN, [...args, ...SYSTEM_PACKAGE], SYSTEM_ELM_JSON);
    assert.strictEqual(count(js, "\nvar _KernelOverride_bytesStockEqHelp = _Utils_eqHelp;"), 1, "BytesEquality.js must be emitted once");
    const app = load(js).Main.init();
    const got = await new Promise((resolve) => app.ports.results.subscribe(resolve));
    assert.deepStrictEqual(got, HASHED_EXPECTED);
  });
}

// ====== FlatArray `==` (compiler/kernel-overrides/FlatArrayEquality.js) and the FlatArray API ======

// A FlatArray is a JS array in a JS build: `==` must tell a prefix from the whole array, as natively.
// The API results are shown with String.fromInt so that one port carries them all.
const FLATARRAY_MAIN = `port module Main exposing (main)

import Array
import FlatArray exposing (FlatArray)


port results : List String -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \\_ -> ( (), results checks )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }


ints : List Int -> String
ints xs =
    String.join "," (List.map String.fromInt xs)


show : FlatArray Int -> String
show a =
    ints (FlatArray.toList a)


checks : List String
checks =
    let
        a =
            FlatArray.fromList [ 10, 20, 30, 40, 50 ]
    in
    [ show a
    , ints (List.filterMap (\\i -> FlatArray.get i a) [ -1, 0, 4, 5 ])
    , show (FlatArray.slice 1 -1 a)
    , show (FlatArray.slice -2 99 a)
    , show (FlatArray.slice 3 1 a)
    , show (FlatArray.append a (FlatArray.repeat 2 7))
    , show (FlatArray.indexedMap (\\i x -> i + x) a)
    , show (FlatArray.initialize 4 (\\i -> i * i))
    , show (FlatArray.initialize -1 identity)
    , ints (List.map (\\( i, x ) -> i * 100 + x) (FlatArray.toIndexedList (FlatArray.map (\\x -> x // 10) a)))
    , ints (Array.toList (FlatArray.toArray a))
    , ints (Array.toList (Array.map Tuple.first (FlatArray.toIndexedArray a)))
    , show (FlatArray.fromArray (Array.fromList [ 3, 2, 1 ]))
    , ints [ FlatArray.foldl (\\x acc -> acc * 2 + x) 0 (FlatArray.fromList [ 1, 0, 0 ]), FlatArray.foldr (\\x acc -> acc * 2 + x) 0 (FlatArray.fromList [ 1, 0, 0 ]) ]
    , ints [ FlatArray.length a, FlatArray.length FlatArray.empty ]
    , String.join "," (List.map (\\b -> if b then "T" else "F")
        [ FlatArray.isEmpty FlatArray.empty
        , FlatArray.isEmpty a
        , FlatArray.fromList [ 1 ] == FlatArray.fromList [ 1, 2 ]
        , FlatArray.fromList [ 1, 2 ] == FlatArray.fromList [ 1 ]
        , FlatArray.fromList [ 1, 2 ] == FlatArray.slice 0 2 (FlatArray.fromList [ 1, 2, 3 ])
        , ( 1, FlatArray.fromList [ [ 1 ] ] ) == ( 1, FlatArray.fromList [ [ 1 ], [] ] )
        , FlatArray.empty == FlatArray.fromList []
        ])
    ]
`;

const FLATARRAY_EXPECTED = [
  "10,20,30,40,50", "10,50", "20,30,40", "40,50", "", "10,20,30,40,50,7,7", "10,21,32,43,54", "0,1,4,9", "",
  "1,102,203,304,405", "10,20,30,40,50", "0,1,2,3,4", "3,2,1", "4,1", "5,0", "T,F,F,F,T,F,T",
];

for (const [label, args] of [["development", []], ["--optimize", ["--optimize"]]]) {
  test(`FlatArray works and == compares lengths in a ${label} build`, async () => {
    const js = compile(FLATARRAY_MAIN, [...args, ...SYSTEM_PACKAGE], SYSTEM_ELM_JSON);
    assert.strictEqual(count(js, "\nvar _KernelOverride_flatArrayStockEqHelp = _Utils_eqHelp;"), 1, "FlatArrayEquality.js must be emitted once");
    const app = load(js).Main.init();
    const got = await new Promise((resolve) => app.ports.results.subscribe(resolve));
    assert.deepStrictEqual(got, FLATARRAY_EXPECTED);
  });
}

// ====== Tensor printing (compiler/kernel-overrides/TensorDebug.js) ======

// A development build prints a tensor as native and the JVM do, `<tensor F64 [2,2] [1,2,3,4]>`, nested in
// other values too; a Hashed holding a tensor goes through HashedDebug.js, then TensorDebug.js.
// test/eco-elm-explorations's dependencies (eco/experimental needs elm/bytes and linear-algebra).
const EXPLORATIONS_ELM_JSON = JSON.parse(fs.readFileSync(path.join(REPO, "test/eco-elm-explorations/elm.json"), "utf8"));
// That project also depends on eco/test (eco-test/package), which ships with eco, not the registry.
const EXPLORATIONS_PACKAGES = SYSTEM_PACKAGE.concat(
    ["--local-package", "eco/test=" + path.join(REPO, "eco-test", "package")]);

const TENSOR_DEBUG_MAIN = `port module Main exposing (main)

import Hash
import Tensor exposing (DType(..))


port results : List String -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \\_ -> ( (), results checks )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }


t : DType -> List Int -> List Float -> Tensor.Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


checks : List String
checks =
    [ Debug.toString (t F64 [ 2, 2 ] [ 1, 2.5, -3, 4 ])
    , Debug.toString (t F32 [ 1 ] [ 0.5 ])
    , Debug.toString (Tensor.fromIntList I64 [ 2 ] [ -3, 4 ] |> Maybe.withDefault (Tensor.fromFloatList []))
    , Debug.toString (t U8 [] [ 255 ])
    , Debug.toString (t Boolean [ 2 ] [ 1, 0 ])
    , Debug.toString (t F64 [ 0, 3 ] [])
    , Debug.toString { tensor = t I32 [ 1 ] [ 7 ], n = 1 }
    , Debug.toString (Hash.hashed (t F64 [ 1 ] [ 2 ]))
    , Debug.toString [ 1, 2 ]
    ]
`;

const TENSOR_DEBUG_EXPECTED = [
  "<tensor F64 [2,2] [1,2.5,-3,4]>",
  "<tensor F32 [1] [0.5]>",
  "<tensor I64 [2] [-3,4]>",
  "<tensor U8 [] [255]>",
  "<tensor Boolean [2] [True,False]>",
  "<tensor F64 [0,3] []>",
  "{ n = 1, tensor = <tensor I32 [1] [7]> }",
  "<tensor F64 [1] [2]>",
  "[1,2]",
];

test("a development build prints a tensor in the Tensor form, nested and inside a Hashed", async () => {
  const js = compile(TENSOR_DEBUG_MAIN, EXPLORATIONS_PACKAGES, EXPLORATIONS_ELM_JSON);
  assert.strictEqual(count(js, "\nvar _KernelOverride_tensorStockToAnsiString = _Debug_toAnsiString;"), 1,
    "TensorDebug.js must be emitted once");
  assert.strictEqual(count(js, "\nvar _KernelOverride_stockToAnsiString = _Debug_toAnsiString;"), 1,
    "HashedDebug.js must be emitted once");
  const app = load(js).Main.init();
  const got = await new Promise((resolve) => app.ports.results.subscribe(resolve));
  assert.deepStrictEqual(got, TENSOR_DEBUG_EXPECTED);
});

test("a program without the Tensor kernel gets no TensorDebug.js", () => {
  const js = compile(`module Main exposing (main)

main : Program () () ()
main =
    Platform.worker { init = \\_ -> ( (), Cmd.none ), update = \\_ m -> ( m, Cmd.none ), subscriptions = \\_ -> Sub.none }
`);
  assert.strictEqual(count(js, "_KernelOverride_tensorStockToAnsiString"), 0);
});

test("a program without SeqDict gets no SeqDict _Utils_eqHelp rebinding", () => {
  const js = compile(NO_BYTES_MAIN);
  // FlatArrayEquality.js still rebinds it: every program has the JsArray kernel.
  assert.strictEqual(count(js, "_KernelOverride_stockEqHelp"), 0);
  assert.strictEqual(count(js, "\nvar _KernelOverride_flatArrayStockEqHelp = _Utils_eqHelp;"), 1);
});

// ====== apply-overrides.js on small synthetic stock-Elm outputs ======

const lib = require("../../compiler/scripts/kernel-overrides-lib.js");
const { apply, ApplyError, definitionSpan } = require("../../compiler/scripts/apply-overrides.js");

const KERNEL = lib.parse("K.js", "/*\nkind kernel\nrequires Elm.Kernel.Foo\npackage elm/core 1.0.5\n*/\n_Foo_f = 2;\n");
const NEEDS_BAR = lib.parse("N.js", "/*\nkind kernel\nrequires Elm.Kernel.Bar\npackage elm/core 1.0.5\n*/\n_Bar_g = 3;\n");

const STOCK = [
  "(function(scope){",
  "'use strict';",
  "var _Foo_f = 1;",
  "function _Foo_h(x) { return x; }",
  "var $author$project$M$a = function (x) {",
  "\treturn x;",
  "};",
  "var $author$project$M$b = 'old b';",
  "var $author$project$M$main = 0;",
  "}(this));",
].join("\n");

test("apply-overrides inserts kernel overrides at the boundary, only those whose kernels are present", () => {
  const out = apply(STOCK, [KERNEL, NEEDS_BAR]).split("\n");
  const marker = out.indexOf(lib.MARKER.trimEnd());
  assert.ok(marker > out.indexOf("function _Foo_h(x) { return x; }"), "after the kernel code");
  assert.strictEqual(out[marker + 1], "_Foo_f = 2;");
  assert.ok(out[marker + 2].startsWith("var $"), "right before the first Elm definition");
  assert.ok(!out.includes("_Bar_g = 3;"), "an override whose kernel is absent is left out");
});

const rejects = (name, text, overrides, pattern) =>
  test("apply-overrides refuses " + name, () => {
    assert.throws(() => apply(text, overrides), (e) => e instanceof ApplyError && pattern.test(e.message));
  });

rejects("a second run", apply(STOCK, [KERNEL]), [KERNEL], /already applied/);
rejects("an output without a boundary", STOCK.replace(/var \$/g, "var x"), [KERNEL], /no kernel\/Elm boundary/);
rejects("an assignment to a name no kernel defines",
  STOCK, [lib.parse("U.js", "/*\nkind kernel\nrequires Elm.Kernel.Foo\npackage elm/core 1.0.5\n*/\n_Foo_missing = 1;\n")],
  /assigns _Foo_missing/);

// definitionSpan finds the definition the link pass (link-stock-elm-kernels.js) replaces.
test("definitionSpan spans a definition up to the next var, and refuses odd ones", () => {
  const lines = STOCK.split("\n");
  assert.deepStrictEqual(definitionSpan(lines, "$author$project$M$a", "t"), [4, 7]);
  assert.strictEqual(definitionSpan(lines, "$author$project$M$zzz", "t"), null);
  const twice = (STOCK + "\nvar $author$project$M$b = 'again';\nvar $end = 1;").split("\n");
  assert.throws(() => definitionSpan(twice, "$author$project$M$b", "t"), (e) => e instanceof ApplyError && /defined 2 times/.test(e.message));
  const runsOn = STOCK.replace("var $author$project$M$b = 'old b';", "var $author$project$M$b = 'old b';\nconsole.log(1);").split("\n");
  assert.throws(() => definitionSpan(runsOn, "$author$project$M$b", "t"),
    (e) => e instanceof ApplyError && /runs into another statement/.test(e.message));
});

test("an override file that breaks the header grammar is refused", () => {
  assert.throws(() => lib.parse("Bad.js", "/*\nkind kernel\nrequire Elm.Kernel.Foo\n*/\nx;\n"),
    (e) => e instanceof lib.OverrideError && /Bad\.js:3: unknown directive `require`/.test(e.message));
  assert.throws(() => lib.parse("Value.js", "/*\nkind value\n*/\nvar $a$b = 1;\n"),
    (e) => e instanceof lib.OverrideError && /`kind` is `kernel`/.test(e.message));
});

module.exports = { compile, decodeMappings };
