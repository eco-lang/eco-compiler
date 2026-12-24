module Compiler.Config exposing
    ( EcoConfig, InlineConfig, BytesFusionConfig, LogicalTypesConfig
    , NativeConfig, ParallelOpt(..), defaultNative, parallelOptFromString, parallelOptToString
    , default, devDefaults, decoder, decoderWith, hash, clamp, stringTemplatesOn
    , ProfileSetting, jvmProfile, forJvm
    , InlineName, parseInlineName
    , ReprConfig, defaultRepr
    , BorrowConfig, BorrowReify(..), CafHoistConfig, NamesConfig, UnitCache(..), typeDescsOn, bundleOn, TestConfig, CafMemoConfig, CseConfig, GcConfig, ListConfig, LssConfig, LssStampConfig, MonoConfig, MonoEngine(..), SpecLimits, defaultLimits, defaultLss, monoEngineFromString
    )

{-| The compiler's tunable settings live here: their defaults, the decoder for
a project's `eco-config.json`, and the key that tells the build cache which
settings an artifact was built with.

Most settings switch one optimization or analysis on or off, or set one of its
limits. They are grouped by the part of the compiler that reads them: the
inliners (`InlineConfig`), monomorphization (`MonoConfig`, which holds the
lambda-set settings `LssConfig` and the watchdog limits `SpecLimits`), CAF
memoization (`CafMemoConfig`), borrow inference (`BorrowConfig`), chunked lists
(`ListConfig`), common-subexpression elimination (`CseConfig`), the garbage
collection before linking (`GcConfig`), bytes fusion (`BytesFusionConfig`),
the logical-type descriptions (`LogicalTypesConfig`), the native backend that
lowers the MLIR and links the binary (`NativeConfig`), the names the MLIR code
generator emits (`NamesConfig`), and a set of switches on
`EcoConfig` itself, most of them each gating one rewrite in the MLIR code
generator.

This module does no IO. Reading the file, and the `ECO_*` environment
variables that override individual settings, are in `Builder.Eco.Config`.

Two facts shape the module.

The first is that a setting either can change the code the compiler emits or
it cannot. A setting that can is _artifact-affecting_, and `hash` has a token
for it, so that an artifact built under one value is not reused under another.
A setting that changes no generated code, such as one that prints a report on
stderr, runs a validator, decides whether a compile fails, or asks for the
pre-link collection, is _output-only_ and gets no token, so turning it on
keeps the cache. The docstrings below say which each setting is. Three
settings are the exception: the censuses `qCensus` and `arrowCensus` in
`LssConfig` and `census` in `LssStampConfig` change no generated code, yet
each adds a token when on.

The second is that the file is a partial override of `default`. Every key is
optional, a missing key takes its value from `default`, and unknown keys are
ignored. `decoder` lists the few keys read in some other way.

Each block's decoder applies a function, the record's constructor or a lambda,
to one key after another, so the order of its `D.apply` lines must follow the
order of that function's parameters. Two of the same type listed in the wrong
order swap their values and still compile.

@docs EcoConfig, InlineConfig, BytesFusionConfig, LogicalTypesConfig
@docs NativeConfig, ParallelOpt, defaultNative, parallelOptFromString, parallelOptToString
@docs default, devDefaults, decoder, decoderWith, hash, clamp, stringTemplatesOn
@docs ProfileSetting, jvmProfile, forJvm
@docs InlineName, parseInlineName
@docs ReprConfig, defaultRepr
@docs BorrowConfig, BorrowReify, CafHoistConfig, NamesConfig, UnitCache, typeDescsOn, bundleOn, TestConfig, CafMemoConfig, CseConfig, GcConfig, ListConfig, LssConfig, LssStampConfig, MonoConfig, MonoEngine, SpecLimits, defaultLimits, defaultLss, monoEngineFromString

-}

import Compiler.Json.Decode as D


{-| The complete set of settings a build runs with.

The fields holding records group the settings of one pass or one part of the
back end, and each record type says what its settings do. Of the other fields,
the twelve `Bool` switches from `aggPromote` to `callPurityAttrs` each gate one
rewrite in the MLIR code generator; all twelve are on in `default`, and each
puts a token in `hash` when on.

`aggPromote` builds let-bound tuples and constructor values that do not escape
as aggregates (`eco.make.*` ops). `ctorInline` builds the value of a saturated
constructor call with fields in the caller, instead of calling the
constructor's function; the value is still allocated on the heap.
`sretResults` gives a function that returns a tuple it builds itself a worker
that returns the tuple's fields as separate results. `sretFresh` and
`sretTailFuncs` widen which functions qualify for that, and do nothing while
`sretResults` is off. `psplitParams` gives a function whose tuple or
single-constructor parameter is used only through projections a worker that
takes the fields instead.

`stringLengthOp`, `appendSplit`, `stringOrderIntrinsic`, `valueEq` and
`hashIntrinsic` each let a kernel call be lowered to an MLIR op instead: string
length, string or list append, string ordering comparisons, structural equality
of two boxed values, and eco/system's value hash (`eco.hash`). `valueEq` also
applies to the tests of string-literal patterns.

`valueEqTypes` gives every `eco.value.eq` a `type_id` attribute: the type
table id (`Ctx.getOrCreateTypeIdForMonoType`, the ids `eco.dbg`'s
`arg_type_ids` use) of the Mono type both operands have, so that a back end
can compare by type (plans/jvm-phase5-09, H14 stage 2). The native lowering
ignores it. Off in `default`, so default MLIR is unchanged; it has the token
`veqty=1` only when on, so the default's `hash` is unchanged.

`arrayTemplates` emits a saturated call of a JsArray kernel that calls back into
Elm (`map`, `indexedMap`, `initialize`, `foldl`, `foldr`) as that kernel's
callback op (`eco.array.map`, ...), which compiled code expands into a loop over
the array instead of calling the kernel (plans/eco-span-03-jsarray.md).

`spanIntrinsics` lets the kernel calls that compile to span sequences
(`eco.span.*` with `eco.string.shape`, `width`, `utf8_enabled`, `rest_view`
and `reverse`) be compiled that way: JsArray's `unsafeGet`, `unsafeSet`,
`length`, `singleton`, `push`, `slice` and `appendN` (plans/eco-span-03-jsarray.md),
String's `slice`, `reverse`, `startsWith`, `endsWith`, `toUpper`, `toLower`,
`toInt`, `cons` and `++` (plans/eco-span-04-string.md, plans/eco-span-06), and
elm/parser's span intrinsics; and it lets String's `foldl`, `foldr`, `any`, `all`,
`map` and `filter` and elm/parser's `isSubChar` be emitted as their span
template ops (`eco.string.foldl`, ...). Off, each stays an ordinary kernel call,
for a back end without spans (plans/jvm-backend-02-profile-and-corpus.md).
`String.length` is not affected: its op, `eco.span.length` of a String, is
governed by `stringLengthOp`. While it is off, String `++` is the plain
`eco.string.append` op (H13) rather than its span sequence. On in `default`;
it has the token `span=0` only when off, so the default's `hash` is unchanged.

`stringTemplates` decides on its own whether String's `foldl`, `foldr`, `any`,
`all`, `map` and `filter` and elm/parser's `isSubChar` are emitted as their
template ops, which contain no span sequence (plans/jvm-phase5-05, H12):
`Just` its value when the file sets the key, and `Nothing`, the default,
to follow `spanIntrinsics`, so that a configuration that does not name it
emits exactly what it did before the switch existed. `stringTemplatesOn` is
its effective value. It has a token only when that differs from
`spanIntrinsics`: `stmpl=1` or `stmpl=0`.

`projectionLayouts` gives every `eco.project.record`, `eco.project.custom`,
`eco.project.tuple2` and `eco.project.tuple3` a `layout` attribute: the slot
kinds of the object read, in slot order, as the `slot_kinds` of the construct
op that builds such an object (plans/jvm-phase3-01-layout-attribute.md, F6).
The JVM backend keys its per-layout classes by it; the native lowering ignores
it. Off in `default`, so default MLIR is unchanged; it has the token `playout=1`
only when on, so the default's `hash` is unchanged (JVM\_CGEN\_009).

`stringTinySliceLimit` is the length, in UTF-16 units, up to which a compiled
`String.slice` (plans/eco-span-04-string.md) copies its range rather than sharing
it (D4); the runtime's `string_tiny_slice_limit` has the same default and
governs only the kernel.

`hashedSpine` lets `Hash.hashed` of an `if`, `case` or `let` slot the
constructors its branches build, and gives a function whose result is hashed a
`$hashed` worker that builds its result with a hash slot
(plans/hashed-result-workers.md); it does nothing while `hashIntrinsic` is off,
and has a token only when off. `hashedCensus` prints a census of `Hash.hashed`
call sites on stderr and has no token.

`kernelGcLeaf` marks the declarations of kernels that cannot trigger garbage
collection with `eco.gc_leaf`, and `callPurityAttrs` marks direct calls to
kernels whose calls may be dropped with `eco.cse_safe`.

`constThunks` is a level, not a switch. At 0 no constant thunk is folded into
the places that reference it; 1 and 2 are the levels that
`Compiler.GenerateMlir.ConstThunks` defines. It has a token whenever it is
above 0. `constThunksReport` prints a census of constant thunks on stderr and
has no token.

-}
type alias EcoConfig =
    { inline : InlineConfig
    , bytesFusion : BytesFusionConfig
    , logicalTypes : LogicalTypesConfig
    , cafMemo : CafMemoConfig
    , mono : MonoConfig
    , borrow : BorrowConfig
    , list : ListConfig
    , aggPromote : Bool
    , ctorInline : Bool
    , sretResults : Bool
    , psplitParams : Bool
    , sretFresh : Bool
    , sretTailFuncs : Bool
    , stringLengthOp : Bool
    , appendSplit : Bool
    , stringOrderIntrinsic : Bool
    , valueEq : Bool
    , valueEqTypes : Bool
    , arrayTemplates : Bool
    , spanIntrinsics : Bool
    , stringTemplates : Maybe Bool
    , projectionLayouts : Bool
    , stringTinySliceLimit : Int
    , hashIntrinsic : Bool
    , hashedSpine : Bool
    , hashedCensus : Bool
    , kernelGcLeaf : Bool
    , callPurityAttrs : Bool
    , constThunks : Int
    , constThunksReport : Bool
    , cse : CseConfig
    , gc : GcConfig
    , repr : ReprConfig
    , native : NativeConfig
    , names : NamesConfig
    , test : TestConfig
    }


