module Compiler.Config exposing
    ( EcoConfig, InlineConfig, BytesFusionConfig, LogicalTypesConfig
    , NativeConfig, ParallelOpt(..), defaultNative, parallelOptFromString, parallelOptToString
    , default, devDefaults, decoder, decoderWith, hash, clamp, stringTemplatesOn
    , ProfileSetting, jvmProfile, forJvm
    , ordinaryMaybes
    , InlineName, parseInlineName
    , ReprConfig, defaultRepr
    , BorrowConfig, BorrowReify(..), CafHoistConfig, NamesConfig, UnitCache(..), unitCacheFromString, FactsUse(..), factsUseFromString, CacheLimits, defaultCacheLimits, typeDescsOn, bundleOn, TestConfig, CafMemoConfig, CseConfig, GcConfig, ListConfig, LssConfig, LssStampConfig, MonoConfig, MonoEngine(..), SpecLimits, defaultLimits, defaultLss, monoEngineFromString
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
lowers the MLIR and links the binary (`NativeConfig`), how values of custom
types are represented (`ReprConfig`), the names and output units of the MLIR and
the caches of them (`NamesConfig`), settings for testing the compiler
(`TestConfig`), and a set of switches on `EcoConfig` itself, most of them each
gating one rewrite in the MLIR code generator.

This module does no IO. Reading the file, and the `ECO_*` environment
variables that override individual settings, are in `Builder.Eco.Config`.

Two facts shape the module.

The first is that a setting either can change the MLIR the compiler emits or
it cannot. A setting that can is _artifact-affecting_, and as a rule `hash` has
a token for it, so that MLIR made under one value is not reused under another.
One that cannot, such as one that prints a report on stderr, runs a validator,
or asks for the pre-link collection, is _output-only_, and as a rule has no
token, so that turning it on keeps the cache. There are exceptions in both
directions, such as `inject` in `TestConfig`, which can change the MLIR and has
no token, and `qCensus` in `LssConfig`, which cannot and has one.

The second is that the file is a partial override of the defaults of the
build's mode, `default` or `devDefaults`. Every key is optional, a missing key
takes its value from those defaults, and unknown keys are ignored. `decoderWith`
lists the few keys read in some other way.

Each block's decoder applies a function, the record's constructor or a lambda,
to one key after another, so the order of its `D.apply` lines must follow the
order of that function's parameters. Two of the same type listed in the wrong
order swap their values and still compile.

@docs EcoConfig, InlineConfig, BytesFusionConfig, LogicalTypesConfig
@docs NativeConfig, ParallelOpt, defaultNative, parallelOptFromString, parallelOptToString
@docs default, devDefaults, decoder, decoderWith, hash, clamp, stringTemplatesOn
@docs ProfileSetting, jvmProfile, forJvm
@docs ordinaryMaybes
@docs InlineName, parseInlineName
@docs ReprConfig, defaultRepr
@docs BorrowConfig, BorrowReify, CafHoistConfig, NamesConfig, UnitCache, unitCacheFromString, FactsUse, factsUseFromString, CacheLimits, defaultCacheLimits, typeDescsOn, bundleOn, TestConfig, CafMemoConfig, CseConfig, GcConfig, ListConfig, LssConfig, LssStampConfig, MonoConfig, MonoEngine, SpecLimits, defaultLimits, defaultLss, monoEngineFromString

-}

import Compiler.Json.Decode as D