{-| Test-only settings, never set by a real build.

`shuffle`, when not 0, is the seed of the order-shuffle switch
(plans/incremental-front-end-03-order-free-output.md, step B1,
`Compiler.Monomorphize.Shuffle`): right after monomorphization every SpecId
and every closure number is renumbered by a permutation drawn from the seed,
consistently through the graph and its registry, and code generation takes
each round of pending lambdas in an order drawn from the seed. A program's
output must not depend on the seed, except for the order of its top-level
operations; the shuffle gate (`test/scripts/check-order-shuffle.sh`) compares
the output of two seeds and of 0. It has the token `shuf=<seed>` when not 0,
so that an artifact built under one seed is never reused under another.

`shuffleSolver`, with a `shuffle` seed, also makes the solver take its work
items in an order drawn from the seed (step B4,
`Solver.Monomorphize.monomorphizeShuffled`), so its member ids, discovery
SpecIds and other internal orders change too. The output must not depend on
that order either (MONO\_039), and the shuffle gate sets it. Seeds 1 to 50 draw
among the first eight pending items, seeds above 50 among all of them, and
1001, 1002 and 1003 are fixed adversarial orders. Token `shufs`. Both are set
only by the file, as `{ "test": { "shuffle": <seed>, "shuffleSolver": true } }`.

The rest are the checks and probes of
plans/incremental-front-end-05-skip-global-phase.md step M-1, set only by the
file. None has a token in `hash`: a run that sets one is for looking at, and
must give the output of a run without it (`inject` excepted), so nothing may
be stored under the stamp from a run that sets `inject`.

  - `staleCheck` logs every demand the solver makes and reports, on the
    `NAMES` line of `--stats` (`sd...`) and in `names.dump` rows, what a
    superseded or discarded translation left behind
    (`Solver.StaleCheck`).
  - `pruneDead` drops from the member table, before the settle passes, every
    member no live spec mentions.
  - `inject`, with `staleCheck`, is the check's positive control, a bitmask of
    faults: 1 logs every translation as superseded, 2 widens the lambda sets of
    every demanded spec's stored type and translates it again, 4, with
    `loopCheck`, logs no read of a fact that depends on the filing key.
  - `freshVars` gives every boxed type variable of a demand its own fresh id.
  - `permutePicks` is a bitmask of representative picks made the other way
    round: 1 the last template to reach a `$hashed` worker, 2 the last type
    seen of a type-table class, 4 AbiCloning's instances walked in reverse
    SpecId order.
  - `itemTimes`, with `--stats`, times every work item of the solver's loop and
    prints the slowest globals and a histogram (step M0). Signature inference
    is timed on its own by inferring every signature again.
  - `loopCheck` is a bitmask of checks of the solver's loop
    (`Solver.LoopCheck`), whose counts go to the `NAMES` line as `lc...`:
    1 the demand edges against the reachable set (R1), 2 every spec translated
    again alone from its key (R2), 4 the per-spec contributions against the
    run-wide tables (R3), 8 the read set of every spec, as rows
    (`Solver.ReadSet`), 16 every spec translated again as for 2, reading
    nothing of the program that its read set does not name (S1), 32 the lambda
    sets of the specs against the flows between them (`Solver.FlowCheck`).
  - `loopSample`, when not 0, is how many specs the checks 2 and 4 take, spread
    evenly over the live specs; 0 is all of them.
  - `loopDump`, when not empty, is the file the rows of those checks go to.

-}
type alias TestConfig =
    { shuffle : Int
    , shuffleSolver : Bool
    , staleCheck : Bool
    , pruneDead : Bool
    , inject : Int
    , freshVars : Bool
    , permutePicks : Int
    , itemTimes : Bool
    , loopCheck : Int
    , loopSample : Int
    , loopDump : String
    }


{-| The settings of plans/constructor-representation-levels.md, which change
how values of custom types are represented. Each switch puts a token in `hash`
when on.

`eraseWrappers` represents a value of a type with one
constructor of one field as its field (`Compiler.MonoOpt.EraseWrappers`).
`eraseUnboxed` extends it to a wrapper of an Int, Float or
Char, per instantiation, where every view of the value agrees
(`EraseWrappers.consistentWith`); it does nothing while `eraseWrappers` is
off.
`nullableMaybe` represents `Just x` as `x` where `x`
can never be the Empty constant (`Compiler.MonoOpt.NullableMaybe`);
`nullableUser` extends it to Maybe-shaped user types whose
field holds no embedded constant, and does nothing while `nullableMaybe` is
off.
`knownCtorCase` folds a `case` on a value built by a
known constructor in the inliner. `sretCtors` extends
`sretResults` to returned single-constructor values with two or three fields.
`taggedUnions` represents a constructor of a
multi-constructor type whose one field is boxed as that field's word tagged
with its index (`Compiler.MonoOpt.TaggedUnions`,
plans/constructor-representation-followups.md F1).

`validate` (`ECO_VALIDATE_REPR=1`, also on under `mono.validate`) checks the
graph after the passes: MONO_031 and the representation-meets check of
`Compiler.Monomorphize.ValidateRepresentation`. It changes no output and has
no token.

`census` (`ECO_REPORT_CTOR=<path>`) tags every constructor the program builds
with its census class and writes the class table to the path
(`Compiler.GenerateMlir.CtorCensus`); it has the token `ctorc=1`.

-}
type alias ReprConfig =
    { eraseWrappers : Bool
    , eraseUnboxed : Bool
    , nullableMaybe : Bool
    , nullableUser : Bool
    , knownCtorCase : Bool
    , sretCtors : Bool
    , taggedUnions : Bool
    , census : Maybe String
    , validate : Bool
    }


{-| The settings of the names the MLIR code generator emits.

`stable` makes the names that the front end mints for functions it emits depend
only on each function's own key and its owner, never on a counter over the
whole run, so that an edit to one function does not rename unrelated ones
(NAME\_001, `Compiler.IR.Mono.StableNames`). It covers local tail-recursive
functions (`_tail_`) and `VirtualDom.lazy` thunks (`_lazy`), spec symbols
(`<Mod>_<name>_$_<H>`) and the CAF and hoisted specs named after them, closure
symbols (`<ownerSym>_lambda_<k>`), closure kind numbers (`_closure_kind`), and
the type keys written in function bodies. With it on, the pre-mono passes also
number their fresh locals (`_eta<n>`, `_kv<n>`, `_pi<n>`) per definition instead
of per run (plans/incremental-front-end-03-order-free-output.md B2). Off, every name is the one the compiler emitted before the switch existed, byte
for byte; the switch is kept to measure the cost of stable names on one binary.
On in `default`; it has the token `nst=0` only when off, so the default's `hash`
is unchanged. In `eco-config.json` it is `{ "names": { "stable": false } }`.

`typeDescs` replaces the program's one `eco.type_table` by one `eco.type_desc`
per type, named `__eco_type_<A>_<B>` after the type's two-lane stable key
(`StableNames.typeKeyPair`) and emitted in key order, and names a type
everywhere code uses one by that symbol (`eco.type_id`, `eco.dbg`'s
`arg_types`, `eco.value.eq`'s `type`, `@main`'s `eco.flags_type`), so that
adding a type to a program adds one op and changes no other text (CGEN\_109,
NAME\_001). It needs `stable`: with `stable` off it has no effect, and the
program gets the type table (`typeDescsOn`). The runtime rebuilds the same type
graph from the descriptors (HEAP\_107). On in `default` and `devDefaults` since
2026-12-22 (plans/incremental-front-end-02-type-descriptors.md, T11), with the
token `ntd=1` when in effect, so caches written before the switch are not
reused; set only by the file, `{ "names": { "typeDescs": false } }` turning it
off.

`monoKeys` is an experiment (NAME\_002, `Compiler.Monomorphize.Solver.MonoKeys`):
it computes, without changing what is emitted, the stable identifiers that
incremental monomorphization would need: a normalised hash of every definition
the monomorphizer reads, a filing key per spec, member keys, and per work item
a record hash of its node with every run-wide id written by its key. No source
position is in any of them, so moving a definition within its file changes
none. It requires `stable` (monomorphization fails
with it on and `stable` off). Off in `default`, with the token `nmk=1` when on;
set only by the file. `monoKeysDump`, when not empty, is a file the keys are
written to, one line per definition (with a position hash as a diagnostic
column), one per spec and one per member. `monoKeysParts` chooses,
for measuring, which parts run: 1 the definition hashes, 2 the member keys of
every interned member at each item end, 4 the per-item record forms; the
default 7 runs all three.

`dump`, when not empty, is a file the names dump is written to: one sorted,
tab-separated line `kind key owner name [extra]` per name the front end mints
for an emitted entity (specs, GO CAFs, hoisted CAFs, closures, local
tail-recursive functions, lazy thunks, type keys) and per source lambda's stable
identity (`Compiler.GenerateMlir.NamesDump`). It is what the locality gate
(R4: a name may change only if its owner's input changed) compares between two
builds. It changes nothing that is emitted, so it has no token in `hash`; set
only by the file, as `{ "names": { "dump": "<file>" } }`.

`unitsDump`, when not empty, is a file the output-unit dump is written to
(`Compiler.GenerateMlir.Units`, plans/incremental-front-end-04-mlir-fragment-cache.md
C1): one `module <home> <buckets>` line per home module, then one
tab-separated line `unit symbol source owner` per top-level op, in emission
order. Like `dump` it has no token in `hash` and is set only by the file.

`bundle` makes the bytecode output a **bundle** (`ECOB`) of one MLIR bytecode
fragment per output unit, each with its own kernel declarations, the type
descriptors in a pool of units of their own (`Units.typeDescUnit`), instead of
one module
(plans/incremental-front-end-04-mlir-fragment-cache.md C2); the back end's
loader (`eco::loadProgramModule`) merges the fragments into one module. It
takes effect only with type descriptors in effect (`typeDescsOn`): the type
table is one positional table, which no unit can carry alone. With it in
effect, `--text-mlir` writes the same ops in the same order as one module,
each shared declaration once. On in `default`, with the token `bndl=1` when in
effect, so outputs written before the switch are not taken for bundles; set
only by the file, `{ "names": { "bundle": false } }` turning it off.

`slicesDump`, when not empty, is a file the slice dump is written to
(plans/incremental-front-end-04-mlir-fragment-cache.md C3): per output unit its
unit key, fragment hash and the hash of every top-level op, and per spec its
slice hash and each slice component's hash. Slices are computed only when it is
set or the unit cache is on. It changes nothing that is emitted, so it has no
token in `hash`; set only by the file.

`unitCache` is the MLIR fragment cache (`UnitCache`,
plans/incremental-front-end-04-mlir-fragment-cache.md C4), `CacheOff` in
`default`. It changes nothing that is emitted, so it has no token in `hash`; set
only by the file, `{ "names": { "unitCache": "on" } }`, and turned off by
`--no-cache`. `Compiler.GenerateMlir.Backend` leaves it off where a key would
not cover the output (`unitCacheMode`).

`specState` is the state file of the solver's work loop
(`Compiler.Monomorphize.Solver.SpecState`,
plans/incremental-front-end-05-skip-global-phase.md S5 to S7), `CacheOff` in
`default`: with `CacheOn` the loop takes every specialization whose record in
the file still holds from it, and writes the file anew; with `CacheVerify` it
translates everything, and fails when a record that holds is not what it made,
or cannot be read back. Set and turned off as `unitCache` is, with no token in
`hash` either; `SpecState.modeFor` leaves it off where a record would not cover
what the loop reads.

-}
type alias NamesConfig =
    { stable : Bool
    , typeDescs : Bool
    , monoKeys : Bool
    , monoKeysDump : String
    , monoKeysParts : Int
    , dump : String
    , unitsDump : String
    , bundle : Bool
    , slicesDump : String
    , unitCache : UnitCache
    , specState : UnitCache
    }


{-| What a build does with the MLIR fragment cache
(`Compiler.GenerateMlir.Store`): nothing; with `CacheOn`, take every output unit
the cache has from it, and generate and write the others; or, with
`CacheVerify`, generate every output unit, write what the cache does not have,
read it back, and fail when the cache has another fragment under a unit's key.
-}
type UnitCache
    = CacheOff
    | CacheOn
    | CacheVerify


{-| The `UnitCache` named by `off`, `on` or `verify`, or `Nothing` for any other
string.
-}
unitCacheFromString : String -> Maybe UnitCache
unitCacheFromString s =
    case s of
        "off" ->
            Just CacheOff

        "on" ->
            Just CacheOn

        "verify" ->
            Just CacheVerify

        _ ->
            Nothing


{-| Whether code generation emits type descriptors (CGEN\_109): `typeDescs`
with `stable` on. With `stable` off the program gets the type table whatever
`typeDescs` says, so that `{ "names": { "stable": false } }` alone gives the
output the compiler emitted before stable names existed.
-}
typeDescsOn : NamesConfig -> Bool
typeDescsOn names =
    names.typeDescs && names.stable


{-| Whether the bytecode output is a bundle of per-unit fragments (`bundle`
with type descriptors in effect, plans/incremental-front-end-04-mlir-fragment-cache.md C2).
-}
bundleOn : NamesConfig -> Bool
bundleOn names =
    names.bundle && typeDescsOn names


{-| The settings of the full garbage collection the compiler asks for just
before the native back end lowers and links the program (`Builder.GcPoints`).

`preLink` asks for the collection and is on by default; `report` prints a line
on stderr for it. Neither has a token in `hash`.

-}
type alias GcConfig =
    { preLink : Bool
    , report : Bool
    }


{-| The settings of common-subexpression elimination over the monomorphized
program (`Compiler.MonoOpt.Cse`), which binds a repeated pure call once
and reuses the result.

`minCost` is the cost below which a repeated expression is not worth a binding,
and `maxPerDef` caps the groups of repeats merged in one definition. `report`
prints a census on stderr.

`enabled` is off by default. When it is on, `hash` gets `cse=1`, and a token
for each of the two limits that differs from `default`. `report` has no token.

`hashMerge`, on by default, runs the pass in its hash-only mode when `enabled`
is off: it merges the repeated hashes (`FNV.hash`) of one value within a
function, and nothing else (plans/seqdict-hash-once-per-function.md). When it
is on, `hash` gets `hcse=1`. With `enabled` on, hashes are merged as part of
the general pass whatever `hashMerge` says.

-}
type alias CseConfig =
    { enabled : Bool
    , report : Bool
    , minCost : Int
    , maxPerDef : Int
    , hashMerge : Bool
    }


{-| The settings of the chunked list representation and of the list rewrites
built on it.

`chunks`, on by default, makes code generation mark the program's `main` so
that the back end treats lists as chunked, compiles the elm/core `List`
specializations `Compiler.MonoOpt.ListTemplate` recognizes to `eco.list.*`
template ops (plans/eco-span-05-list.md), and keeps those functions from being
inlined. `consIntrinsic` lets a saturated `x :: xs` be lowered to an
`eco.construct.list` op instead of a kernel call, where the head's types allow
it. `report` prints a census of recognized list combinators and of the List
templates on stderr.

`chunks` and `consIntrinsic` each have a token in `hash` when on. `report` has
none.

-}
type alias ListConfig =
    { chunks : Bool
    , consIntrinsic : Bool
    , report : Bool
    }


{-| The settings of borrow inference (`Compiler.MonoOpt.Borrow`), an analysis
of which function parameters are only borrowed.

`enabled` lets the analysis run, at the end of
`Compiler.MonoOpt.GlobalOptimize`, before CSE and the CAF passes. It runs
only when `report`, `validate` or `reify = RRc` is also on, and it returns the
program unchanged, in both `BorrowReify` modes; its products are a census and
checks, under `report` and `validate`. No borrow setting has a token in
`hash`.

-}
type alias BorrowConfig =
    { enabled : Bool
    , reify : BorrowReify
    , report : Bool
    , validate : Bool
    }


{-| How borrow inference applies its results to the program.

Under both modes the program is left as it was. `ROff` is the default.
`RRc` differs only in that, while `enabled` is on, it makes the analysis run
even when neither `report` nor `validate` is on. In the file it is the string
`"off"` or `"rc"`.

-}
type BorrowReify
    = ROff
    | RRc


{-| Which monomorphizer turns the typed program into specialized code.

`EngineSubst` is the dictionary-substitution engine of
`Compiler.Monomorphize.Subst.Monomorphize`, and runs without lambda-set
specialization.

`EngineSolver` is the solver-based engine of `Compiler.Monomorphize.Solver.Monomorphize`,
and the one `default` selects. It is the only engine that reads `LssConfig`.

`EngineDiff` runs both, the solver with LSS off and both with `defaultLimits`,
and fails unless their outputs match. On a match it returns the substitution
engine's output.

-}
type MonoEngine
    = EngineSubst
    | EngineSolver
    | EngineDiff


{-| The settings of monomorphization: which engine runs, the LSS settings the
solver engine reads, and the watchdog limits.

Neither `diffDump` nor `validate` has a token in `hash`; `stagingReport` has
`stgRep=1`, since it adds attributes to the output (and so the fragment cache's
stamp must tell it apart, plans/incremental-front-end-04-mlir-fragment-cache.md
C3).
`diffDump` adds the first differing node to the
error `EngineDiff` gives on a mismatch. `validate` runs validators on the
program before and after monomorphization and fails the compile on a
violation. `stagingReport` (`ECO_REPORT_STAGING=1`) prints the staging and
generic-call census after global optimization and tags generic calls in the
MLIR with their reason
(plans/staging-honesty-and-production-test-pipeline.md P0); it changes no
output but those attributes.

-}
type alias MonoConfig =
    { engine : MonoEngine
    , diffDump : Bool
    , validate : Bool
    , stagingReport : Bool
    , lss : LssConfig
    , limits : SpecLimits
    }


{-| The watchdog limits of monomorphization. A specialization that exceeds one
makes monomorphization fail with an error naming the global.

`specTypeNodes` bounds the size of one specialization's type, in type nodes.
`specBreadth` bounds the number of specializations created for one global. A
limit of zero or less is no limit. No limit has a token in `hash`.

-}
type alias SpecLimits =
    { specTypeNodes : Int
    , specBreadth : Int
    }


{-| The watchdog limits of `default`, and the fallback for each key missing
from a `mono.limits` object.
-}
defaultLimits : SpecLimits
defaultLimits =
    { specTypeNodes = 400000
    , specBreadth = 50000
    }


{-| The settings of lambda-set specialization (_LSS_). With LSS, the
solver-based monomorphizer tracks, for each function-typed position, the set of
functions that can reach it, so that a call through that position can be
specialized for the set.

`enabled` switches LSS as a whole. `maxSetSize` is the largest set kept as a
set: a larger one widens to "unknown". `maxSpecsPerGlobal` bounds the
specializations of one global; past it, a new demand is keyed by its type with
its sets widened. For both, zero or less means no limit, which is the default.
These three are artifact-affecting: `enabled` has the token `lss=1` when on,
and each limit a token when it differs from `defaultLss`.

`report` prints an LSS census on stderr and has no token. `qCensus` records the
set constraints the solver emits and checks them. `arrowCensus` counts which
function-typed positions are applied to an argument; its counts need `report`
too. Neither changes generated code, but each has a token when on.

-}
type alias LssConfig =
    { enabled : Bool
    , maxSetSize : Int
    , maxSpecsPerGlobal : Int
    , report : Bool
    , qCensus : Bool
    , arrowCensus : Bool
    , stamp : LssStampConfig
    }


{-| The settings of instance qualification, and the switch for ABI cloning's
per-site census. The solver translates a let-bound function once per instance,
and qualification tags the lambdas of every instance after the first with that
instance's ordinal, so that two instances' different bodies do not share one
member id.

`maxInstances` caps the ordinals that are tagged: an instance at or past the
cap shares its enclosing id. `1` tags nothing, and zero or less is no cap. It
has a token in `hash` when it differs from `defaultLss`.

`census` makes ABI cloning collect its per-call-site census tables. It changes
no generated code, but has a token when on.

In the file, both keys are read from the `mono.lss` object itself, as
`instanceQualMaxInstances` and `census`.

-}
type alias LssStampConfig =
    { maxInstances : Int
    , census : Bool
    }


{-| The LSS settings of `default`, and the fallback for each key missing from a
`mono.lss` object: LSS on, no limit on set size or on specializations per
global, instance qualification capped at 8, and every census off.
-}
defaultLss : LssConfig
defaultLss =
    { enabled = True
    , maxSetSize = 0
    , maxSpecsPerGlobal = 0
    , report = False
    , qCensus = False
    , arrowCensus = False
    , stamp = { maxInstances = 8, census = False }
    }


{-| The settings of the inliners, and of the two rewrites that run before
monomorphization, ahead of the pre-monomorphization inliner.

`preMono` and `postMono` switch the two inliners: `InlineSimplify`, which
works before monomorphization and is off by default, and `MonoInlineSimplify`,
which works after it. Each has its own size budget and number of rounds:
`preMonoThreshold` and `preMonoFixpointIterations` for the first,
`postMonoThreshold` and `postMonoFixpointIterations` for the second.
`pruneDead` removes the specializations left unreferenced once the second has
had its turn.

`aliasForward` and `etaExpand` switch the two pre-monomorphization rewrites:
alias forwarding, which replaces references to a definition that only names
another with references to that other, with the exceptions
`Compiler.PreMono.AliasForward` states, and eta expansion.
`etaThreshold` is the budget of eta expansion's cheapness test, and `etaOnly`,
when not empty, restricts eta expansion to the globals whose qualified name
(`Module.name`) starts with one of its prefixes. With `report` on, both
rewrites run even when switched off, as a census that leaves the program
unchanged. `etaKernels` widens `Compiler.PreMono.TypedKernelValues` to every
under-applied kernel call of a pure value module and to kernel values no alias
names (plans/eco-span-06 D7). Off by default: `CallbackPap` already names those
partial applications, and the rewrite cost elm/parser's lexer 5-8 %
(parser-chomp).

The rest belong to `MonoInlineSimplify`:

  - The names in `whitelist` are added to its built-in whitelist, and the names
    in `blacklist` are removed from the result and never inlined. A
    whitelisted function is exempt from the cost budget; being listed is not
    needed for a function within the budget to be a candidate. A recursive
    specialization is never a candidate, listed or not. A name is
    `package:Module.name`, such as `elm/core:List.map`, or a bare
    `Module.name` for a definition of the program being compiled (its own
    package: `author/project` for an application); see `parseInlineName`.
    `clamp` drops a name that does not parse, with a warning.
  - `hofThreshold` is a wider budget for a function that calls one of its
    parameters: the budget for such a function is the larger of it and
    `postMonoThreshold`. A function admitted only by this budget is inlined
    only at call sites that pass every argument, unless `partialHof` is on.
  - `preserveSets` declines an inline at a call site that passes some but not
    all arguments, since the closure that inline would build loses its
    lambda-set member. With `partialHof` also on, `preserveSets` wins.
  - `loopify` copies a tail-recursive function into a caller that passes a
    qualifying lambda literal, specialized to that lambda. The literal must
    take the parameter's full flat arity, and the parameter must only be
    called and passed on in tail calls.
  - `arityRaise` merges the stages of a curried specialization whose first
    stage does little work, which can move a crash or a `Debug.log` in that
    stage to the point of application. `raiseAppliedShareMin` is a percentage:
    a specialization is raised only if at least that share of its saturated
    call results are applied, and at zero or less every candidate is raised.
  - `maxPerFunction` caps the inlines into one function.
  - `kernelFactsDce` lets dead-binding removal drop a kernel call that the
    kernel facts mark droppable.
  - With `kernelCostClasses` on, a kernel call costs `kernelCostInline` when it
    lowers to an inline op, and otherwise the cost of its kernel's class:
    `kernelCostGcLeaf`, `kernelCostAlloc` or `kernelCostHof`, or 6 for a
    kernel of unknown class. With it off, every kernel call costs the same and
    the four costs are unused.

Every field except `report` is artifact-affecting. `raiseAppliedShareMin` has
a token only while `arityRaise` is on and it is above zero, and the four costs
only while `kernelCostClasses` is on.

-}
type alias InlineConfig =
    { preMonoThreshold : Int
    , postMonoThreshold : Int
    , etaThreshold : Int
    , whitelist : List String
    , blacklist : List String
    , maxPerFunction : Int
    , preMonoFixpointIterations : Int
    , postMonoFixpointIterations : Int
    , hofThreshold : Int
    , loopify : Bool
    , arityRaise : Bool
    , raiseAppliedShareMin : Int
    , partialHof : Bool
    , preserveSets : Bool
    , pruneDead : Bool
    , preMono : Bool
    , postMono : Bool
    , etaExpand : Bool
    , etaOnly : List String
    , etaKernels : Bool
    , report : Bool
    , kernelFactsDce : Bool
    , kernelCostClasses : Bool
    , kernelCostInline : Int
    , kernelCostGcLeaf : Int
    , kernelCostAlloc : Int
    , kernelCostHof : Int
    , aliasForward : Bool
    }


{-| The switch for bytes fusion, in which the MLIR code generator compiles the
encoder passed to an `elm/bytes` encode call into fused code.

`enabled` gates encoder fusion only: decoder fusion is attempted whatever it
says. It has a token in `hash`.

`decode` gates decoder fusion, which compiles the decoder passed to an
`elm/bytes` decode call into span code (`eco.span.*`, `eco.string.utf8_decode`).
Off, the call stays an ordinary `Elm_Kernel_Bytes_decode` kernel call, for a back
end without spans (plans/jvm-phase2-01-lowering-and-compiler.md, item 2). On in
`default`; it has the token `bfd=0` only when off, so the default's `hash` is
unchanged.

-}
type alias BytesFusionConfig =
    { enabled : Bool
    , decode : Bool
    }


{-| The settings of CAF memoization and of the passes around it. A _CAF_ is a
top-level value that takes no arguments.

With `enabled`, on by default, a CAF that qualifies caches its value in a
global slot, so that later references reuse it; which CAFs qualify is decided
by `Compiler.GenerateMlir.Functions`. `scalars`, on by default, extends it to a
CAF of type `Int`, `Float` or `Char` whose body makes a call (CGEN_068); it has
no effect without `enabled`. `dedupe` merges structurally identical nullary
specializations into one. `hoist` holds the settings of CAF hoisting. `census`
prints a census of CAF opportunities on stderr.

`enabled` and `dedupe` each have a token in `hash` when on, and `scalars` one
when it is on together with `enabled`; `census` has none.

-}
type alias CafMemoConfig =
    { enabled : Bool
    , scalars : Bool
    , census : Bool
    , dedupe : Bool
    , hoist : CafHoistConfig
    }


{-| The settings of CAF hoisting (`Compiler.MonoOpt.CafHoist`), which moves
closed expressions out of function bodies into new nullary specializations.

`minNodes` is the size, in nodes, below which an expression is not hoisted, and
`maxHoists` caps the specializations hoisting creates. `enabled` is off by
default. `constData`, on by default in optimized mode and off in dev mode
(`devDefaults`), hoists only closed constant data (lists, tuples, records and
constructors of literals) when `enabled` is off: the pass's data-only mode,
which moves no computation. When `enabled` is on, `hash` gets `cafh=1`; when only
`constData` is, `cafhD=1`; either way, a token for each of the two limits that
differs from `default`.

-}
type alias CafHoistConfig =
    { enabled : Bool
    , constData : Bool
    , minNodes : Int
    , maxHoists : Int
    }


{-| The settings of the logical-type descriptions the MLIR code generator
attaches to the functions it emits, one for each parameter and the result.

`customMaxFields` is the largest number of fields a single-constructor custom
type may have and still be described field by field; a larger one is
described as a boxed value. `clamp` keeps it between 1 and 24. It has a token
in `hash`.

-}
type alias LogicalTypesConfig =
    { customMaxFields : Int }


{-| The settings of the native backend, which lowers the program's MLIR to
machine code and links the binary (`Eco.NativeDriver.lowerAndLink`, and
`EcoNativeOptions` in `runtime/src/codegen/EcoNativeDriver.h`). They apply only
to native output, and none has a token in `hash`: they change no MLIR, and the
binary is rebuilt on every build.

`optLevel` is the LLVM optimization level, 0 to 3, for both the IR pipeline
and the code generator; `clamp` keeps it in range. At 0 the program is not
split into partitions, and nothing is optimized.

`splitCodegen` is the number of partitions the program is split into and
lowered in parallel: 0 chooses one per core, capped at one per 2000 functions,
1 splits nothing, and any other count is used as given, up to one partition per
function. A program with fewer than 4000 functions is never split. `clamp`
makes a negative count 0.

`parallelOpt` is how a split program is optimized; see `ParallelOpt`.

-}
type alias NativeConfig =
    { optLevel : Int
    , splitCodegen : Int
    , parallelOpt : ParallelOpt
    }


{-| How the native backend optimizes a program split into partitions
(`eco::ParallelOpt`). `ParallelNone` optimizes the whole program on one thread
and splits only the emission of machine code. `ParallelDev` gives each
partition only the per-function simplification pipeline, without the inliner:
the fastest build and the slowest code. `ParallelCgu`, the default, gives each
partition the full pipeline, inlining included. In the file and the environment
they are `"none"`, `"dev"` and `"cgu"`.
-}
type ParallelOpt
    = ParallelNone
    | ParallelDev
    | ParallelCgu


{-| The native settings of `default`: the backend's own defaults, `-O2`, the
partition count chosen automatically, and `ParallelCgu`.
-}
defaultNative : NativeConfig
defaultNative =
    { optLevel = 2
    , splitCodegen = 0
    , parallelOpt = ParallelCgu
    }


{-| Returns the tier that `s` names, `"none"`, `"dev"` or `"cgu"`, ignoring
case and surrounding whitespace, or `Nothing` for any other string.
-}
parallelOptFromString : String -> Maybe ParallelOpt
parallelOptFromString s =
    case String.toLower (String.trim s) of
        "none" ->
            Just ParallelNone

        "dev" ->
            Just ParallelDev

        "cgu" ->
            Just ParallelCgu

        _ ->
            Nothing


{-| Returns the name of a tier, as `parallelOptFromString` reads it.
-}
parallelOptToString : ParallelOpt -> String
parallelOptToString p =
    case p of
        ParallelNone ->
            "none"

        ParallelDev ->
            "dev"

        ParallelCgu ->
            "cgu"


{-| The built-in configuration, and the value each key missing from
`eco-config.json` falls back to.

Every switch on `EcoConfig` itself is on, except the `constThunksReport`
and `hashedCensus` censuses. Among the passes that are off are the pre-monomorphization inliner,
arity raising, CSE, CAF hoisting and deduplication, borrow inference and the
list map template.

-}
default : EcoConfig
default =
    { inline =
        { preMonoThreshold = 10
        , postMonoThreshold = 10
        , etaThreshold = 10
        , whitelist = []
        , blacklist = []
        , maxPerFunction = 1000
        , preMonoFixpointIterations = 4
        , postMonoFixpointIterations = 4
        , hofThreshold = 25
        , loopify = True
        , arityRaise = False
        , raiseAppliedShareMin = 0
        , partialHof = False
        , preserveSets = True
        , pruneDead = True
        , preMono = False
        , postMono = True
        , etaExpand = True
        , etaOnly = []
        , etaKernels = False
        , report = False
        , kernelFactsDce = True
        , kernelCostClasses = True
        , kernelCostInline = 1
        , kernelCostGcLeaf = 4
        , kernelCostAlloc = 8
        , kernelCostHof = 20
        , aliasForward = True
        }
    , callPurityAttrs = True
    , cse = { enabled = False, report = False, minCost = 5, maxPerDef = 64, hashMerge = True }
    , gc = { preLink = True, report = False }
    , bytesFusion = { enabled = True, decode = True }
    , logicalTypes = { customMaxFields = 8 }
    , cafMemo = { enabled = True, scalars = True, census = False, dedupe = False, hoist = { enabled = False, constData = True, minNodes = 3, maxHoists = 8192 } }
    , mono = { engine = EngineSolver, diffDump = False, validate = False, stagingReport = False, lss = defaultLss, limits = defaultLimits }
    , borrow = { enabled = False, reify = ROff, report = False, validate = False }
    , list = { chunks = True, consIntrinsic = True, report = False }
    , aggPromote = True
    , ctorInline = True
    , sretResults = True
    , psplitParams = True
    , sretFresh = True
    , sretTailFuncs = True
    , stringLengthOp = True
    , appendSplit = True
    , stringOrderIntrinsic = True
    , valueEq = True
    , valueEqTypes = False
    , arrayTemplates = True
    , spanIntrinsics = True
    , stringTemplates = Nothing
    , projectionLayouts = False
    , stringTinySliceLimit = 128
    , hashIntrinsic = True
    , hashedSpine = True
    , hashedCensus = False
    , kernelGcLeaf = True
    , constThunks = 2
    , constThunksReport = False
    , repr = defaultRepr
    , native = defaultNative
    , names = { stable = True, typeDescs = True, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = CacheOff, specState = CacheOff }
    , test = { shuffle = 0, shuffleSolver = False, staleCheck = False, pruneDead = False, inject = 0, freshVars = False, permutePicks = 0, itemTimes = False, loopCheck = 0, loopSample = 0, loopDump = "" }
    }


{-| The settings dev mode starts from: `eco make` building native code or MLIR
without `--optimize`. Dev mode picks, for each setting it changes, the value
that compiles fastest while keeping the program's behaviour; optimized mode
starts from `default`. The file, the environment and the command line then
override either mode's defaults setting by setting (`decoderWith`).

It is `default` with these settings changed, each added on its own
(plans/dev-and-optimized-modes.md, phase 3):

  - `native.optLevel` is 0: LLVM runs no IR optimization pipeline and generates
    code at its fastest level (PR 44's aim, made as a mode default).
  - `mono.lss.enabled`, `inline.etaExpand`, `bytesFusion.enabled`,
    `aggPromote`, `ctorInline`, `sretResults`, `psplitParams` and `sretFresh`
    are off: the front-end passes that only make the program run faster
    (PR 55's aim, made as mode defaults). `inline.postMono` stays on.

Of these, `mono.lss.enabled`, `inline.etaExpand` and `bytesFusion.enabled` put
a token in `hash`, so the two modes have different cache keys; each mode has
its own cache folder, so switching between them recompiles nothing. None of
the passes runs while a module or a package is compiled, so package artifacts
are the same in both modes.

-}
devDefaults : EcoConfig
devDefaults =
    let
        mono : MonoConfig
        mono =
            default.mono

        lss : LssConfig
        lss =
            mono.lss

        inline : InlineConfig
        inline =
            default.inline

        bytesFusion : BytesFusionConfig
        bytesFusion =
            default.bytesFusion

        cafMemo : CafMemoConfig
        cafMemo =
            default.cafMemo

        hoist : CafHoistConfig
        hoist =
            cafMemo.hoist
    in
    { default
        | native = { defaultNative | optLevel = 0 }
        , cafMemo = { cafMemo | hoist = { hoist | constData = False } }
        , mono = { mono | lss = { lss | enabled = False } }
        , inline = { inline | etaExpand = False }
        , bytesFusion = { bytesFusion | enabled = False }
        , aggPromote = False
        , ctorInline = False
        , sretResults = False
        , psplitParams = False
        , sretFresh = False
    }


{-| Whether String's and elm/parser's callback calls are emitted as their
template ops: `stringTemplates` when the configuration sets it, and
`spanIntrinsics` otherwise.
-}
stringTemplatesOn : EcoConfig -> Bool
stringTemplatesOn cfg =
    Maybe.withDefault cfg.spanIntrinsics cfg.stringTemplates


{-| One setting a build profile forces: its `eco-config.json` key as a dotted
path (`"repr.taggedUnions"`), the value it is forced to, and how to read and
set it on an `EcoConfig`.
-}
type alias ProfileSetting =
    { key : String
    , value : Bool
    , get : EcoConfig -> Bool
    , set : Bool -> EcoConfig -> EcoConfig
    }


{-| The JVM profile (E11, JVM_PROFILE_001): the settings `eco make
--output=x.jar` forces, after the file, the environment and the command line,
before `hash`. Each turns off a rewrite whose ops the JVM lowering does not
implement (eco-jvmc names the switch when one gets through, JVM_CGEN_003), or,
for `list.chunks`, keeps the List templates that give `List.map` its native
callback order (JVM_LIST_001), or, for `projectionLayouts`, turns on the
`layout` of every projection, which the JVM's per-layout classes are keyed by
(JVM_CGEN_009), or, for `hashIntrinsic`, `hashedSpine` and `arrayTemplates`,
keeps on the hash ops and JsArray callback ops the JVM lowering implements since
phase 5 (plans/jvm-phase5-05-compiler-switches.md, H16), or, for
`stringTemplates`, turns on the String and elm/parser callback ops the JVM
lowers since phase 5 while `spanIntrinsics` stays off, or, for `valueEqTypes`,
records the operand type on `eco.value.eq` so that the JVM lowering generates a
per-type equality method, so that a jar build always gets them. Every other setting stays the user's.

`test/jvm/eco-jvm-profile.json`, which the JVM test corpus is compiled with,
sets exactly these keys to these values; `Compiler.ConfigJvmProfileTest` and
`test/scripts/jar-output.test.js` check that.

-}
jvmProfile : List ProfileSetting
jvmProfile =
    let
        repr key value get set =
            ProfileSetting ("repr." ++ key) value (\c -> get c.repr) (\b c -> { c | repr = set b c.repr })
    in
    [ repr "eraseWrappers" False .eraseWrappers (\b r -> { r | eraseWrappers = b })
    , repr "eraseUnboxed" False .eraseUnboxed (\b r -> { r | eraseUnboxed = b })
    , repr "nullableMaybe" False .nullableMaybe (\b r -> { r | nullableMaybe = b })
    , repr "nullableUser" False .nullableUser (\b r -> { r | nullableUser = b })
    , repr "taggedUnions" False .taggedUnions (\b r -> { r | taggedUnions = b })
    , repr "sretCtors" False .sretCtors (\b r -> { r | sretCtors = b })
    , ProfileSetting "aggPromote" False .aggPromote (\b c -> { c | aggPromote = b })
    , ProfileSetting "sretResults" False .sretResults (\b c -> { c | sretResults = b })
    , ProfileSetting "sretFresh" False .sretFresh (\b c -> { c | sretFresh = b })
    , ProfileSetting "sretTailFuncs" False .sretTailFuncs (\b c -> { c | sretTailFuncs = b })
    , ProfileSetting "psplitParams" False .psplitParams (\b c -> { c | psplitParams = b })
    , ProfileSetting "hashIntrinsic" True .hashIntrinsic (\b c -> { c | hashIntrinsic = b })
    , ProfileSetting "hashedSpine" True .hashedSpine (\b c -> { c | hashedSpine = b })
    , ProfileSetting "list.chunks" True (\c -> c.list.chunks) (\b c -> { c | list = setChunks b c.list })
    , ProfileSetting "bytesFusion.enabled" True (\c -> c.bytesFusion.enabled) (\b c -> { c | bytesFusion = setFusionEnabled b c.bytesFusion })
    , ProfileSetting "bytesFusion.decode" False (\c -> c.bytesFusion.decode) (\b c -> { c | bytesFusion = setFusionDecode b c.bytesFusion })
    , ProfileSetting "kernelGcLeaf" False .kernelGcLeaf (\b c -> { c | kernelGcLeaf = b })
    , ProfileSetting "arrayTemplates" True .arrayTemplates (\b c -> { c | arrayTemplates = b })
    , ProfileSetting "spanIntrinsics" False .spanIntrinsics (\b c -> { c | spanIntrinsics = b })
    , ProfileSetting "stringTemplates" True stringTemplatesOn (\b c -> { c | stringTemplates = Just b })
    , ProfileSetting "valueEqTypes" True .valueEqTypes (\b c -> { c | valueEqTypes = b })
    , ProfileSetting "projectionLayouts" True .projectionLayouts (\b c -> { c | projectionLayouts = b })
    ]


{-| `cfg` with every `jvmProfile` setting forced to its value.
-}
forJvm : EcoConfig -> EcoConfig
forJvm cfg =
    List.foldl (\s c -> s.set s.value c) cfg jvmProfile


{-| `l` with `chunks` set to `b`.
-}
setChunks : Bool -> ListConfig -> ListConfig
setChunks b l =
    { l | chunks = b }


{-| `f` with `enabled` set to `b`.
-}
setFusionEnabled : Bool -> BytesFusionConfig -> BytesFusionConfig
setFusionEnabled b f =
    { f | enabled = b }


{-| `f` with `decode` set to `b`.
-}
setFusionDecode : Bool -> BytesFusionConfig -> BytesFusionConfig
setFusionDecode b f =
    { f | decode = b }


{-| The `repr` settings of `default`: every representation pass on, and the
census and the validation off. `knownCtorCase` was opt-in while its gate was the
self-compile's site count (K0-D, which found none); its gate is now the E2E
fixtures `test/eco-mlir/src/KnownCtorCaseFoldTest.elm` and
`test/elm/src/KnownCtorCaseTest.elm` (plans/constructor-representation-levels.md
§8.2, 2026-11-21).
-}
defaultRepr : ReprConfig
defaultRepr =
    { eraseWrappers = True
    , eraseUnboxed = True
    , nullableMaybe = True
    , nullableUser = True
    , knownCtorCase = True
    , sretCtors = True
    , taggedUnions = True
    , census = Nothing
    , validate = False
    }


{-| A decoder for an `eco-config.json` document that fills the keys it omits
from `default`: `decoderWith default`.
-}
decoder : D.Decoder x EcoConfig
decoder =
    decoderWith default


{-| A decoder for an `eco-config.json` document, which must be a JSON object,
that fills every key the document omits from `base`.

Every key is optional, in the document and in each object within it, and a
missing key takes its value from `base`. Unknown keys are ignored. The
exceptions are these:

  - An `engine`, `borrow.reify` or `native.parallelOpt` string that is not
    recognized, or is missing, gives `base`'s value.
  - The two `LssStampConfig` settings are read from the `mono.lss` object
    itself, as `instanceQualMaxInstances` and `census`.

`base` is the build mode's defaults (`default` for optimized mode, `devDefaults`
for dev mode), so a setting the file names overrides the mode's default for
that setting alone, and one it does not name keeps the mode's default.

The decoder never fails with a problem of its own, so its problem type is left
open.

-}
decoderWith : EcoConfig -> D.Decoder x EcoConfig
decoderWith base =
    D.pure EcoConfig
        |> D.apply (D.optionalField "inline" (inlineDecoder base.inline) base.inline)
        |> D.apply (D.optionalField "bytesFusion" (bytesFusionDecoder base.bytesFusion) base.bytesFusion)
        |> D.apply (D.optionalField "logicalTypes" (logicalTypesDecoder base.logicalTypes) base.logicalTypes)
        |> D.apply (D.optionalField "cafMemo" (cafMemoDecoder base.cafMemo) base.cafMemo)
        |> D.apply (D.optionalField "mono" (monoDecoder base.mono) base.mono)
        |> D.apply (D.optionalField "borrow" (borrowDecoder base.borrow) base.borrow)
        |> D.apply (D.optionalField "list" (listDecoder base.list) base.list)
        |> D.apply (D.optionalField "aggPromote" D.bool base.aggPromote)
        |> D.apply (D.optionalField "ctorInline" D.bool base.ctorInline)
        |> D.apply (D.optionalField "sretResults" D.bool base.sretResults)
        |> D.apply (D.optionalField "psplitParams" D.bool base.psplitParams)
        |> D.apply (D.optionalField "sretFresh" D.bool base.sretFresh)
        |> D.apply (D.optionalField "sretTailFuncs" D.bool base.sretTailFuncs)
        |> D.apply (D.optionalField "stringLengthOp" D.bool base.stringLengthOp)
        |> D.apply (D.optionalField "appendSplit" D.bool base.appendSplit)
        |> D.apply (D.optionalField "stringOrderIntrinsic" D.bool base.stringOrderIntrinsic)
        |> D.apply (D.optionalField "valueEq" D.bool base.valueEq)
        |> D.apply (D.optionalField "valueEqTypes" D.bool base.valueEqTypes)
        |> D.apply (D.optionalField "arrayTemplates" D.bool base.arrayTemplates)
        |> D.apply (D.optionalField "spanIntrinsics" D.bool base.spanIntrinsics)
        |> D.apply (D.optionalField "stringTemplates" (D.map Just D.bool) base.stringTemplates)
        |> D.apply (D.optionalField "projectionLayouts" D.bool base.projectionLayouts)
        |> D.apply (D.optionalField "stringTinySliceLimit" D.int base.stringTinySliceLimit)
        |> D.apply (D.optionalField "hashIntrinsic" D.bool base.hashIntrinsic)
        |> D.apply (D.optionalField "hashedSpine" D.bool base.hashedSpine)
        |> D.apply (D.optionalField "hashedCensus" D.bool base.hashedCensus)
        |> D.apply (D.optionalField "kernelGcLeaf" D.bool base.kernelGcLeaf)
        |> D.apply (D.optionalField "callPurityAttrs" D.bool base.callPurityAttrs)
        |> D.apply (D.optionalField "constThunks" D.int base.constThunks)
        |> D.apply (D.optionalField "constThunksReport" D.bool base.constThunksReport)
        |> D.apply (D.optionalField "cse" (cseDecoder base.cse) base.cse)
        |> D.apply (D.optionalField "gc" (gcDecoder base.gc) base.gc)
        |> D.apply (D.optionalField "repr" (reprDecoder base.repr) base.repr)
        |> D.apply (D.optionalField "native" (nativeDecoder base.native) base.native)
        |> D.apply (D.optionalField "names" (namesDecoder base.names) base.names)
        |> D.apply (D.optionalField "test" (testDecoder base.test) base.test)


{-| A decoder for the `test` object, each key falling back to `base`.
-}
testDecoder : TestConfig -> D.Decoder x TestConfig
testDecoder base =
    D.pure TestConfig
        |> D.apply (D.optionalField "shuffle" D.int base.shuffle)
        |> D.apply (D.optionalField "shuffleSolver" D.bool base.shuffleSolver)
        |> D.apply (D.optionalField "staleCheck" D.bool base.staleCheck)
        |> D.apply (D.optionalField "pruneDead" D.bool base.pruneDead)
        |> D.apply (D.optionalField "inject" D.int base.inject)
        |> D.apply (D.optionalField "freshVars" D.bool base.freshVars)
        |> D.apply (D.optionalField "permutePicks" D.int base.permutePicks)
        |> D.apply (D.optionalField "itemTimes" D.bool base.itemTimes)
        |> D.apply (D.optionalField "loopCheck" D.int base.loopCheck)
        |> D.apply (D.optionalField "loopSample" D.int base.loopSample)
        |> D.apply (D.optionalField "loopDump" D.string base.loopDump)


{-| A decoder for the `names` object, each key falling back to `base`.
-}
namesDecoder : NamesConfig -> D.Decoder x NamesConfig
namesDecoder base =
    D.pure NamesConfig
        |> D.apply (D.optionalField "stable" D.bool base.stable)
        |> D.apply (D.optionalField "typeDescs" D.bool base.typeDescs)
        |> D.apply (D.optionalField "monoKeys" D.bool base.monoKeys)
        |> D.apply (D.optionalField "monoKeysDump" D.string base.monoKeysDump)
        |> D.apply (D.optionalField "monoKeysParts" D.int base.monoKeysParts)
        |> D.apply (D.optionalField "dump" D.string base.dump)
        |> D.apply (D.optionalField "unitsDump" D.string base.unitsDump)
        |> D.apply (D.optionalField "bundle" D.bool base.bundle)
        |> D.apply (D.optionalField "slicesDump" D.string base.slicesDump)
        |> D.apply (D.map (Maybe.withDefault base.unitCache) (D.optionalField "unitCache" (D.map unitCacheFromString D.string) Nothing))
        |> D.apply (D.map (Maybe.withDefault base.specState) (D.optionalField "specState" (D.map unitCacheFromString D.string) Nothing))


{-| A decoder for the `native` object, each key falling back to `base`. A
`parallelOpt` string that `parallelOptFromString` does not recognize gives `base`'s
value. It does not check the ranges of the numbers; `clamp` does.
-}
nativeDecoder : NativeConfig -> D.Decoder x NativeConfig
nativeDecoder base =
    D.pure
        (\optLevel splitCodegen parallelOpt ->
            { optLevel = optLevel
            , splitCodegen = splitCodegen
            , parallelOpt = Maybe.withDefault base.parallelOpt parallelOpt
            }
        )
        |> D.apply (D.optionalField "optLevel" D.int base.optLevel)
        |> D.apply (D.optionalField "splitCodegen" D.int base.splitCodegen)
        |> D.apply (D.optionalField "parallelOpt" (D.map parallelOptFromString D.string) Nothing)


{-| A decoder for the `repr` object, each key falling back to `base`.
-}
reprDecoder : ReprConfig -> D.Decoder x ReprConfig
reprDecoder base =
    D.pure ReprConfig
        |> D.apply (D.optionalField "eraseWrappers" D.bool base.eraseWrappers)
        |> D.apply (D.optionalField "eraseUnboxed" D.bool base.eraseUnboxed)
        |> D.apply (D.optionalField "nullableMaybe" D.bool base.nullableMaybe)
        |> D.apply (D.optionalField "nullableUser" D.bool base.nullableUser)
        |> D.apply (D.optionalField "knownCtorCase" D.bool base.knownCtorCase)
        |> D.apply (D.optionalField "sretCtors" D.bool base.sretCtors)
        |> D.apply (D.optionalField "taggedUnions" D.bool base.taggedUnions)
        |> D.apply (D.optionalField "census" (D.map Just D.string) base.census)
        |> D.apply (D.optionalField "validate" D.bool base.validate)


{-| A decoder for the `gc` object, each key falling back to `base`.
-}
gcDecoder : GcConfig -> D.Decoder x GcConfig
gcDecoder base =
    D.pure GcConfig
        |> D.apply (D.optionalField "preLink" D.bool base.preLink)
        |> D.apply (D.optionalField "report" D.bool base.report)


{-| A decoder for the `list` object, each key falling back to `base`.
-}
listDecoder : ListConfig -> D.Decoder x ListConfig
listDecoder base =
    D.pure ListConfig
        |> D.apply (D.optionalField "chunks" D.bool base.chunks)
        |> D.apply (D.optionalField "consIntrinsic" D.bool base.consIntrinsic)
        |> D.apply (D.optionalField "report" D.bool base.report)


{-| A decoder for the `cse` object, each key falling back to `base`.
-}
cseDecoder : CseConfig -> D.Decoder x CseConfig
cseDecoder base =
    D.pure CseConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "report" D.bool base.report)
        |> D.apply (D.optionalField "minCost" D.int base.minCost)
        |> D.apply (D.optionalField "maxPerDef" D.int base.maxPerDef)
        |> D.apply (D.optionalField "hashMerge" D.bool base.hashMerge)


{-| A decoder for the `inline` object, which has a key for every field of
`InlineConfig`, each falling back to `base`.
-}
inlineDecoder : InlineConfig -> D.Decoder x InlineConfig
inlineDecoder base =
    D.pure InlineConfig
        |> D.apply (D.optionalField "preMonoThreshold" D.int base.preMonoThreshold)
        |> D.apply (D.optionalField "postMonoThreshold" D.int base.postMonoThreshold)
        |> D.apply (D.optionalField "etaThreshold" D.int base.etaThreshold)
        |> D.apply (D.optionalField "whitelist" (D.list D.string) base.whitelist)
        |> D.apply (D.optionalField "blacklist" (D.list D.string) base.blacklist)
        |> D.apply (D.optionalField "maxPerFunction" D.int base.maxPerFunction)
        |> D.apply (D.optionalField "preMonoFixpointIterations" D.int base.preMonoFixpointIterations)
        |> D.apply (D.optionalField "postMonoFixpointIterations" D.int base.postMonoFixpointIterations)
        |> D.apply (D.optionalField "hofThreshold" D.int base.hofThreshold)
        |> D.apply (D.optionalField "loopify" D.bool base.loopify)
        |> D.apply (D.optionalField "arityRaise" D.bool base.arityRaise)
        |> D.apply (D.optionalField "raiseAppliedShareMin" D.int base.raiseAppliedShareMin)
        |> D.apply (D.optionalField "partialHof" D.bool base.partialHof)
        |> D.apply (D.optionalField "preserveSets" D.bool base.preserveSets)
        |> D.apply (D.optionalField "pruneDead" D.bool base.pruneDead)
        |> D.apply (D.optionalField "preMono" D.bool base.preMono)
        |> D.apply (D.optionalField "postMono" D.bool base.postMono)
        |> D.apply (D.optionalField "etaExpand" D.bool base.etaExpand)
        |> D.apply (D.optionalField "etaOnly" (D.list D.string) base.etaOnly)
        |> D.apply (D.optionalField "etaKernels" D.bool base.etaKernels)
        |> D.apply (D.optionalField "report" D.bool base.report)
        |> D.apply (D.optionalField "kernelFactsDce" D.bool base.kernelFactsDce)
        |> D.apply (D.optionalField "kernelCostClasses" D.bool base.kernelCostClasses)
        |> D.apply (D.optionalField "kernelCostInline" D.int base.kernelCostInline)
        |> D.apply (D.optionalField "kernelCostGcLeaf" D.int base.kernelCostGcLeaf)
        |> D.apply (D.optionalField "kernelCostAlloc" D.int base.kernelCostAlloc)
        |> D.apply (D.optionalField "kernelCostHof" D.int base.kernelCostHof)
        |> D.apply (D.optionalField "aliasForward" D.bool base.aliasForward)


{-| A decoder for the `bytesFusion` object, falling back to `base`.
-}
bytesFusionDecoder : BytesFusionConfig -> D.Decoder x BytesFusionConfig
bytesFusionDecoder base =
    D.pure BytesFusionConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "decode" D.bool base.decode)