{-| The complete set of settings a build runs with.

The fields holding records group the settings of one pass or one part of the
back end, and each record type says what its settings do. Of the other fields,
most are `Bool` switches that each gate one rewrite in the MLIR code generator.
Unless said otherwise below, such a switch is on in `default` and puts a token
in `hash` when on.

`aggPromote` can build let-bound tuples and constructor values that do not
escape as aggregates (`eco.make.*` ops). `ctorInline` builds the value of a
saturated constructor call with fields in the caller, instead of calling the
constructor's function. `sretResults` can give a function that returns a tuple
it builds itself a worker that returns the tuple's fields as separate results;
`repr.sretCtors` extends it to some custom types. `sretFresh` and
`sretTailFuncs` widen which functions qualify for that, and do nothing while
`sretResults` is off. `psplitParams` can give a function whose tuple or
single-constructor parameter is used only through projections a worker that
takes the fields instead. `Compiler.GenerateMlir.Backend` decides which
functions get a worker.

`stringLengthOp`, `appendSplit`, `stringOrderIntrinsic`, `valueEq` and
`hashIntrinsic` each let a kernel call be lowered to an MLIR op instead: string
length, string or list append, string ordering comparisons, structural equality
of two boxed values, and eco/system's value hash (`eco.hash`). `valueEq` also
applies to the tests of string-literal patterns.

`valueEqTypes` names, on every `eco.value.eq`, the type both operands have, so
that a back end can compare by type: a `type` attribute with the symbol of the
type's descriptor when `typeDescsOn`, and otherwise a `type_id` attribute with
its type table id. It is off in `default`.

`arrayTemplates` lets a saturated call of a JsArray kernel that calls back into
Elm (`map`, `indexedMap`, `initialize`, `foldl`, `foldr`) be emitted as that
kernel's callback op (`eco.array.map` and so on).

`spanIntrinsics` lets kernel calls be compiled to span sequences, ops that read
and write a range of an array or string in place of the call: JsArray's
`unsafeGet`, `unsafeSet`, `length`, `singleton`, `push`, `slice` and `appendN`;
String's `slice`, `reverse`, `startsWith`, `endsWith`, `toUpper`, `toLower`,
`toInt` and `cons`; and those of elm/parser's kernels that have one. Off, each
stays a kernel call, for a back end without spans, and a string append admitted
by `appendSplit` is one `eco.string.append` op rather than a span sequence.
`String.length` is governed by `stringLengthOp` alone. The switch has a token
only when off.

`stringTemplates` decides whether calls of String's `foldl`, `foldr`, `any`,
`all`, `map` and `filter` and elm/parser's `isSubChar` can be emitted as their
callback ops (`eco.string.foldl` and so on). `Nothing`, the default, follows
`spanIntrinsics`; `stringTemplatesOn` gives the effective value. It has a token
only when that value differs from `spanIntrinsics`.

`projectionLayouts` gives every projection of a record, custom value or tuple
(`eco.project.*`) a `layout` attribute: the slot kinds, in slot order, of the
object it reads. It is off in `default`.

`stringTinySliceLimit` is the length, in UTF-16 units, up to which a compiled
`String.slice` copies its range rather than sharing it. The kernel's own limit
is a separate setting of the runtime, with the same default. It always has a
token.

`hashedSpine` lets `Hash.hashed` of an `if`, `case` or `let` store the hash in
the constructors its branches build, and can give a function whose result is
hashed a `$hashed` worker that builds its result with room for the hash. It does
nothing while `hashIntrinsic` is off, and has a token only when off.
`hashedCensus` prints a census of `Hash.hashed` call sites on stderr; it is off
in `default` and has no token.

`kernelGcLeaf` marks the declarations of kernels that cannot trigger garbage
collection with `eco.gc_leaf`, and `callPurityAttrs` marks direct calls to
kernels whose calls may be dropped with `eco.cse_safe`.

`constThunks` is a level, not a switch. At 0 no constant thunk is folded into
the places that reference it; 1 and 2 are the levels that
`Compiler.GenerateMlir.ConstThunks` defines. It has a token whenever it is
above 0. `constThunksReport` prints a census of constant thunks on stderr; it is
off in `default` and has no token.

`incremental` decides whether a native, MLIR or jar build keeps what only a later
build would use. Off, it writes no module files and no list of them, and uses
neither the MLIR fragment cache nor the solver's state file, whatever
`names.unitCache` and `names.specState` say. It still reads the module files an
earlier build left. The output is the same either way, so the setting has no
token. It is off in `default` and on in `devDefaults`; `Terminal.Make` turns it
on for `eco run`. Builds of JavaScript and HTML ignore it.

`endEarly` lets a build that keeps caches write the kept output of the last good
build and stop, when it finds that nothing has changed
(`Compiler.Pipeline.KeptOutput`). It does nothing with `incremental` off, or in a
build that checks or reports something. Off, the output is not kept either. The
output is the same either way, so the setting has no token. It is on in `default`.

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
    , incremental : Bool
    , endEarly : Bool
    }


{-| Settings for testing the compiler, all of them off in `default`.

`shuffle`, when not 0, is the seed of the order-shuffle switch
(`Compiler.Monomorphize.Shuffle`): right after monomorphization every SpecId
and every closure number is renumbered by a permutation drawn from the seed, and
code generation takes each round of pending lambdas in an order drawn from it. A
program's output must not depend on the seed.

`shuffleSolver`, with a `shuffle` seed, also makes the solver take its work
items in an order drawn from the seed, which the output must not depend on
either. Seeds 1 to 50 draw among the first eight pending items, larger seeds
among all of them, and 1001, 1002 and 1003 are fixed adversarial orders. Both
settings have a token in `hash`.

The rest are checks and probes, most of them of the solver, and none has a
token. The output must be that of a run without them, except under `inject`,
which breaks things on purpose; the fragment cache and the solver's state file
are therefore off while `inject` is set.

  - `staleCheck` logs every demand the solver makes and reports, on the
    `NAMES` line of `--stats` (`sd...`) and in `names.dump` rows, what a
    superseded or discarded translation left behind
    (`Compiler.Monomorphize.Solver.StaleCheck`).
  - `pruneDead` drops from the member table, before the settle passes, every
    member no live spec mentions.
  - `inject`, with `staleCheck`, is the check's positive control, a bitmask of
    faults: 1 logs every translation as superseded, 2 widens the lambda sets of
    every demanded spec's stored type and translates it again, 4, with
    `loopCheck`, leaves out of the logged reads the facts that a spec's
    definition does not name, 8, with the value 256 of `loopCheck`, takes every
    type named `Maybe` out of the layouts that code generation may read, 16, with
    the value 512 of `loopCheck`, takes away every signature that the slices ask
    for.
  - `freshVars` gives every boxed type variable of a demand its own fresh id.
  - `permutePicks` is a bitmask of representative picks made the other way
    round: 1 the last template to reach a `$hashed` worker, 2 the last type
    seen of a type-table class, 4 AbiCloning's instances walked in reverse
    SpecId order, 8 the spec that is kept of those that have become the same.
  - `itemTimes`, with `--stats`, times every work item of the solver's loop and
    prints a summary of the times. Signature inference is timed on its own by
    inferring every signature again.
  - `loopCheck` is a bitmask of checks of the solver's loop
    (`Compiler.Monomorphize.Solver.LoopCheck`), whose counts go to the `NAMES`
    line as `lc...`: 1 the demand edges against the reachable set, 2 every spec
    translated again alone from its key, 4 the per-spec contributions against
    the run-wide tables, 8 the read set of every spec, as rows, 16 every spec
    translated again as for 2, reading nothing of the program that its read set
    does not name, 32 the lambda sets of the specs against the flows between
    them, 64 what the steps after the loop decide with the nodes of some specs
    taken away, 128 what each spec mentions and what was decided on it, as rows
    (`Compiler.Pipeline.StageDump`), by which two builds can be compared, 256
    every read of a type's layout in code generation against the key of the
    unit it is read for (`Compiler.GenerateMlir.Layouts`): a read of a layout
    that the key does not cover stops the compiler. Its counts are on a line of
    their own, `LAYOUTS`. 512 checks every read of another specialization in code
    generation against what the slice of the unit asks for
    (`Compiler.GenerateMlir.Slices.asksOf`): each unit is generated from tables
    with nothing else in them, and a read of anything else stops the compiler. Its
    counts are on the line `READS`. A unit that comes from the fragment cache is
    not generated, so the last two need that cache off. The values 1024 and 2048
    are no check of their own and one number together, from 0 to 3: with 1, 2
    or 3 a build that files the specializations of the state file when they
    are asked for files a third of them at once all the same, the first, the
    second or the last of every three in the order of the file
    (`Compiler.Monomorphize.Solver.SpecState.forcedOf`). Such a build writes
    what a build with 0 writes, and unlike every other value of `test` it
    reads and writes the state file, the stored facts and the kept output.
    4096 answers the check for polymorphic recursion a second time with every
    specialization of the state file filed, and stops the compiler when the
    answers differ (`Compiler.Monomorphize.Solver.SpecState.checksRecursion`).
    Such a build uses the stored files in the same way. The values 8192 and 16384 are one number together, from 0 to 3: with 1, 2 or 3 the
    graph of the monomorphizer leaves out the types of a third of the specializations that the loop did not need, and the steps after it have to
    ask for them (`Compiler.Monomorphize.Solver.SpecState.hiddenThird`). Such a build writes what a build with 0 writes, too. When a run that makes
    only some parts (`Compiler.Facts.PartialRun`) asks for such a type, its round ends, which it does not in other builds if the type can be filed in time.
  - `loopSample`, when above 0, is about how many specs the checks 2, 4 and 16
    take. At 0, checks 2 and 16 take all of them and check 4 about 200.
  - `loopDump`, when not empty, is the file the rows of those checks go to. With
    check 8, a second file of that name with `.copies` added gets the bodies the
    inliner copied. With check 128, those with `.items`, `.seen` and `.results`
    added get its rows.
  - `stubCheck` compares every fact in the stub of each of the project's modules
    (`Compiler.IR.Typed.Stub`) with what the module's bodies give, and stops the
    compiler at the first module where they differ. It compares with the bodies as
    the file has them, before the passes that run ahead of the monomorphizer. For a
    module compiled in the same build it also compares with the artifact that the
    file was made from. The number of modules is on the line `STUBS`, which goes to stderr.
    Such a build decodes every body, and compares with them what the definitions file of the build before says of each module.
  - `closureRoom` is how many numbers a round of the partial run leaves free for
    the closures of rows that are read while its steps run
    (`Compiler.Facts.PartialRun.firstLambda`). No build reads as many as the
    default. A round that would read more ends, and the next one has the rows from
    its start, so every value from 0 on gives the same output. Like the values 1024 and
    2048 of `loopCheck` it leaves the state file, the stored facts and the kept output on.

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
    , stubCheck : Bool
    , closureRoom : Int
    }