{-| A decoder for the `cafMemo` object, each key falling back to `base`. The
hoisting settings are in a nested `hoist` object.
-}
cafMemoDecoder : CafMemoConfig -> D.Decoder x CafMemoConfig
cafMemoDecoder base =
    D.pure CafMemoConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "scalars" D.bool base.scalars)
        |> D.apply (D.optionalField "census" D.bool base.census)
        |> D.apply (D.optionalField "dedupe" D.bool base.dedupe)
        |> D.apply (D.optionalField "hoist" (cafHoistDecoder base.hoist) base.hoist)


{-| A decoder for the `cafMemo.hoist` object, each key falling back to
`base`.
-}
cafHoistDecoder : CafHoistConfig -> D.Decoder x CafHoistConfig
cafHoistDecoder base =
    D.pure CafHoistConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "constData" D.bool base.constData)
        |> D.apply (D.optionalField "minNodes" D.int base.minNodes)
        |> D.apply (D.optionalField "maxHoists" D.int base.maxHoists)


{-| A decoder for the `logicalTypes` object, falling back to `base`. It does
not check the range of `customMaxFields`; `clamp` does.
-}
logicalTypesDecoder : LogicalTypesConfig -> D.Decoder x LogicalTypesConfig
logicalTypesDecoder base =
    D.pure LogicalTypesConfig
        |> D.apply (D.optionalField "customMaxFields" D.int base.customMaxFields)


{-| A decoder for the `borrow` object, each key falling back to `base`.
`reify` is a string, read as `borrowReifyFromString` reads it, and one it does
not recognize, or a missing one, gives `base`'s.
-}
borrowDecoder : BorrowConfig -> D.Decoder x BorrowConfig
borrowDecoder base =
    D.pure
        (\enabled reifyStr report validate ->
            { enabled = enabled
            , reify = Maybe.withDefault base.reify (Maybe.andThen borrowReifyFromString reifyStr)
            , report = report
            , validate = validate
            }
        )
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "reify" (D.map Just D.string) Nothing)
        |> D.apply (D.optionalField "report" D.bool base.report)
        |> D.apply (D.optionalField "validate" D.bool base.validate)


{-| Returns the `BorrowReify` that `s` names, `"off"` or `"rc"`, ignoring case
and surrounding whitespace, or `Nothing` for any other string.
-}
borrowReifyFromString : String -> Maybe BorrowReify
borrowReifyFromString s =
    case String.toLower (String.trim s) of
        "off" ->
            Just ROff

        "rc" ->
            Just RRc

        _ ->
            Nothing


{-| A decoder for the `mono` object, which has the keys `engine`, `diffDump`,
`validate`, `stagingReport`, `lss` and `limits`.

A missing `engine`, or one that is not recognized, gives `base`'s engine.

-}
monoDecoder : MonoConfig -> D.Decoder x MonoConfig
monoDecoder base =
    D.pure
        (\engine diffDump validate stagingReport lss limits ->
            { engine = Maybe.withDefault base.engine engine
            , diffDump = diffDump
            , validate = validate
            , stagingReport = stagingReport
            , lss = lss
            , limits = limits
            }
        )
        |> D.apply (D.optionalField "engine" (D.map monoEngineFromString D.string) Nothing)
        |> D.apply (D.optionalField "diffDump" D.bool base.diffDump)
        |> D.apply (D.optionalField "validate" D.bool base.validate)
        |> D.apply (D.optionalField "stagingReport" D.bool base.stagingReport)
        |> D.apply (D.optionalField "lss" (lssDecoder base.lss) base.lss)
        |> D.apply (D.optionalField "limits" (specLimitsDecoder base.limits) base.limits)