{-| The settings that change how values of custom types are represented. Each
switch but `validate` puts a token in `hash` when on.

`eraseWrappers` represents a value of a type with one constructor of one field
as its field, where `Compiler.MonoOpt.EraseWrappers` allows it. `eraseUnboxed`
extends it to a wrapper of an Int, Float or Char, per instantiation, where
every view of the value agrees; it does nothing while `eraseWrappers` is off.

`nullableMaybe` represents `Just x` as `x` where `x` can never be the word that
stands for `Nothing` (`Compiler.MonoOpt.NullableMaybe`). `nullableUser` extends
it to user types of the same shape, and does nothing while `nullableMaybe` is
off.

`knownCtorCase` folds a `case` on a value that a known constructor built earlier
in the same function (`Compiler.MonoOpt.KnownCtorCase`), after inlining.

`sretCtors` extends `sretResults` to results of a type with one constructor of
two or three fields.

`taggedUnions` represents a one-field constructor of a type with several
constructors as its field's word, tagged with the constructor's index, where
`Compiler.MonoOpt.TaggedUnions` allows it.

`validate` checks the graph once `eraseWrappers` and `nullableMaybe` have had
their turn, and fails the compile on a violation they introduced;
`mono.validate` runs the same checks. They run before inlining, so they do not
cover `knownCtorCase` or `sretCtors`. `validate` changes no output and has no
token.

`census`, when set, tags constructors the emitted code builds with their census
class and writes the class table to the path it holds
(`Compiler.GenerateMlir.CtorCensus`). The tags are part of the output, so it has
a token.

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


{-| The settings of the names the MLIR code generator emits, of the form it
emits the program in, and of the caches and dumps built on stable names.

`stable` makes the names that the front end mints for functions it emits depend
only on each function's own key and its owner (`Compiler.IR.Mono.StableNames`),
so that an edit to one function does not rename unrelated ones. Off, those names
hold numbers counted over the whole run. It is on in `default`, with a token
only when off.

`typeDescs` replaces the program's one `eco.type_table` by one `eco.type_desc`
per type, named after the type's stable key, and names a type by that symbol
wherever code refers to one, so that adding a type to a program changes no other
text. It has no effect with `stable` off (see `typeDescsOn`). It is on in
`default`, with a token when in effect.

`bundle` makes the bytecode output a _bundle_: a file of MLIR bytecode
fragments, one for each _output unit_, a group of top-level ops emitted together
(`Compiler.GenerateMlir.Units`), instead of one module. The native back end
merges the fragments into one module. It takes effect only with type descriptors
(see `bundleOn`), since a type table cannot be divided among units. It is on in
`default`, with a token when in effect.

`unitCache` is what a build does with the cache of those fragments, and
`specState` what it does with the state file of the solver's work loop, which
holds the specializations of the last build
(`Compiler.Monomorphize.Solver.SpecState`). With `CacheOn` the loop takes from
the file every specialization whose record still holds; with `CacheVerify` it
translates everything and fails when a record that holds is not what it made.
Both are `CacheOn` in `default`, and `--no-cache` turns both off. Each is also
left off in a build where a stored entry could not be trusted or a report needs
the work done, as `Compiler.GenerateMlir.Backend` and `SpecState` decide.
Neither has a token.

`facts` is what a build does with the facts about its specializations and lambdas
that a later build would need to skip the passes after monomorphization
(`Compiler.Facts`), as `FactsUse` says. It is `FactsOff` in `default` and has no token. `FactsSkip` is the value that
leaves work out, and it is not the default yet: a build with it is still slower after most edits than one that keeps no
facts (plans/per-module-work-skipping.md, stage 6). It needs both caches,
so it does nothing unless `incremental` is on, and `Compiler.Facts.Mode` lists the settings it is left off with.

`factsMost` is how much of the program a build may look at when it runs those passes on the parts
that an edit concerns, in percent of the specializations of the last build. Past it the build
does everything, as one without facts does (`Compiler.Facts.Predict.TooMany`). It is 50 in `default`, and
0 or less means no limit. It has no token: it says how the output is made and never what it is, and the facts that are
kept are the same either way.

`bodiesOnDemand` says whether a build that has the definitions file of the last one leaves the function bodies of a module
in its typed file until a step asks for them (`Compiler.Pipeline.Bodies`). With `Nothing`, as in `default`, it does so when the
build makes only parts of the program (`facts` is `FactsPartial` or `FactsSkip`, and nothing of `Compiler.Facts.Mode` speaks against it).
`Just True` is for every build in which it is possible (`Bodies.possibleFor`), and `Just False` for none.
It has no token, since the output is the same either way.

`monoKeys` computes stable keys for the definitions the monomorphizer reads, for
specializations and for lambda-set members
(`Compiler.Monomorphize.Solver.MonoKeys`), without changing what is emitted. It
needs `stable`: monomorphization fails with it on and `stable` off. It is off in
`default`, with a token when on. `monoKeysDump`, when not empty, is a file the
keys are written to. `monoKeysParts` is a bitmask of the parts that run: 1 the
definition hashes, 2 the member keys, 4 a record hash for each work item; the
default, 7, runs all three.

The remaining settings each name a file to write a report to, or are empty for
none, and have no token. `dump` gets one line per name the front end mints for
an emitted entity (`Compiler.GenerateMlir.NamesDump`). `unitsDump` gets one line
per home module with its number of units, then one per top-level op with its
unit. `slicesDump` gets, for each output unit and specialization, the hashes the
fragment cache keys on (`Compiler.GenerateMlir.Slices`); it is written only when
the output is a bundle.

`cacheLimits` says what a build removes from the directory both are kept in
(`CacheLimits`). It has no token in `hash`: what is gone is made again.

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
    , facts : FactsUse
    , factsMost : Int
    , bodiesOnDemand : Maybe Bool
    , cacheLimits : CacheLimits
    }


{-| How much a build leaves in the directory of the MLIR fragment cache
(`Compiler.GenerateMlir.StoreSweep`): `maxKB` is the most it may hold in
kilobytes, and with 0 nothing is ever removed; a file that no manifest names is
kept for `graceMinutes` after it was written or a build last set its time, which can be
long before its last use, because a build leaves the time of what its manifest names
alone. Set by the file,
`{ "names": { "cacheMaxKB": 262144, "cacheGraceMinutes": 60 } }`.
-}
type alias CacheLimits =
    { maxKB : Int
    , graceMinutes : Int
    }


{-| Half a gigabyte, about ten times what one build of the compiler keeps, and a
day.
-}
defaultCacheLimits : CacheLimits
defaultCacheLimits =
    { maxKB = 512 * 1024, graceMinutes = 24 * 60 }


{-| What a build does with a cache of its own earlier work: the MLIR fragment
cache (`names.unitCache`) or the solver's state file (`names.specState`).

With `CacheOff` it neither reads nor writes the cache.

With `CacheOn` it takes from the cache what is there and still valid, and makes
and writes the rest.

With `CacheVerify` it makes everything, and fails when the cache holds something
else under the same key. It also reads back what it writes.

-}
type UnitCache
    = CacheOff
    | CacheOn
    | CacheVerify


{-| Returns the `UnitCache` that `s` names, `"off"`, `"on"` or `"verify"`, or
`Nothing` for any other string, including one that differs in case.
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


{-| What a build does with the facts about its specializations (`names.facts`, `Compiler.Facts`).

With `FactsOn` it writes them for the next build. With `FactsPredict` it also works out from those of the last build which parts of the
program an edit changes, makes everything all the same, and fails when a part changed that was not predicted. With `FactsVerify` it
does all that, and makes its output a second time from the facts it wrote.

With `FactsPartial` it first makes the parts that an edit concerns the way a build would that leaves the others out: from their own
nodes and the facts of the last build (`Compiler.Facts.PartialRun`). Then it makes everything, as with `FactsPredict`, and fails when a part
that was made both ways did not come out the same. These three are for tests.

With `FactsSkip` it makes those parts in the same way and nothing else: the output is put together from them and from what the fragment cache has of the
other parts, and the facts of the other parts stay as they are. When that cannot be done it makes everything and writes all facts, as with `FactsOn`.

-}
type FactsUse
    = FactsOff
    | FactsOn
    | FactsPredict
    | FactsVerify
    | FactsPartial
    | FactsSkip


{-| Returns the `FactsUse` that `s` names, `"off"`, `"on"`, `"predict"`, `"verify"`, `"partial"` or `"skip"`, or `Nothing` for any other string.
-}
factsUseFromString : String -> Maybe FactsUse
factsUseFromString s =
    case s of
        "off" ->
            Just FactsOff

        "on" ->
            Just FactsOn

        "predict" ->
            Just FactsPredict

        "verify" ->
            Just FactsVerify

        "partial" ->
            Just FactsPartial

        "skip" ->
            Just FactsSkip

        _ ->
            Nothing


{-| Tells whether code generation emits type descriptors: `typeDescs` with
`stable` on. With `stable` off the program gets the type table whatever
`typeDescs` says.
-}
typeDescsOn : NamesConfig -> Bool
typeDescsOn names =
    names.typeDescs && names.stable


{-| Tells whether the bytecode output is a bundle of per-unit fragments:
`bundle` with type descriptors in effect.
-}
bundleOn : NamesConfig -> Bool
bundleOn names =
    names.bundle && typeDescsOn names


{-| The settings of the major garbage collection the compiler asks for just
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
and `maxPerDef` caps the groups of repeats merged in one body. `report`
prints a census on stderr.

`enabled` is off by default. When it is on, `hash` gets `cse=1`, and a token
for `minCost` if it differs from `default`. `report` has no token.
With `enabled` on, a build keeps no facts for the next one (`Compiler.Facts.Mode`).

`hashMerge`, on by default, runs the pass in its hash-only mode when `enabled`
is off: it merges the repeated hashes (`FNV.hash`) of one local variable within
a function, and nothing else. That mode ignores `minCost` but not `maxPerDef`.
When `hashMerge` is on, `hash` gets `hcse=1`. With `enabled` on, hashes are
merged as part of the general pass whatever `hashMerge` says.

`maxPerDef` has a token in `hash` if it differs from `default` and either of the
two is on, since the pass reads it in both modes.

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
template ops, lets calls of the kernels behind `List.map2` to `map5` and
`sortWith` be compiled to such ops, and adds the functions `ListTemplate` names
to the inliner's blacklist (see `InlineConfig`). `consIntrinsic` lets a
saturated `x :: xs` be lowered to an `eco.construct.list` op instead of a kernel
call, where the head's types allow it. `report` prints a census of recognized
list combinators and of the List templates on stderr.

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

A build with `report` or `validate` keeps no facts for the next one (`Compiler.Facts.Mode`).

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

`EngineSolver` is the solver-based engine of
`Compiler.Monomorphize.Solver.Monomorphize`, and the one `default` selects. It
is the only engine that reads `LssConfig`.

`EngineDiff` runs both, the solver with LSS off and both with `defaultLimits`,
and fails unless `Compiler.Monomorphize.Diff` finds that their outputs match. On
a match it returns the substitution engine's output.

-}
type MonoEngine
    = EngineSubst
    | EngineSolver
    | EngineDiff


{-| The settings of monomorphization: which engine runs, the LSS settings the
solver engine reads, and the watchdog limits.

`diffDump` adds both graphs, written out in full, to the error `EngineDiff`
gives on a mismatch. `validate` runs validators on the program before and after
monomorphization and fails the compile on a violation. Neither has a token in
`hash`.

`stagingReport` prints a census of generic calls, those whose callee's stages
are not known, and tags each such call in the MLIR with the reason. The tags
are part of the output, so it has a token when on.

-}
type alias MonoConfig =
    { engine : MonoEngine
    , diffDump : Bool
    , validate : Bool
    , stagingReport : Bool
    , lss : LssConfig
    , limits : SpecLimits
    }


{-| The watchdog limits of monomorphization. A specialization found to be over
one makes monomorphization fail with an error naming the global. Those that the
program starts from are not checked.

`specTypeNodes` bounds the size of one specialization's type, in type nodes.
`specBreadth` bounds the number of specializations counted for one global. The
solver engine does not count every one that it creates. A limit of zero or less
is no limit. No limit has a token in `hash`.

-}
type alias SpecLimits =
    { specTypeNodes : Int
    , specBreadth : Int
    }


{-| The watchdog limits of `default`.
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
set: a larger one widens to "unknown". The default is 1: code can call a function
directly only when it is the one member of its set, while the names in a larger
set would make the names of the specializations it reaches depend on who else is
in it. `maxSpecsPerGlobal` is a budget for the specializations of one global;
past it, a new demand is keyed by its type with its sets widened. For both, zero
or less means no limit, which is the default of the second.
These three are artifact-affecting: `enabled` has the token `lss=1` when on, and
each limit a token when it differs from `defaultLss`.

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


{-| The LSS settings of `default`: LSS on, sets of one function only, no limit on
specializations per global, instance qualification capped at 8, and every census
off.
-}
defaultLss : LssConfig
defaultLss =
    { enabled = True
    , maxSetSize = 1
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
unchanged. `etaKernels` widens `Compiler.PreMono.TypedKernelValues` to
under-applied calls of the kernels of elm/core's pure value modules (`Basics`,
`Bitwise`, `Char`, `String` and `Utils`), and to those kernels used as values
where no alias names them. It is off by default.

The rest belong to `MonoInlineSimplify`:

  - The names in `whitelist` are added to its built-in whitelist, and the names
    in `blacklist` are removed from the result and are not candidates for
    inlining. `loopify` does not read `blacklist`, so it can still copy a
    function named there into a caller. A whitelisted function is exempt from
    the cost budget; being listed is not needed for a function within the
    budget to be a candidate. A recursive specialization is never a candidate,
    listed or not. A name is `package:Module.name`, such as
    `elm/core:List.map`, or a bare `Module.name` for a definition of the
    program being compiled (its own package: `author/project` for an
    application); see `parseInlineName`.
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
    take the parameter's full flat arity, and the function's body may only
    call the parameter, once, and pass it on in tail calls.
  - `arityRaise` merges the stages of a curried specialization whose first
    stage does little work, which can move a crash or a `Debug.log` in that
    stage to the point of application. `raiseAppliedShareMin` is a percentage:
    a specialization is raised only if at least that share of its saturated
    call results are applied, and at zero or less every candidate is raised.
    With it on, a build keeps no facts for the next one (`Compiler.Facts.Mode`).
  - `maxPerFunction` caps the inlines into one function.
  - `kernelFactsDce` lets dead-binding removal drop a kernel call that the
    kernel facts mark droppable.
  - With `kernelCostClasses` on, a kernel call costs `kernelCostInline` when it
    lowers to an inline op that never falls back to calling the kernel, and
    otherwise the cost of its kernel's class:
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


{-| The switches for bytes fusion, in which the MLIR code generator compiles the
encoder or decoder passed to an `elm/bytes` call into fused code.

`enabled` gates encoder fusion only, and always has a token in `hash`.

`decode` gates decoder fusion, whose code uses spans. Off, a decode call stays a
kernel call, for a back end without them. It is on in `default`, with a token
only when off.

-}
type alias BytesFusionConfig =
    { enabled : Bool
    , decode : Bool
    }


{-| The settings of CAF memoization and of the passes around it. A _CAF_ is a
top-level value that takes no arguments.

With `enabled`, on by default, a CAF that qualifies caches its value in a
global slot, so that later references reuse it; which CAFs qualify is decided
by `Compiler.GenerateMlir.Functions`. `scalars`, on by default, extends it to
some CAFs of type `Int`, `Float` or `Char` whose body makes a call; it has
no effect without `enabled`. `dedupe` merges structurally identical nullary
specializations into one. `hoist` holds the settings of CAF hoisting. `census`
prints a census of CAF opportunities on stderr.

With `dedupe` on, a build keeps no facts for the next one (`Compiler.Facts.Mode`).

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

`minNodes` is the size, in nodes, below which an expression is not hoisted.
`maxHoists` bounds the specializations that hoisting creates when `enabled` is on;
a program that needs more fails to compile, with a message that says to raise it.

`enabled` is off by default. When it is off, `constData` hoists only closed
constant data that contains a non-empty list, a tuple or a record. That moves no
computation. `constData` is on in `default` and off in `devDefaults`.

With `enabled` on, a build keeps no facts for the next one (`Compiler.Facts.Mode`).

`hash` gets one token when `enabled` is on, with a second when `constData` is off then,
and another when only `constData` is on;
either way, it also gets a token for each of the two limits that differs from
`default`.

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
machine code and links the binary (`EcoNativeOptions` in
`runtime/src/codegen/EcoNativeDriver.h`). They change no MLIR, and none has a
token in `hash`.

`optLevel` is the LLVM optimization level, 0 to 3, for both the IR pipeline
and the code generator; `clamp` keeps it in range. At 0 the IR optimization
pipeline does not run.

`splitCodegen` is the number of partitions the program is split into and
lowered in parallel: 0 lets the back end choose from the number of cores and of
functions, 1 splits nothing, and any other count asks for that many. A program
with few functions is not split, whatever the count. `clamp` makes a negative
count 0.

`parallelOpt` is how a split program is optimized; see `ParallelOpt`.

-}
type alias NativeConfig =
    { optLevel : Int
    , splitCodegen : Int
    , parallelOpt : ParallelOpt
    }


{-| How the native backend optimizes a program split into partitions
(`eco::ParallelOpt`). In the file and the environment the three are `"none"`,
`"dev"` and `"cgu"`.

`ParallelNone` optimizes the whole program on one thread and splits only the
emission of machine code.

`ParallelDev` gives each partition a per-function simplification pipeline,
without the cost-based inliner, for a fast build and slower code.

`ParallelCgu`, the default, gives each partition the full pipeline, inlining
included.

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


{-| The settings optimized mode starts from. Dev mode starts from
`devDefaults`.

Of the switches on `EcoConfig` itself, `valueEqTypes`, `projectionLayouts` and
the censuses `hashedCensus` and `constThunksReport` are off. Among the passes
that are off are the pre-monomorphization inliner, arity raising, CAF
deduplication and borrow inference. CSE and CAF hoisting run only in their
reduced modes, `cse.hashMerge` and `cafMemo.hoist.constData`.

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
    , names = { stable = True, typeDescs = True, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = CacheOn, specState = CacheOn, facts = FactsOff, factsMost = 50, bodiesOnDemand = Nothing, cacheLimits = defaultCacheLimits }
    , test = { shuffle = 0, shuffleSolver = False, staleCheck = False, pruneDead = False, inject = 0, freshVars = False, permutePicks = 0, itemTimes = False, loopCheck = 0, loopSample = 0, loopDump = "", stubCheck = False, closureRoom = 1048576 }
    , incremental = False
    , endEarly = True
    }


{-| The settings dev mode starts from: `eco make` building native code or MLIR
without `--optimize`. Dev mode picks, for each setting it changes, the value
that compiles fastest while keeping the program's behaviour; optimized mode
starts from `default`. The file, the environment and the command line then
override either mode's defaults setting by setting (`decoderWith`).

It is `default` with these settings changed:

  - `native.optLevel` is 0: LLVM runs no IR optimization pipeline and generates
    code at its fastest level.
  - `mono.lss.enabled`, `inline.etaExpand`, `bytesFusion.enabled`,
    `cafMemo.hoist.constData`, `aggPromote`, `ctorInline`, `sretResults`,
    `psplitParams` and `sretFresh` are off: front-end passes that only make the
    program run faster. `inline.postMono` stays on.
  - `incremental` is on: a dev build is one of many, each after a small edit.

All of these but `native.optLevel` and `incremental` change `hash`, so the two modes have
different cache keys.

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
        , incremental = True
    }


{-| Tells whether String's and elm/parser's callback calls can be emitted as
their template ops: `stringTemplates` when the configuration sets it, and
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


{-| The JVM profile: the settings a `.jar` build forces, after the file, the
environment and the command line, and before `hash`. Every other setting stays
as those sources left it.

The settings it turns off are optimizations whose output the JVM back end is not
given, such as tagged words, results returned separately, and span sequences.
The settings it turns on are ones that back end is always given: the hash ops,
the callback ops of JsArray, String, List and elm/parser, encoder fusion, and
the types and layouts that `valueEqTypes` and `projectionLayouts` write into the
MLIR.

`test/jvm/eco-jvm-profile.json`, which the JVM test corpus is compiled with,
must set exactly these keys to these values.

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


{-| Returns `cfg` with every `jvmProfile` setting forced to its value.
-}
forJvm : EcoConfig -> EcoConfig
forJvm cfg =
    List.foldl (\s c -> s.set s.value c) cfg jvmProfile


{-| Returns why a program compiled with `cfg` holds every `Maybe` in the ordinary form, as the end of a
sentence, and `Nothing` if it does not.

The native kernels build and read some `Maybe` types in the nullable form only
(runtime/src/allocator/KernelMaybe.hpp), so such a program cannot run natively. Code generation puts
the text on `@main`, and the native back end refuses the program with it. The JVM's kernels use the
ordinary form, and `jvmProfile` turns the others off.

Only the solver engine keeps every type, which the choice of a form needs.

-}
ordinaryMaybes : EcoConfig -> Maybe String
ordinaryMaybes cfg =
    if cfg.mono.engine /= EngineSolver then
        Just "it was compiled with another monomorphization engine than `solver` (setting mono.engine, or ECO_MONO_ENGINE)"

    else if not cfg.repr.nullableMaybe then
        Just "it was compiled with the setting repr.nullableMaybe off, as for the JVM"

    else
        Nothing


{-| Returns `l` with `chunks` set to `b`.
-}
setChunks : Bool -> ListConfig -> ListConfig
setChunks b l =
    { l | chunks = b }


{-| Returns `f` with `enabled` set to `b`.
-}
setFusionEnabled : Bool -> BytesFusionConfig -> BytesFusionConfig
setFusionEnabled b f =
    { f | enabled = b }


{-| Returns `f` with `decode` set to `b`.
-}
setFusionDecode : Bool -> BytesFusionConfig -> BytesFusionConfig
setFusionDecode b f =
    { f | decode = b }


{-| The `repr` settings of `default`: every representation pass on, and the
census and the validation off.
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


{-| Produces a decoder for an `eco-config.json` document, which must be a JSON
object, that fills every key the document omits from `base`.

Every key is optional, in the document and in each object within it, and a
missing key takes its value from `base`. Unknown keys are ignored. The
exceptions are these:

  - An `engine`, `borrow.reify`, `native.parallelOpt`, `names.unitCache` or
    `names.specState` string that is not recognized gives `base`'s value.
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
        |> D.apply (D.optionalField "incremental" D.bool base.incremental)
        |> D.apply (D.optionalField "endEarly" D.bool base.endEarly)


{-| Produces a decoder for the `test` object, each key falling back to `base`.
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
        |> D.apply (D.optionalField "stubCheck" D.bool base.stubCheck)
        |> D.apply (D.optionalField "closureRoom" D.int base.closureRoom)


{-| Produces a decoder for the `names` object, each key falling back to `base`.
A `unitCache` or `specState` string that `unitCacheFromString` does not
recognize gives `base`'s value, and so does a `facts` string that `factsUseFromString` does not. The build that reads
the file fails for such a string before it uses the result (`Builder.Eco.Config.loadBase`).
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
        |> D.apply (D.map (Maybe.withDefault base.facts) (D.optionalField "facts" (D.map factsUseFromString D.string) Nothing))
        |> D.apply (D.optionalField "factsMost" D.int base.factsMost)
        |> D.apply (D.optionalField "bodiesOnDemand" (D.map Just D.bool) base.bodiesOnDemand)
        |> D.apply
            (D.pure CacheLimits
                |> D.apply (D.optionalField "cacheMaxKB" D.int base.cacheLimits.maxKB)
                |> D.apply (D.optionalField "cacheGraceMinutes" D.int base.cacheLimits.graceMinutes)
            )


{-| Produces a decoder for the `native` object, each key falling back to
`base`. A `parallelOpt` string that `parallelOptFromString` does not recognize
gives `base`'s value. It does not check the ranges of the numbers; `clamp`
does.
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


{-| Produces a decoder for the `repr` object, each key falling back to `base`.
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


{-| Produces a decoder for the `gc` object, each key falling back to `base`.
-}
gcDecoder : GcConfig -> D.Decoder x GcConfig
gcDecoder base =
    D.pure GcConfig
        |> D.apply (D.optionalField "preLink" D.bool base.preLink)
        |> D.apply (D.optionalField "report" D.bool base.report)


{-| Produces a decoder for the `list` object, each key falling back to `base`.
-}
listDecoder : ListConfig -> D.Decoder x ListConfig
listDecoder base =
    D.pure ListConfig
        |> D.apply (D.optionalField "chunks" D.bool base.chunks)
        |> D.apply (D.optionalField "consIntrinsic" D.bool base.consIntrinsic)
        |> D.apply (D.optionalField "report" D.bool base.report)


{-| Produces a decoder for the `cse` object, each key falling back to `base`.
-}
cseDecoder : CseConfig -> D.Decoder x CseConfig
cseDecoder base =
    D.pure CseConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "report" D.bool base.report)
        |> D.apply (D.optionalField "minCost" D.int base.minCost)
        |> D.apply (D.optionalField "maxPerDef" D.int base.maxPerDef)
        |> D.apply (D.optionalField "hashMerge" D.bool base.hashMerge)


{-| Produces a decoder for the `inline` object, which has a key for every field
of `InlineConfig`, each falling back to `base`.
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


{-| Produces a decoder for the `bytesFusion` object, falling back to `base`.
-}
bytesFusionDecoder : BytesFusionConfig -> D.Decoder x BytesFusionConfig
bytesFusionDecoder base =
    D.pure BytesFusionConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "decode" D.bool base.decode)


{-| Produces a decoder for the `cafMemo` object, each key falling back to
`base`. The hoisting settings are in a nested `hoist` object.
-}
cafMemoDecoder : CafMemoConfig -> D.Decoder x CafMemoConfig
cafMemoDecoder base =
    D.pure CafMemoConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "scalars" D.bool base.scalars)
        |> D.apply (D.optionalField "census" D.bool base.census)
        |> D.apply (D.optionalField "dedupe" D.bool base.dedupe)
        |> D.apply (D.optionalField "hoist" (cafHoistDecoder base.hoist) base.hoist)


{-| Produces a decoder for the `cafMemo.hoist` object, each key falling back to
`base`.
-}
cafHoistDecoder : CafHoistConfig -> D.Decoder x CafHoistConfig
cafHoistDecoder base =
    D.pure CafHoistConfig
        |> D.apply (D.optionalField "enabled" D.bool base.enabled)
        |> D.apply (D.optionalField "constData" D.bool base.constData)
        |> D.apply (D.optionalField "minNodes" D.int base.minNodes)
        |> D.apply (D.optionalField "maxHoists" D.int base.maxHoists)


{-| Produces a decoder for the `logicalTypes` object, falling back to `base`.
It does not check the range of `customMaxFields`; `clamp` does.
-}
logicalTypesDecoder : LogicalTypesConfig -> D.Decoder x LogicalTypesConfig
logicalTypesDecoder base =
    D.pure LogicalTypesConfig
        |> D.apply (D.optionalField "customMaxFields" D.int base.customMaxFields)


{-| Produces a decoder for the `borrow` object, each key falling back to `base`.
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


{-| Produces a decoder for the `mono` object, which has the keys `engine`,
`diffDump`, `validate`, `stagingReport`, `lss` and `limits`.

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


{-| Produces a decoder for the `mono.limits` object, each key falling back to
`base`.
-}
specLimitsDecoder : SpecLimits -> D.Decoder x SpecLimits
specLimitsDecoder base =
    D.pure SpecLimits
        |> D.apply (D.optionalField "specTypeNodes" D.int base.specTypeNodes)
        |> D.apply (D.optionalField "specBreadth" D.int base.specBreadth)


{-| Produces a decoder for the `mono.lss` object, each key falling back to
`base`. The `stamp` settings are read from this same object, by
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


{-| Produces a decoder for the instance-qualification settings, read from the
`mono.lss` object itself rather than from a nested one:
`instanceQualMaxInstances` gives `maxInstances` and `census` gives `census`,
each falling back to `base`.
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


{-| Returns the cache key for `cfg`: a version token, then tokens for settings
of `cfg`, joined by `|`. The version token must be raised when the compiler's
output changes with the settings unchanged.

The key depends on nothing else, so a file that spells out the defaults of the
build's mode gets the same key as no file at all. No token comes from any
`report` setting, `cafMemo.census`, `constThunksReport`, `hashedCensus`,
`mono.diffDump`, `mono.validate`, `mono.limits`, `repr.validate`, `gc`, any
`borrow` setting, any `native` setting, `monoKeysParts`, the dump files and the
two caches, the `facts`, the `factsMost` and the `bodiesOnDemand` of `names`, `incremental`, `endEarly`, or any `test` setting but the two
shuffles.

Many switches have a token only when on, some only when off, and many limits
only when they differ from `default`. Among the engines, `EngineSolver` and
`EngineDiff` have a token and `EngineSubst` has none. The LSS tokens appear
whatever the engine, though `EngineSolver` is the only engine that reads
`LssConfig`.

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
                        :: ((if cfg.cafMemo.hoist.enabled && not cfg.cafMemo.hoist.constData then
                                [ "cafhC=0" ]

                             else
                                []
                            )
                                ++ (if cfg.cafMemo.hoist.minNodes /= default.cafMemo.hoist.minNodes then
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

                else
                    []
               )
            -- The hash-only mode obeys this limit too (`Compiler.Pipeline.Steps.cse`).
            ++ (if (cfg.cse.enabled || cfg.cse.hashMerge) && cfg.cse.maxPerDef /= default.cse.maxPerDef then
                    [ "cseMax=" ++ String.fromInt cfg.cse.maxPerDef ]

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

                    -- These three censuses change no generated code; their tokens
                    -- keep a census build in cache entries of its own.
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