{-| A decoder for the `mono.limits` object, each key falling back to
`base`.
-}
specLimitsDecoder : SpecLimits -> D.Decoder x SpecLimits
specLimitsDecoder base =
    D.pure SpecLimits
        |> D.apply (D.optionalField "specTypeNodes" D.int base.specTypeNodes)
        |> D.apply (D.optionalField "specBreadth" D.int base.specBreadth)


{-| A decoder for the `mono.lss` object, each key falling back to `base`.
The `stamp` settings are read from this same object, by
`lssInstanceQualDecoder`.
-}
lssDecoder : LssConfig -> D.Decoder x LssConfig
lssDecoder base =
    D.pure LssConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "maxSetSize" D.int base.maxSetSize)
        |> D.apply (D.optionalField "maxSpecsPerGlobal" D.int base.maxSpecsPerGlobal)
        |> D.apply (D.optionalField "report" D.bool base.report)
        |> D.apply (D.optionalField "qCensus" D.bool base.qCensus)
        |> D.apply (D.optionalField "arrowCensus" D.bool base.arrowCensus)
        |> D.apply (lssInstanceQualDecoder base.stamp)


{-| A decoder for the instance-qualification settings, read from the `mono.lss`
object itself rather than from a nested one: `instanceQualMaxInstances` gives
`maxInstances` and `census` gives `census`, each falling back to `base`.
-}
lssInstanceQualDecoder : LssStampConfig -> D.Decoder x LssStampConfig
lssInstanceQualDecoder base =
    D.pure LssStampConfig
        |> D.apply (D.optionalField "instanceQualMaxInstances" D.int base.maxInstances)
        |> D.apply (D.optionalField "census" D.bool base.census)


{-| Returns the engine that `s` names, `"subst"`, `"solver"` or `"diff"`,
ignoring case and surrounding whitespace, or `Nothing` for any other string.
-}
monoEngineFromString : String -> Maybe MonoEngine
monoEngineFromString s =
    case String.toLower (String.trim s) of
        "subst" ->
            Just EngineSubst

        "solver" ->
            Just EngineSolver

        "diff" ->
            Just EngineDiff

        _ ->
            Nothing


{-| Returns `cfg` with every setting that has hard bounds brought within them,
together with a warning for each setting it changed.

`logicalTypes.customMaxFields` is brought within 1 to 24, `native.optLevel`
within 0 to 3, a negative `native.splitCodegen` to 0, and an `inline.whitelist`
or `inline.blacklist` entry that `parseInlineName` rejects is dropped.

-}
clamp : EcoConfig -> ( EcoConfig, List String )
clamp cfg =
    let
        cmf =
            cfg.logicalTypes.customMaxFields

        ( cfg1, cmfWarnings ) =
            if cmf < 1 || cmf > 24 then
                let
                    clamped =
                        Basics.clamp 1 24 cmf
                in
                ( { cfg | logicalTypes = { customMaxFields = clamped } }
                , [ "eco-config.json: logicalTypes.customMaxFields "
                        ++ String.fromInt cmf
                        ++ " is out of range [1,24]; clamped to "
                        ++ String.fromInt clamped
                        ++ "."
                  ]
                )

            else
                ( cfg, [] )

        ( whitelist, whitelistWarnings ) =
            keepInlineNames "whitelist" cfg1.inline.whitelist

        ( blacklist, blacklistWarnings ) =
            keepInlineNames "blacklist" cfg1.inline.blacklist

        inline =
            cfg1.inline

        ( native, nativeWarnings ) =
            clampNative cfg1.native
    in
    ( { cfg1 | inline = { inline | whitelist = whitelist, blacklist = blacklist }, native = native }
    , cmfWarnings ++ whitelistWarnings ++ blacklistWarnings ++ nativeWarnings
    )


{-| Returns `native` with `optLevel` brought within 0 to 3 and a negative
`splitCodegen` made 0, and a warning for each one changed.
-}
clampNative : NativeConfig -> ( NativeConfig, List String )
clampNative native =
    let
        optLevel =
            Basics.clamp 0 3 native.optLevel

        splitCodegen =
            max 0 native.splitCodegen

        warn key from to =
            "eco-config.json: native."
                ++ key
                ++ " "
                ++ String.fromInt from
                ++ " is out of range; clamped to "
                ++ String.fromInt to
                ++ "."
    in
    ( { native | optLevel = optLevel, splitCodegen = splitCodegen }
    , List.filterMap identity
        [ if optLevel /= native.optLevel then
            Just (warn "optLevel" native.optLevel optLevel)

          else
            Nothing
        , if splitCodegen /= native.splitCodegen then
            Just (warn "splitCodegen" native.splitCodegen splitCodegen)

          else
            Nothing
        ]
    )


{-| Returns the entries of the inline list `field` that `parseInlineName`
accepts, and a warning for each one it rejects.
-}
keepInlineNames : String -> List String -> ( List String, List String )
keepInlineNames field entries =
    List.foldr
        (\entry ( kept, warnings ) ->
            case parseInlineName entry of
                Just _ ->
                    ( entry :: kept, warnings )

                Nothing ->
                    ( kept
                    , ("eco-config.json: inline."
                        ++ field
                        ++ " entry \""
                        ++ entry
                        ++ "\" is not package:Module.name or Module.name; ignored."
                      )
                        :: warnings
                    )
        )
        ( [], [] )
        entries



-- INLINE NAMES


{-| An inliner whitelist or blacklist entry, parsed: the package as
`author/project`, or `Nothing` for a bare name, which names a definition of
the program being compiled; the module; and the definition.
-}
type alias InlineName =
    { package : Maybe String
    , moduleName : String
    , name : String
    }


{-| Parses an inliner whitelist or blacklist entry: `package:Module.name`, such
as `elm/core:List.map`, or a bare `Module.name`. The module is everything before
the last `.`.

It answers `Nothing` for anything else: no `.`, an empty module, module part or
name, more than one `:`, or a package that is not two non-empty names around one
`/`. It lives here rather than beside the inliner so that this module, which
the inliner imports, can check the entries of `eco-config.json` without
importing the inliner.

-}
parseInlineName : String -> Maybe InlineName
parseInlineName entry =
    let
        qualified pkg qn =
            case List.reverse (String.split "." qn) of
                name :: revModule ->
                    let
                        moduleParts =
                            List.reverse revModule
                    in
                    if name == "" || List.isEmpty moduleParts || List.any String.isEmpty moduleParts then
                        Nothing

                    else
                        Just { package = pkg, moduleName = String.join "." moduleParts, name = name }

                [] ->
                    Nothing
    in
    case String.split ":" entry of
        [ qn ] ->
            qualified Nothing qn

        [ pkg, qn ] ->
            case String.split "/" pkg of
                [ author, project ] ->
                    if author == "" || project == "" then
                        Nothing

                    else
                        qualified (Just pkg) qn

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the cache key for `cfg`: a version token, then tokens for its
artifact-affecting settings and for the three read-only censuses, joined
by `|`. The version token is raised when the compiler's output changes with the
settings unchanged (`v2`: the order-free solver,
plans/incremental-front-end-05-skip-global-phase.md M-1).

The key depends on nothing else, so a file that spells out `default` gets the
same key as no file at all. No token comes from any `report` setting,
`cafMemo.census`, `constThunksReport`, `hashedCensus`, `mono.diffDump`, `mono.validate`,
`mono.limits`, `gc`, any `borrow` setting, any `native` setting, or any `test`
setting but the two shuffles.

Many switches have a token only when on, and many limits only when they
differ from `default`. Among the engines, `EngineSolver` and `EngineDiff` have
a token and `EngineSubst` has none. The LSS tokens appear whatever the engine,
though `EngineSolver` is the only engine that reads `LssConfig`.

-}
hash : EcoConfig -> String
hash cfg =
    String.join "|"
        ([ "v3"
         , "preThr=" ++ String.fromInt cfg.inline.preMonoThreshold
         , "postThr=" ++ String.fromInt cfg.inline.postMonoThreshold
         , "etaThr=" ++ String.fromInt cfg.inline.etaThreshold
         , "phof="
            ++ (if cfg.inline.partialHof then
                    "1"

                else
                    "0"
               )
         , "psets="
            ++ (if cfg.inline.preserveSets then
                    "1"

                else
                    "0"
               )
         , "prune="
            ++ (if cfg.inline.pruneDead then
                    "1"

                else
                    "0"
               )
         , "preInl="
            ++ (if cfg.inline.preMono then
                    "1"

                else
                    "0"
               )
         , "postInl="
            ++ (if cfg.inline.postMono then
                    "1"

                else
                    "0"
               )
         , "eta="
            ++ (if cfg.inline.etaExpand then
                    "1"

                else
                    "0"
               )
         , "etaOnly=" ++ String.join "," cfg.inline.etaOnly
         , "etaKernels="
            ++ (if cfg.inline.etaKernels then
                    "1"

                else
                    "0"
               )
         , "afwd="
            ++ (if cfg.inline.aliasForward then
                    "1"

                else
                    "0"
               )
         , "wl=" ++ String.join "," cfg.inline.whitelist
         , "bl=" ++ String.join "," cfg.inline.blacklist
         , "mpf=" ++ String.fromInt cfg.inline.maxPerFunction
         , "preFpi=" ++ String.fromInt cfg.inline.preMonoFixpointIterations
         , "postFpi=" ++ String.fromInt cfg.inline.postMonoFixpointIterations
         , "hthr=" ++ String.fromInt cfg.inline.hofThreshold
         , "loop="
            ++ (if cfg.inline.loopify then
                    "1"

                else
                    "0"
               )
         , "bf="
            ++ (if cfg.bytesFusion.enabled then
                    "1"

                else
                    "0"
               )
         , "cmf=" ++ String.fromInt cfg.logicalTypes.customMaxFields
         ]
            ++ (if cfg.cafMemo.enabled then
                    [ "cafm=1" ]

                else
                    []
               )
            ++ (if cfg.cafMemo.enabled && cfg.cafMemo.scalars then
                    [ "cafs=1" ]

                else
                    []
               )
            ++ (if cfg.cafMemo.dedupe then
                    [ "cafd=1" ]

                else
                    []
               )
            ++ (if cfg.cafMemo.hoist.enabled || cfg.cafMemo.hoist.constData then
                    (if cfg.cafMemo.hoist.enabled then
                        "cafh=1"

                     else
                        "cafhD=1"
                    )
                        :: ((if cfg.cafMemo.hoist.minNodes /= default.cafMemo.hoist.minNodes then
                                [ "cafhN=" ++ String.fromInt cfg.cafMemo.hoist.minNodes ]

                             else
                                []
                            )
                                ++ (if cfg.cafMemo.hoist.maxHoists /= default.cafMemo.hoist.maxHoists then
                                        [ "cafhM=" ++ String.fromInt cfg.cafMemo.hoist.maxHoists ]

                                    else
                                        []
                                   )
                           )

                else
                    []
               )
            ++ (if cfg.inline.arityRaise then
                    "ar=1"
                        :: (if cfg.inline.raiseAppliedShareMin > 0 then
                                [ "arm=" ++ String.fromInt cfg.inline.raiseAppliedShareMin ]

                            else
                                []
                           )

                else
                    []
               )
            ++ (if cfg.inline.kernelFactsDce then
                    [ "kfdce=1" ]

                else
                    []
               )
            ++ (if cfg.callPurityAttrs then
                    [ "cpur=1" ]

                else
                    []
               )
            ++ (if cfg.cse.enabled then
                    "cse=1"
                        :: (if cfg.cse.minCost /= default.cse.minCost then
                                [ "cseMin=" ++ String.fromInt cfg.cse.minCost ]

                            else
                                []
                           )
                        ++ (if cfg.cse.maxPerDef /= default.cse.maxPerDef then
                                [ "cseMax=" ++ String.fromInt cfg.cse.maxPerDef ]

                            else
                                []
                           )

                else
                    []
               )
            ++ (if cfg.inline.kernelCostClasses then
                    [ "kcc="
                        ++ String.fromInt cfg.inline.kernelCostInline
                        ++ "/"
                        ++ String.fromInt cfg.inline.kernelCostGcLeaf
                        ++ "/"
                        ++ String.fromInt cfg.inline.kernelCostAlloc
                        ++ "/"
                        ++ String.fromInt cfg.inline.kernelCostHof
                    ]

                else
                    []
               )
            ++ (case cfg.mono.engine of
                    EngineSubst ->
                        []

                    EngineSolver ->
                        [ "mono=solver" ]

                    EngineDiff ->
                        [ "mono=diff" ]
               )
            ++ (let
                    lss =
                        cfg.mono.lss
                in
                List.concat
                    [ if lss.enabled then
                        [ "lss=1" ]

                      else
                        []
                    , if lss.maxSetSize /= defaultLss.maxSetSize then
                        [ "lssS=" ++ String.fromInt lss.maxSetSize ]

                      else
                        []
                    , if lss.maxSpecsPerGlobal /= defaultLss.maxSpecsPerGlobal then
                        [ "lssB=" ++ String.fromInt lss.maxSpecsPerGlobal ]

                      else
                        []
                    , if lss.stamp.maxInstances /= defaultLss.stamp.maxInstances then
                        [ "lssIQM=" ++ String.fromInt lss.stamp.maxInstances ]

                      else
                        []

                    -- The three census tokens change no generated code; they keep
                    -- a census build in cache entries of its own.
                    , if lss.qCensus /= defaultLss.qCensus then
                        [ "lssQC="
                            ++ (if lss.qCensus then
                                    "1"

                                else
                                    "0"
                               )
                        ]

                      else
                        []
                    , if lss.stamp.census /= defaultLss.stamp.census then
                        [ "lssCen="
                            ++ (if lss.stamp.census then
                                    "1"

                                else
                                    "0"
                               )
                        ]

                      else
                        []
                    , if lss.arrowCensus /= defaultLss.arrowCensus then
                        [ "lssAC="
                            ++ (if lss.arrowCensus then
                                    "1"

                                else
                                    "0"
                               )
                        ]

                      else
                        []
                    ]
               )
            ++ (if cfg.list.chunks then
                    [ "lchunks=1" ]

                else
                    []
               )
            ++ (if cfg.list.consIntrinsic then
                    [ "lcons=1" ]

                else
                    []
               )
            ++ (if cfg.aggPromote then
                    [ "aggp=1" ]

                else
                    []
               )
            ++ (if cfg.ctorInline then
                    [ "ctori=1" ]

                else
                    []
               )
            ++ reprHashTokens cfg.repr
            ++ (if cfg.sretResults then
                    [ "sretr=1" ]

                else
                    []
               )
            ++ (if cfg.psplitParams then
                    [ "psplit=1" ]

                else
                    []
               )
            ++ (if cfg.sretFresh then
                    [ "sretf=1" ]

                else
                    []
               )
            ++ (if cfg.sretTailFuncs then
                    [ "srtf=1" ]

                else
                    []
               )
            ++ (if cfg.stringLengthOp then
                    [ "strlen=1" ]

                else
                    []
               )
            ++ (if cfg.appendSplit then
                    [ "apsplit=1" ]

                else
                    []
               )
            ++ (if cfg.stringOrderIntrinsic then
                    [ "strord=1" ]

                else
                    []
               )
            ++ (if cfg.valueEq then
                    [ "veq=1" ]

                else
                    []
               )
            ++ (if cfg.arrayTemplates then
                    [ "arrtmpl=1" ]

                else
                    []
               )
            ++ (if cfg.spanIntrinsics then
                    []

                else
                    [ "span=0" ]
               )
            ++ (if stringTemplatesOn cfg == cfg.spanIntrinsics then
                    []

                else if stringTemplatesOn cfg then
                    [ "stmpl=1" ]

                else
                    [ "stmpl=0" ]
               )
            ++ (if cfg.valueEqTypes then
                    [ "veqty=1" ]

                else
                    []
               )
            ++ (if cfg.bytesFusion.decode then
                    []

                else
                    [ "bfd=0" ]
               )
            ++ (if cfg.projectionLayouts then
                    [ "playout=1" ]

                else
                    []
               )
            ++ [ "strtiny=" ++ String.fromInt cfg.stringTinySliceLimit ]
            ++ (if cfg.hashIntrinsic then
                    [ "hash=1" ]

                else
                    []
               )
            ++ (if cfg.hashedSpine then
                    []

                else
                    [ "hsp=0" ]
               )
            ++ (if cfg.cse.hashMerge then
                    [ "hcse=1" ]

                else
                    []
               )
            ++ (if cfg.constThunks > 0 then
                    [ "cthk=" ++ String.fromInt cfg.constThunks ]

                else
                    []
               )
            ++ (if cfg.kernelGcLeaf then
                    [ "kgcl=1" ]

                else
                    []
               )
            ++ (if cfg.names.stable then
                    []

                else
                    [ "nst=0" ]
               )
            ++ (if typeDescsOn cfg.names then
                    [ "ntd=1" ]

                else
                    []
               )
            ++ (if bundleOn cfg.names then
                    [ "bndl=1" ]

                else
                    []
               )
            ++ (if cfg.mono.stagingReport then
                    [ "stgRep=1" ]

                else
                    []
               )
            ++ (if cfg.names.monoKeys then
                    [ "nmk=1" ]

                else
                    []
               )
            ++ (if cfg.test.shuffle /= 0 then
                    [ "shuf=" ++ String.fromInt cfg.test.shuffle ]

                else
                    []
               )
            ++ (if cfg.test.shuffleSolver then
                    [ "shufs" ]

                else
                    []
               )
        )


{-| The `hash` tokens of the `repr` settings that are on.
-}
reprHashTokens : ReprConfig -> List String
reprHashTokens repr =
    List.filterMap identity
        [ if repr.eraseWrappers then
            Just "ew=1"

          else
            Nothing
        , if repr.eraseUnboxed then
            Just "ewu=1"

          else
            Nothing
        , if repr.nullableMaybe then
            Just "nm=1"

          else
            Nothing
        , if repr.nullableUser then
            Just "nmu=1"

          else
            Nothing
        , if repr.knownCtorCase then
            Just "kcc=1"

          else
            Nothing
        , if repr.sretCtors then
            Just "sretc=1"

          else
            Nothing
        , if repr.taggedUnions then
            Just "tu=1"

          else
            Nothing
        , case repr.census of
            Just _ ->
                Just "ctorc=1"

            Nothing ->
                Nothing
        ]
