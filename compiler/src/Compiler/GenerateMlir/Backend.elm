module Compiler.GenerateMlir.Backend exposing
    ( streamMlirToWriter, streamMlirBytecode
    , buildContext, generateNodeOps, Trailer, TypeCensus, generateTrailer
    , constThunkReport, ctorCensusText, hashedCensusReport
    )

{-| The entry point of MLIR generation: it turns a whole monomorphized program
into one MLIR module, as text or as bytecode.

Most of the work of generating code for one function is done elsewhere, in
`Compiler.GenerateMlir.Functions` and `Compiler.GenerateMlir.Expr`. What
belongs here is what no single function can decide: tables about the whole
program that every function's code must agree on. They are computed once,
before any code is generated, and put into the code generator context
(`Compiler.GenerateMlir.Context`). Result and parameter promotion and the
constant-constructor tables are decided in this module, and promotion takes up
most of the file.

_Result promotion_ (sret) gives a function that returns a 2- or 3-tuple a
`$sret` worker that returns the tuple's fields as separate results, so a caller
that only takes the tuple apart never allocates it. _Parameter promotion_
(psplit) gives a function a `$psplit` worker that takes a tuple or
single-constructor parameter as its separate fields. Parameter promotion, and
result promotion when `sretFresh` is on, are fixpoints over the whole program,
computed to the end with no pass limit (plans/incremental-front-end-03-order-free-output.md
B5), because whether one function qualifies can depend on whether the functions
it calls or is called by qualify. Each is unique, so neither depends on the
order the specs are visited in. The table the passes settle on must be
self-consistent: code generation reads the same table, and a call emitted as
a multi-result call to a function that has no worker is a miscompile. A
function is never given both.

The other tables say which nullary constructors are emitted as constants
instead of calls: null-cons constructors (a nullary constructor whose value is
an `eco.constant.null_cons` carrying its tag) and `Maybe`'s `Nothing`, whose
value is a fixed constant word. `Compiler.IR.Runtime.CtorTag` owns which
constructors are which.

The streaming writers emit the module in the canonical unit order of
`Compiler.GenerateMlir.Units` (plans/incremental-front-end-04-mlir-fragment-cache.md
C1): unit by unit, each unit's specs' functions together with the lambdas they
queued, sorted by symbol; then the shared unit, the kernel declarations
collected along the way and the type information; and last the link unit, the
main entry. The type information is built from the context as it stands after
the lambdas, before the main entry and kernel declarations are generated.
Between nodes, and between units, the function-local fields of the context are
cleared. So the order of the output depends only on the program, not on the
order its specs were discovered in.

The two entry points generate the same ops (`streamUnits`).
`streamMlirToWriter` writes the module's text a unit at a time, and
`streamMlirBytecode` encodes it a unit at a time, so that the nodes already
emitted can be garbage-collected while the rest are generated. Each step is
timed for `--stats` (C0). The tests build a module in memory from
`buildContext`, `generateNodeOps` and `generateTrailer`, in SpecId order.

@docs streamMlirToWriter, streamMlirBytecode
@docs buildContext, generateNodeOps, Trailer, generateTrailer
@docs constThunkReport, ctorCensusText, hashedCensusReport

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.Elm.ModuleName as ModuleName
import Bytes
import Compiler.GenerateMlir.Bundle as Bundle
import Compiler.GenerateMlir.ConstThunks as ConstThunks
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.Functions as Functions
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.Lambdas as Lambdas
import Compiler.GenerateMlir.NamesDump as NamesDump
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.Store as Store
import Compiler.GenerateMlir.TypeTable as TypeTable
import Compiler.GenerateMlir.Types as Types
import Compiler.GenerateMlir.UnitRecord as UnitRecord exposing (UnitRecord)
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.MonoOpt.InlineSimplify as MonoInlineSimplify
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Data.NonEmptyList as NE
import Dict
import Eco.Hash
import Hash
import Kv exposing (Kv)
import Mlir.Bytecode.StreamEncode as StreamEncode
import Mlir.Loc as Loc
import Mlir.Mlir exposing (MlirOp, MlirType)
import Mlir.Pretty as Pretty
import Set
import System.Crash exposing (crash)
import System.IO as IO
import Task exposing (Task)
import Time
import Utils.Main as Utils



-- ====== GENERATE WHOLE PROGRAM ======


{-| Builds the code generator context every entry point starts from: the
functions' signatures, the bodies available for inlining, the configuration,
and the whole-program tables (constructors by SpecId, null-cons constructors,
constant constructors, constant thunks, result and parameter promotion, and
`List.map` templates).
-}
buildContext : Config.EcoConfig -> Mono.MonoGraph -> Ctx.Context
buildContext ecoConfig monoGraph0 =
    let
        (Mono.MonoGraph { nodes, main, registry, ctorShapes }) =
            monoGraph0

        signatures =
            Ctx.buildSignatures nodes

        ctors =
            buildCtorTables monoGraph0

        sretPromoted =
            buildSretPromoted ecoConfig ctorShapes ctors.ctorBySpec nodes

        psplitPromoted =
            buildPsplitPromoted ecoConfig ctorShapes ctors.ctorBySpec sretPromoted nodes
    in
    assembleContext ecoConfig
        monoGraph0
        { registry = checkedRegistry ecoConfig monoGraph0
        , signatures = signatures
        , ctors = ctors
        , sretPromoted = sretPromoted
        , psplitPromoted = psplitPromoted
        , thunks = ConstThunks.build ecoConfig.constThunks registry signatures nodes main ctors.nullConsBySpec ctors.constCtorBySpec
        , hashedPromoted = (hashedPromotion ecoConfig nodes ctors.ctorBySpec sretPromoted psplitPromoted).promoted
        , inlineBodies = MonoInlineSimplify.buildBodyLookup monoGraph0
        , lambdaNaming = lambdaNamingOf ecoConfig monoGraph0
        , listTemplates = ListTemplate.derive ecoConfig monoGraph0
        , ctorCensus = ctorCensusTable ecoConfig monoGraph0
        }


{-| The whole-program tables of code generation, each built once
(`buildContext`, `buildContextTimed`).
-}
type alias Tables =
    { registry : Mono.SpecializationRegistry
    , signatures : Array (Maybe Ctx.FuncSignature)
    , ctors : CtorTables
    , sretPromoted : Kv Int Ctx.SretInfo
    , psplitPromoted : Dict.Dict Int Ctx.PsplitInfo
    , thunks : Kv Int Mono.MonoExpr
    , hashedPromoted : Kv Int HashedSpine.Template
    , inlineBodies : Dict.Dict Int ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
    , lambdaNaming : StableNames.LambdaNaming
    , listTemplates : ListTemplate.Templates
    , ctorCensus : CtorCensus.Table
    }


{-| The constructor tables by SpecId: constructor shapes, null-cons tags,
constant constructors and null words.
-}
type alias CtorTables =
    { ctorBySpec : Kv Int Mono.CtorShape
    , nullConsBySpec : Kv Int Int
    , constCtorBySpec : Kv Int String
    , nullWordBySpec : Kv Int Mono.NullWord
    }


buildCtorTables : Mono.MonoGraph -> CtorTables
buildCtorTables (Mono.MonoGraph { nodes, repr }) =
    { ctorBySpec = buildCtorBySpec nodes
    , nullConsBySpec = buildNullConsBySpec nodes
    , constCtorBySpec = buildConstCtorBySpec nodes
    , nullWordBySpec = buildNullWordBySpec repr.nullable nodes
    }


{-| The registry, checked: with `names.stable` on every emitted spec symbol is
unique (NAME\_001), none falls back to its legacy SpecId name
(plans/incremental-front-end-03-order-free-output.md B6; a graph built by hand
has no symbols at all), and no closure is found under two different owners
(plans/incremental-front-end-04-mlir-fragment-cache.md C1: its name would come
from another spec's body, which no unit's inputs cover).
-}
checkedRegistry : Config.EcoConfig -> Mono.MonoGraph -> Mono.SpecializationRegistry
checkedRegistry ecoConfig (Mono.MonoGraph { nodes, registry }) =
    if ecoConfig.names.stable then
        if not (Array.isEmpty registry.symbols) && StableNames.legacySymbolCount nodes registry > 0 then
            crash ("stable names: " ++ String.fromInt (StableNames.legacySymbolCount nodes registry) ++ " specs with a node have no stable symbol (legacySymbols, NAME_001)")

        else
            StableNames.checkUnique nodes registry

    else
        registry


{-| Every closure of the final graph, named once (NAME\_001), with `names.stable`
on; with it off, none. Crashes on a closure found under two different owners
(`crossOwners`, plans/incremental-front-end-04-mlir-fragment-cache.md C1).
-}
lambdaNamingOf : Config.EcoConfig -> Mono.MonoGraph -> StableNames.LambdaNaming
lambdaNamingOf ecoConfig (Mono.MonoGraph { nodes, registry }) =
    if ecoConfig.names.stable then
        let
            naming =
                StableNames.lambdaSymbols registry nodes
        in
        if naming.crossOwners > 0 then
            crash ("stable names: " ++ String.fromInt naming.crossOwners ++ " closures are found under two different owners (lambdaCrossOwners, NAME_001; plans/incremental-front-end-04-mlir-fragment-cache.md C1)")

        else
            naming

    else
        { symbols = Dict.empty, dupOwners = 0, crossOwners = 0, owners = Dict.empty }


{-| The context from the tables. A spec in several of the arity-0 tables gets
the first `Ctx.Arity0Ref` alternative that applies: each table below
overwrites the ones before it. Each fold writes every key once, so its order
does not reach the result.
-}
assembleContext : Config.EcoConfig -> Mono.MonoGraph -> Tables -> Ctx.Context
assembleContext ecoConfig (Mono.MonoGraph { main, ctorShapes, repr }) t =
    let
        arity0BySpec =
            let
                thunks =
                    Kv.map (\_ body -> Ctx.ConstThunkRef body) t.thunks

                withConstCtors =
                    Kv.foldUnordered (\specId _ acc -> Kv.insert specId Ctx.ConstCtorRef acc) thunks t.ctors.constCtorBySpec

                withNullCons =
                    Kv.foldUnordered (\specId tag acc -> Kv.insert specId (Ctx.NullConsRef tag) acc) withConstCtors t.ctors.nullConsBySpec
            in
            Kv.foldUnordered (\specId nullWord acc -> Kv.insert specId (Ctx.NullWordRef nullWord) acc)
                withNullCons
                t.ctors.nullWordBySpec
    in
    Ctx.initContext t.registry t.signatures ctorShapes
        |> Ctx.withInlineBodies t.inlineBodies
        |> Ctx.withLambdaSymbols t.lambdaNaming.symbols
        |> Ctx.withEcoConfig ecoConfig
        |> Ctx.withCtorBySpec t.ctors.ctorBySpec
        |> Ctx.withArity0BySpec arity0BySpec
        |> Ctx.withSretPromoted t.sretPromoted
        |> Ctx.withPsplitPromoted t.psplitPromoted
        |> Ctx.withHashedPromoted t.hashedPromoted
        |> Ctx.withListTemplates t.listTemplates
        |> Ctx.withEntryMain main
        |> Ctx.withCtorCensus t.ctorCensus
        |> Ctx.withReprInfo repr


{-| What `buildContextTimed` gives the unit loop: the context, the unit plan,
each closure's owner (`StableNames.LambdaNaming.owners`), and the time of each
table, newest first.
-}
type alias Prepared =
    { ctx : Ctx.Context
    , plan : Units.Plan
    , owners : Dict.Dict String String
    , timings : List ( String, Int )
    }


{-| Builds the same context as `buildContext`, and the unit plan, one table per
Task step, timing each (`--stats`, plans/incremental-front-end-04-mlir-fragment-cache.md C0).
-}
buildContextTimed : Config.EcoConfig -> Mono.MonoGraph -> Task Never Prepared
buildContextTimed ecoConfig monoGraph0 =
    let
        (Mono.MonoGraph { nodes, main, registry, ctorShapes }) =
            monoGraph0
    in
    timeStep [] "tables: symbol checks" (\() -> checkedRegistry ecoConfig monoGraph0)
        |> Task.andThen
            (\( checked, t1 ) ->
                timeStep t1 "tables: signatures" (\() -> Ctx.buildSignatures nodes)
                    |> Task.andThen
                        (\( signatures, t2 ) ->
                            timeStep t2 "tables: constructors" (\() -> buildCtorTables monoGraph0)
                                |> Task.andThen
                                    (\( ctors, t3 ) ->
                                        timeStep t3 "tables: struct-return" (\() -> buildSretPromoted ecoConfig ctorShapes ctors.ctorBySpec nodes)
                                            |> Task.andThen
                                                (\( sret, t4 ) ->
                                                    timeStep t4 "tables: parameter-split" (\() -> buildPsplitPromoted ecoConfig ctorShapes ctors.ctorBySpec sret nodes)
                                                        |> Task.andThen
                                                            (\( psplit, t5 ) ->
                                                                buildContextTimedRest ecoConfig monoGraph0 checked signatures ctors sret psplit t5
                                                            )
                                                )
                                    )
                        )
            )


{-| The second half of `buildContextTimed`. -}
buildContextTimedRest :
    Config.EcoConfig
    -> Mono.MonoGraph
    -> Mono.SpecializationRegistry
    -> Array (Maybe Ctx.FuncSignature)
    -> CtorTables
    -> Kv Int Ctx.SretInfo
    -> Dict.Dict Int Ctx.PsplitInfo
    -> List ( String, Int )
    -> Task Never Prepared
buildContextTimedRest ecoConfig monoGraph0 checked signatures ctors sret psplit t5 =
    let
        (Mono.MonoGraph { nodes, main, registry }) =
            monoGraph0
    in
    timeStep t5 "tables: constant thunks" (\() -> ConstThunks.build ecoConfig.constThunks registry signatures nodes main ctors.nullConsBySpec ctors.constCtorBySpec)
        |> Task.andThen
            (\( thunks, t6 ) ->
                timeStep t6 "tables: hashed workers" (\() -> (hashedPromotion ecoConfig nodes ctors.ctorBySpec sret psplit).promoted)
                    |> Task.andThen
                        (\( hashed, t7 ) ->
                            timeStep t7 "tables: inline bodies" (\() -> MonoInlineSimplify.buildBodyLookup monoGraph0)
                                |> Task.andThen
                                    (\( bodies, t8 ) ->
                                        timeStep t8 "tables: lambda naming" (\() -> lambdaNamingOf ecoConfig monoGraph0)
                                            |> Task.andThen
                                                (\( naming, t9 ) ->
                                                    timeStep t9 "tables: list templates, census" (\() -> ( ListTemplate.derive ecoConfig monoGraph0, ctorCensusTable ecoConfig monoGraph0 ))
                                                        |> Task.andThen
                                                            (\( ( templates, census ), t10 ) ->
                                                                timeStep t10
                                                                    "unit plan, context"
                                                                    (\() ->
                                                                        ( assembleContext ecoConfig
                                                                            monoGraph0
                                                                            { registry = checked
                                                                            , signatures = signatures
                                                                            , ctors = ctors
                                                                            , sretPromoted = sret
                                                                            , psplitPromoted = psplit
                                                                            , thunks = thunks
                                                                            , hashedPromoted = hashed
                                                                            , inlineBodies = bodies
                                                                            , lambdaNaming = naming
                                                                            , listTemplates = templates
                                                                            , ctorCensus = census
                                                                            }
                                                                        , Units.plan checked nodes
                                                                        )
                                                                    )
                                                                    |> Task.map
                                                                        (\( ( ctx, unitPlan ), t11 ) ->
                                                                            { ctx = ctx, plan = unitPlan, owners = naming.owners, timings = t11 }
                                                                        )
                                                            )
                                                )
                                    )
                        )
            )


{-| Runs `f ()` in a Task step of its own and returns its result with
`timings` extended by `label` and the milliseconds it took. The result is
computed as the argument of `Task.succeed`, inside the step, so it is timed.
-}
timeStep : List ( String, Int ) -> String -> (() -> a) -> Task Never ( a, List ( String, Int ) )
timeStep timings label f =
    Time.now
        |> Task.andThen
            (\t0 ->
                Task.succeed (f ())
                    |> Task.andThen
                        (\a ->
                            Time.now
                                |> Task.map (\t1 -> ( a, ( label, Time.posixToMillis t1 - Time.posixToMillis t0 ) :: timings ))
                        )
            )


{-| Runs the task `f` builds, timing it from before `f` is called, and returns
its result with the milliseconds it took.
-}
timeTask : (() -> Task Never a) -> Task Never ( a, Int )
timeTask f =
    Time.now
        |> Task.andThen
            (\t0 ->
                Task.succeed ()
                    |> Task.andThen f
                    |> Task.andThen
                        (\a ->
                            Time.now
                                |> Task.map (\t1 -> ( a, Time.posixToMillis t1 - Time.posixToMillis t0 ))
                        )
            )


{-| The constructor census table of the program
(`Compiler.GenerateMlir.CtorCensus`), empty unless `repr.census` is set.
-}
ctorCensusTable : Config.EcoConfig -> Mono.MonoGraph -> CtorCensus.Table
ctorCensusTable ecoConfig (Mono.MonoGraph { ctorShapes, repr }) =
    CtorCensus.build (ecoConfig.repr.census /= Nothing) repr.kernelVisible repr.tagCensus ctorShapes


{-| Generates the ops of the node `specId`, and returns them with the context
for the next node, whose function-local fields, `decoderExprs` and
`localEvaluatorParams`, are emptied, so that what one node recorded in them is
not seen by the next.
-}
generateNodeOps : Ctx.Context -> Int -> Mono.MonoNode -> ( List MlirOp, Ctx.Context )
generateNodeOps ctx specId node =
    let
        ( nodeOps, newCtx ) =
            Functions.generateNode ctx specId node
    in
    ( nodeOps
    , { newCtx
        | decoderExprs = Dict.empty
        , localEvaluatorParams = Dict.empty
      }
    )


{-| The ops that follow the nodes when a whole program is generated in one
piece (`generateTrailer`, the tests' module builder): the lifted lambdas, the
main entry, the kernel declarations collected along the way, and the type
information, `typeOps`: the one `eco.type_table`, or with `names.typeDescs` on
one `eco.type_desc` per type in key order (CGEN\_109).
-}
type alias Trailer =
    { lambdaOps : List MlirOp
    , mainOps : List MlirOp
    , kernelDeclOps : List MlirOp
    , typeOps : List MlirOp
    , typeCensus : TypeCensus
    }


{-| What code generation reports back. `typeKeys` and `typeKeyCollisions`, for
the `NAMES` line of `--stats`, are the number of registered types and how many
of them took a stable type key other than their own because another type held
it (`Ctx.TypeRegistry`, expected 0). With `names.typeDescs` on nothing is
probed, and the second count is the number of types whose descriptor key's
first lane another type's also has (expected 0; the second lane tells them
apart). With `names.dump` set, `dumpRows` holds the rows of the names dump only
code generation knows (`NamesDump.trailerRows`); it is empty otherwise.

The streaming writers also return `timings`, the time of each step of code
generation in milliseconds, in order (the detail lines of the MLIR phase under
`--stats`, plans/incremental-front-end-04-mlir-fragment-cache.md C0);
`unitsLine`, the unit census (`Units.renderSizes`); and with `names.unitsDump`
set, `unitsDump`, its rows (`<unit> <symbol> <source> <owner>`, in emission
order, after one `module <home> <buckets>` row per home module); and with
`names.slicesDump` set, `slicesDump`, the slice dump's rows
(`Compiler.GenerateMlir.Slices`, plans/incremental-front-end-04-mlir-fragment-cache.md
C3): per unit `unit <unit> <key> <ops>`, `op <unit> <symbol> <hash>` per
top-level op, the `spec` rows of its specs, and `frag <unit> <hash>` with the
hash of its fragment's bytes, and with the fragment cache on `cache <unit> <what
was found>`. `cacheLine` holds the counts of the fragment cache, empty when it is off.

-}
type alias TypeCensus =
    { typeKeys : Int
    , typeKeyCollisions : Int
    , repSwaps : Int -- test.permutePicks bit 2
    , dumpRows : List String
    , timings : List ( String, Int )
    , unitsLine : String
    , unitsDump : List String
    , slicesDump : List String
    , cacheLine : String
    }


{-| Generates what follows the nodes, from the context after the last node:
the lambdas (`Lambdas.processLambdas`), then as `generateTail` does.
-}
generateTrailer : Mono.MainInfo -> List Mono.PortRegistration -> Maybe Mono.SpecId -> Maybe Mono.MonoType -> Ctx.Context -> Trailer
generateTrailer main ports flagsDecoder flagsType ctxAfterNodes =
    let
        ( lambdaOps, finalCtx ) =
            Lambdas.processLambdas ctxAfterNodes

        tail =
            generateTail main ports flagsDecoder flagsType (List.map Units.opSymbol lambdaOps) finalCtx
    in
    { lambdaOps = lambdaOps
    , mainOps = tail.mainOps
    , kernelDeclOps = tail.kernelDeclOps
    , typeOps = tail.typeOps
    , typeCensus = tail.typeCensus
    }


{-| Generates what follows the nodes and their lambdas, from the context after
them; `lambdaSymbols` are the symbols of the lambdas' functions, for the names
dump.

Every port's payload type and the host flags' type are registered in the type
table first (`Ctx.getOrCreateTypeIdForMonoType`), since the registration
preamble passes their ids to the runtime. The type table is built from the
context as it stands then, after the lambdas, before the main entry and kernel
declarations are generated, so every id the preamble uses names an entry of
the table (CGEN\_099).

-}
generateTail :
    Mono.MainInfo
    -> List Mono.PortRegistration
    -> Maybe Mono.SpecId
    -> Maybe Mono.MonoType
    -> List String
    -> Ctx.Context
    -> { mainOps : List MlirOp, kernelDeclOps : List MlirOp, typeOps : List MlirOp, typeCensus : TypeCensus, typedCtx : Ctx.Context }
generateTail main ports flagsDecoder flagsType lambdaSymbols finalCtx =
    let
        ( typeIds, ctxTyped ) =
            Functions.registerRuntimeTypes ports flagsType finalCtx

        ( mainOps, ctxAfterMain ) =
            Functions.generateMainEntry ctxTyped typeIds ports flagsDecoder ctxTyped.ecoSystemManagers main

    in
    { mainOps = mainOps
    , typedCtx = ctxTyped
    , kernelDeclOps = kernelDeclOpsOf ctxAfterMain
    , typeOps =
        if Ctx.typeDescsOn ctxTyped then
            TypeTable.generateTypeDescs ctxTyped

        else
            [ TypeTable.generateTypeTable ctxTyped ]
    , typeCensus =
        { typeKeys = ctxTyped.typeRegistry.nextTypeId
        , typeKeyCollisions = ctxTyped.typeRegistry.typeKeyCollisions
        , repSwaps = ctxTyped.typeRegistry.repSwaps
        , dumpRows =
            if String.isEmpty ctxTyped.ecoConfig.names.dump then
                []

            else
                NamesDump.trailerRows ctxTyped lambdaSymbols
        , timings = []
        , unitsLine = ""
        , unitsDump = []
        , slicesDump = []
        , cacheLine = ""
        }
    }



{-| The kernel declarations recorded in `ctx`, by symbol. Each is generated
from the same context with its op counter at 0, so a declaration is the same op
whichever other declarations are generated with it
(plans/incremental-front-end-04-mlir-fragment-cache.md C2: two units declaring
one kernel must write equal copies).
-}
kernelDeclOpsOf : Ctx.Context -> List MlirOp
kernelDeclOpsOf ctx =
    let
        base =
            { ctx | nextOpId = 0 }
    in
    Dict.foldr (\_ info acc -> Tuple.second (Functions.generateKernelDecl base info) :: acc) [] ctx.kernelDecls

-- ====== STREAMING ======


{-| Writes the module's MLIR text through `writeChunk`: the header, then each
unit's ops as one chunk, in the canonical order (`streamUnits`), then the
footer, and returns the census. With output units that are fragments of their
own (`Config.bundleOn`), a kernel declaration, type descriptor or re-queued
lambda that several units carry is written once, where it first occurs, so the
text is the module the back end's loader merges from the bundle.
-}
streamMlirToWriter :
    Config.EcoConfig
    -> Mono.MonoGraph
    -> (String -> Task Never ())
    -> Task Never TypeCensus
streamMlirToWriter ecoConfig monoGraph0 writeChunk =
    writeChunk Pretty.ppModuleHeader
        |> Task.andThen (\_ -> streamUnits ecoConfig monoGraph0 Nothing (textWriter writeChunk) ())
        |> Task.andThen (\( (), census ) -> writeChunk Pretty.ppModuleFooter |> Task.map (\_ -> census))


{-| The writer of `streamMlirToWriter`. It makes no fragments. -}
textWriter : (String -> Task Never ()) -> Writer ()
textWriter writeChunk =
    { emit = \u () -> writeOps u.fresh writeChunk
    , reuse = \_ () -> ()
    , last = \_ -> Nothing
    }


{-| Writes the printed text of `ops` as one chunk, or writes nothing when there
are none.
-}
writeOps : List MlirOp -> (String -> Task Never ()) -> Task Never ()
writeOps ops writeChunk =
    case ops of
        [] ->
            Task.succeed ()

        [ single ] ->
            writeChunk (Pretty.ppTopLevelOp single)

        _ ->
            writeChunk (ops |> List.map Pretty.ppTopLevelOp |> String.concat)


{-| Generates the program as MLIR bytecode and writes it to the file `target`,
creating its directory if it is missing, and returns the census. Each unit is
encoded as soon as it is generated (`streamUnits`), so the nodes already
emitted can be garbage-collected while the rest are generated.

With `Config.bundleOn` (plans/incremental-front-end-04-mlir-fragment-cache.md
C2) each unit is encoded as a module of its own, a _fragment_, with fresh
encoder tables, and the file is a bundle of the fragments
(`Compiler.GenerateMlir.Bundle`). Otherwise it is one module.

`cacheRoot` is the directory of the fragment cache (`Compiler.GenerateMlir.Store`),
which `names.unitCache` turns on.

-}
streamMlirBytecode :
    Config.EcoConfig
    -> Mono.MonoGraph
    -> String
    -> String
    -> Task Never TypeCensus
streamMlirBytecode ecoConfig monoGraph0 cacheRoot target =
    if Config.bundleOn ecoConfig.names then
        openCache ecoConfig cacheRoot
            |> Task.andThen (\cache -> streamUnits ecoConfig monoGraph0 cache bundleWriter [])
            |> Task.andThen (finishBundle target)

    else
        streamUnits ecoConfig
            monoGraph0
            Nothing
            { emit = \u tables -> Task.succeed (StreamEncode.collectAndEncodeOps u.ops tables)
            , reuse = \_ tables -> tables
            , last = \_ -> Nothing
            }
            StreamEncode.emptyStreamTables
            |> Task.andThen (finishBytecode target)


{-| The writer that makes a fragment of each unit, newest first. -}
bundleWriter : Writer (List Bundle.Fragment)
bundleWriter =
    { emit = \u frags -> Task.succeed (Bundle.encodeFragment u.unit u.ops :: frags)
    , reuse = (::)
    , last = List.head
    }


{-| Assembles the bytecode module from the encoder's tables and writes it to
`target`, creating its directory if it is missing, timing both. It crashes on
a write error.
-}
finishBytecode : String -> ( StreamEncode.StreamTables, TypeCensus ) -> Task Never TypeCensus
finishBytecode target ( tables, census ) =
    timeStep [] "module assembly" (\() -> StreamEncode.assembleModule "eco" tables Loc.unknown)
        |> Task.andThen (writeOutput target census)


{-| Assembles the bundle from the fragments, newest first, and writes it to
`target` as `finishBytecode` does.
-}
finishBundle : String -> ( List Bundle.Fragment, TypeCensus ) -> Task Never TypeCensus
finishBundle target ( revFrags, census ) =
    let
        withFragRows =
            if List.isEmpty census.slicesDump then
                census

            else
                { census
                    | slicesDump =
                        census.slicesDump
                            ++ List.map (\f -> String.join "\t" [ "frag", Units.unitLabel f.unit, f.hash ]) (List.reverse revFrags)
                }
    in
    timeStep [] "bundle assembly" (\() -> Bundle.encode (List.reverse revFrags))
        |> Task.andThen (writeOutput target withFragRows)


{-| Writes `bytes` to `target`, creating its directory if it is missing, and
returns the census with the times of the steps before (`assembled`, newest
first) and of the write.
-}
writeOutput : String -> TypeCensus -> ( Bytes.Bytes, List ( String, Int ) ) -> Task Never TypeCensus
writeOutput target census ( bytes, assembled ) =
    timeTask
        (\() ->
            Utils.dirCreateDirectoryIfMissing True (Utils.fpTakeDirectory target)
                |> Task.andThen (\_ -> IO.writeBytes target bytes |> IO.crashOnError)
        )
        |> Task.map
            (\( _, writeMs ) ->
                { census | timings = census.timings ++ List.reverse (( "write", writeMs ) :: assembled) }
            )


{-| What the unit loop writes units with: `emit` adds a unit to the writer's
state, `reuse` adds a unit's fragment from the cache (only `bundleWriter` is ever
given one), and `last` is the fragment made of the unit added last, for a writer that
makes fragments.
-}
type alias Writer s =
    { emit : UnitOut -> s -> Task Never s
    , reuse : Bundle.Fragment -> s -> s
    , last : s -> Maybe Bundle.Fragment
    }


{-| One unit's output as the unit loop hands it to a writer: its top-level ops
sorted by symbol (`ops`), and those of them no earlier unit emitted (`fresh`).
They differ only with `Config.bundleOn`, where a kernel declaration, type
descriptor or re-queued lambda can be in several units.
-}
type alias UnitOut =
    { unit : Units.UnitId
    , ops : List MlirOp
    , fresh : List MlirOp
    }


{-| What the unit loop knows about the ops emitted so far, for the front end's
duplicate check (plans/incremental-front-end-04-mlir-fragment-cache.md C2):
every symbol emitted, the hash (`Slices.opHash`) of the first copy of each kernel
declaration and type descriptor (a later copy must have the same), and how many copies of each kind
were emitted in all, for the duplication factor `--stats` reports.
-}
type alias Shared =
    { emitted : Set.Set String
    , firstDecls : Dict.Dict String String
    , firstDescs : Dict.Dict String String
    , declCopies : Int
    , descCopies : Int
    , lambdaCopies : Int
    }


emptyShared : Shared
emptyShared =
    { emitted = Set.empty, firstDecls = Dict.empty, firstDescs = Dict.empty, declCopies = 0, descCopies = 0, lambdaCopies = 0 }


{-| The state of the unit loop of `streamUnits`. `generated` holds every lambda
generated so far (`Lambdas.processLambdasAfter`, `Lambdas.processLambdasUnit`);
`out` is the writer's state; the four `Ms` fields add up the time of each step
over the units, and `unitEmitMs` lists each unit's encoding time.
`reusedLambdas` are the names of the lambdas in the units taken from the cache.
`managers` are the eco/system effect managers the units reached; `ctx` holds one unit's.
-}
type alias Loop s =
    { ctx : Ctx.Context
    , remaining : List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    , plan : Units.Plan
    , owners : Dict.Dict String String
    , generated : Dict.Dict String Ctx.PendingLambda
    , out : s
    , census : Units.Census
    , nodesMs : Int
    , lambdasMs : Int
    , sortMs : Int
    , emitMs : Int
    , unitEmitMs : List Int
    , lambdaSymbols : List String
    , dumpRows : List String
    , shared : Shared
    , slices : Maybe SliceState
    , cache : Maybe CacheState
    , managers : Set.Set String
    , reusedLambdas : Set.Set String
    }


{-| The slice computation's state across units, when `names.slicesDump` is
set or the fragment cache is on (with `Config.bundleOn`): the stamp, the memo of type layouts, the dump
rows so far (newest first) and the time spent on slices and on op hashes.
-}
type alias SliceState =
    { stamp : Slices.Stamp
    , memo : Slices.Memo
    , rows : List String
    , slicesMs : Int
    , opHashMs : Int
    }


{-| Whether slices are computed: `names.slicesDump` set, and output units that
are fragments of their own.
-}
slicesOn : Config.EcoConfig -> Bool
slicesOn ecoConfig =
    Config.bundleOn ecoConfig.names && not (String.isEmpty ecoConfig.names.slicesDump)


{-| The fragment cache in use (plans/incremental-front-end-04-mlir-fragment-cache.md
C4, C5): the open store and what came of the units so far. A unit is a `hit` when
its record and fragment were both read, `noFragment` when only its record was,
`damaged` when either failed its check and a miss when it has no record;
`unwritten` counts the units that could not be written, and `unread` those that
could not be read back. `replayMs` is the time spent on what follows a unit that
is taken from the cache (`reuseUnit`).
-}
type alias CacheState =
    { mode : Config.UnitCache
    , store : Store.Store
    , hits : Int
    , misses : Int
    , damaged : Int
    , noFragment : Int
    , written : Int
    , unwritten : Int
    , unread : Int
    , lookupMs : Int
    , replayMs : Int
    , writeMs : Int
    }


{-| What the cache has for one unit: its record, with the hash of the record's
bytes, and its fragment's bytes; `state` is `hit`, `miss`, `damaged` or
`no-fragment`.
-}
type alias Lookup =
    { record : Maybe ( UnitRecord, String )
    , fragment : Maybe Bytes.Bytes
    , state : String
    }


{-| What the fragment cache does in this build: `names.unitCache`, but nothing
where a unit's key does not cover its output, or where the reuse check has
nothing to go on:

  - without a bundle (stable names, type descriptors), a unit has no fragment;
  - on a host with no executable to hash (JS, the JVM) the stamp does not name
    the compiler;
  - with the constructor census, code generation numbers every constructor of the
    program by position;
  - with `test.inject` the output can be wrong on purpose;
  - with `names.dump` or `names.unitsDump`, rows are written that only
    generating a unit gives.

-}
unitCacheMode : Config.EcoConfig -> Config.UnitCache
unitCacheMode ecoConfig =
    if
        Config.bundleOn ecoConfig.names
            && (Eco.Hash.executableHash /= "")
            && (ecoConfig.repr.census == Nothing)
            && (ecoConfig.test.inject == 0)
            && String.isEmpty ecoConfig.names.dump
            && String.isEmpty ecoConfig.names.unitsDump
    then
        ecoConfig.names.unitCache

    else
        Config.CacheOff


{-| Opens the fragment cache in the directory `root`, or gives `Nothing` when it is
off (`unitCacheMode`) or its directory cannot be made.
-}
openCache : Config.EcoConfig -> String -> Task Never (Maybe CacheState)
openCache ecoConfig root =
    case unitCacheMode ecoConfig of
        Config.CacheOff ->
            Task.succeed Nothing

        mode ->
            Store.open root (Slices.stamp ecoConfig)
                |> Task.map
                    (Maybe.map
                        (\store ->
                            { mode = mode
                            , store = store
                            , hits = 0
                            , misses = 0
                            , damaged = 0
                            , noFragment = 0
                            , written = 0
                            , unwritten = 0
                            , unread = 0
                            , lookupMs = 0
                            , replayMs = 0
                            , writeMs = 0
                            }
                        )
                    )


{-| Reads the record and the fragment stored under the unit key `key`. A record of
another unit than `unit` counts as damaged.
-}
lookupUnit : Store.Store -> Units.UnitId -> String -> Task Never Lookup
lookupUnit store unit key =
    let
        decodeRecord : Bytes.Bytes -> Maybe ( UnitRecord, String )
        decodeRecord payload =
            UnitRecord.decode payload
                |> Maybe.andThen
                    (\r ->
                        if r.unit == Units.unitLabel unit then
                            Just ( r, Slices.hashBytes payload )

                        else
                            Nothing
                    )
    in
    Store.readEntry store Store.UnitEntry key decodeRecord
        |> Task.andThen
            (\found ->
                case found of
                    Store.Missing ->
                        Task.succeed { record = Nothing, fragment = Nothing, state = "miss" }

                    Store.Damaged ->
                        Task.succeed { record = Nothing, fragment = Nothing, state = "damaged" }

                    Store.Found ( record, recordHash ) ->
                        Store.readFragment store record.fragment
                            |> Task.map
                                (\foundFragment ->
                                    case foundFragment of
                                        Store.Found bytes ->
                                            { record = Just ( record, recordHash ), fragment = Just bytes, state = "hit" }

                                        Store.Missing ->
                                            { record = Just ( record, recordHash ), fragment = Nothing, state = "no-fragment" }

                                        Store.Damaged ->
                                            { record = Just ( record, recordHash ), fragment = Nothing, state = "damaged" }
                                )
            )


{-| Looks the unit up under its key, when the cache is on, and counts and times it.
-}
cacheLookupStep : Maybe CacheState -> Units.UnitId -> Maybe String -> Task Never ( Maybe CacheState, Maybe Lookup )
cacheLookupStep maybeCache unit maybeKey =
    case ( maybeCache, maybeKey ) of
        ( Just cache, Just key ) ->
            timeTask (\() -> lookupUnit cache.store unit key)
                |> Task.map
                    (\( found, ms ) ->
                        let
                            count state =
                                if found.state == state then
                                    1

                                else
                                    0
                        in
                        ( Just
                            { cache
                                | hits = cache.hits + count "hit"
                                , misses = cache.misses + count "miss"
                                , damaged = cache.damaged + count "damaged"
                                , noFragment = cache.noFragment + count "no-fragment"
                                , lookupMs = cache.lookupMs + ms
                            }
                        , Just found
                        )
                    )

        _ ->
            Task.succeed ( maybeCache, Nothing )


{-| After a unit was generated with the cache on: compares it with what was found
under its key, writes it unless it was found whole, and with `CacheVerify`
reads back what was written.

A record found under the key must be the one this build makes, fragment hash
included, or the compile crashes: one key names one fragment (gate G9), and two
mean that code generation reads something the unit's slices do not cover. Both
fragments are left in the store.

-}
cacheStoreStep : Maybe CacheState -> Units.UnitId -> Maybe String -> Maybe Lookup -> Maybe ( UnitRecord, Bundle.Fragment ) -> Task Never (Maybe CacheState)
cacheStoreStep maybeCache unit maybeKey maybeLookup made =
    case Maybe.map4 (\cache key found m -> { cache = cache, key = key, found = found, record = Tuple.first m, fragment = Tuple.second m }) maybeCache maybeKey maybeLookup made of
        Nothing ->
            Task.succeed maybeCache

        Just { cache, key, found, record, fragment } ->
            timeTask
                (\() ->
                    let
                        payload =
                            UnitRecord.encode record

                        write () =
                            Store.writeFragment cache.store fragment.hash fragment.bytes
                                |> Task.andThen
                                    (\ok ->
                                        if ok then
                                            Store.writeEntry cache.store Store.UnitEntry key payload

                                        else
                                            Task.succeed False
                                    )

                        readBack ok =
                            if ok && cache.mode == Config.CacheVerify then
                                lookupUnit cache.store unit key
                                    |> Task.map
                                        (\again ->
                                            { cache
                                                | written = cache.written + 1
                                                , unread =
                                                    if again.state == "hit" && Maybe.map Tuple.second again.record == Just (Slices.hashBytes payload) then
                                                        cache.unread

                                                    else
                                                        cache.unread + 1
                                            }
                                        )

                            else if ok then
                                Task.succeed { cache | written = cache.written + 1 }

                            else
                                Task.succeed { cache | unwritten = cache.unwritten + 1 }
                    in
                    case found.record of
                        Just ( stored, storedHash ) ->
                            if storedHash /= Slices.hashBytes payload then
                                write ()
                                    |> Task.map (\_ -> crash (cacheMismatch cache.store unit key stored record))

                            else if found.fragment == Nothing then
                                write () |> Task.andThen readBack

                            else
                                Task.succeed cache

                        Nothing ->
                            write () |> Task.andThen readBack
                )
                |> Task.map (\( cache1, ms ) -> Just { cache1 | writeMs = cache1.writeMs + ms })


{-| The message of the crash on two results under one unit key. -}
cacheMismatch : Store.Store -> Units.UnitId -> String -> UnitRecord -> UnitRecord -> String
cacheMismatch store unit key stored made =
    let
        differing : List String
        differing =
            List.filterMap identity
                [ ifDiffers "fragment" (stored.fragment /= made.fragment)
                , ifDiffers "symbols" (stored.symbols /= made.symbols || stored.ops /= made.ops)
                , ifDiffers "lambdas" (stored.lambdas /= made.lambdas)
                , ifDiffers "kernel declarations" (stored.decls /= made.decls)
                , ifDiffers "effect managers" (stored.managers /= made.managers)
                , ifDiffers "types" (List.length stored.types /= List.length made.types)
                ]

        ifDiffers what differs =
            if differs then
                Just what

            else
                Nothing
    in
    String.concat
        [ "fragment cache: the unit "
        , Units.unitLabel unit
        , " has two results under the key "
        , key
        , " (they differ in: "
        , String.join ", " differing
        , "). Stored fragment "
        , stored.fragment
        , ", generated "
        , made.fragment
        , ", both in "
        , store.dir
        , "/frag. Code generation read something the unit's slices do not cover (plans/incremental-front-end-04-mlir-fragment-cache.md, G9)"
        ]


{-| The counts of the cache, as `--stats` prints them. -}
renderCache : CacheState -> String
renderCache c =
    [ ( "hits", c.hits )
    , ( "misses", c.misses )
    , ( "damaged", c.damaged )
    , ( "noFragment", c.noFragment )
    , ( "written", c.written )
    , ( "unwritten", c.unwritten )
    , ( "unread", c.unread )
    ]
        |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
        |> String.join " "


{-| The dump rows of one unit's ops (`op <unit> <symbol> <hash>`) and its
`unit` row with `key`, newest first, prepended to `rows`.
-}
unitOpRows : Units.UnitId -> String -> List ( String, String ) -> List String -> List String
unitOpRows unit key opHashes rows =
    let
        label =
            Units.unitLabel unit
    in
    String.join "\t" [ "unit", label, key, String.fromInt (List.length opHashes) ]
        :: List.foldl (\( sym, h ) acc -> String.join "\t" [ "op", label, sym, h ] :: acc) rows opHashes


{-| The hash of every op, under its symbol. -}
opHashesOf : List MlirOp -> List ( String, String )
opHashesOf ops =
    List.map (\op -> ( Units.opSymbol op, Slices.opHash op )) ops


{-| Generates the whole program unit by unit in the canonical order of
`Compiler.GenerateMlir.Units` (plans/incremental-front-end-04-mlir-fragment-cache.md
C1), and hands each unit's ops, sorted by symbol, to `emit`: for each unit its
specs' nodes in symbol order, then the lambdas they queued; and last the link
unit (the main entry). Returns the writer's final state and the census, with
the time of every step.

With `Config.bundleOn` (C2) each unit also carries the kernel declarations and
type descriptors its own code uses, and the accumulators that record them are
emptied between units (`Ctx.resetUnitAccumulators`), so a unit's ops depend on
its own specs only. Otherwise the kernel declarations and type information of
the whole program are emitted once, as the shared unit, before the link unit.

With `cache`, each unit is looked up in the fragment cache by its unit key and
written to it (C4); with `CacheOn` one that is there is taken from it and not
generated (C5).

-}
streamUnits : Config.EcoConfig -> Mono.MonoGraph -> Maybe CacheState -> Writer s -> s -> Task Never ( s, TypeCensus )
streamUnits ecoConfig monoGraph0 cache writer s0 =
    let
        (Mono.MonoGraph { main, ports, flagsDecoder, flagsType }) =
            monoGraph0
    in
    buildContextTimed ecoConfig monoGraph0
        |> Task.andThen
            (\prepared ->
                let
                    -- Bound here so that the loop does not keep `prepared`, whose plan holds every node.
                    tableTimes =
                        List.reverse prepared.timings
                in
                unitLoop ecoConfig
                    writer
                    { ctx =
                        if cache == Nothing then
                            prepared.ctx

                        else
                            Ctx.collectUsedTypes prepared.ctx
                    , remaining = prepared.plan.units
                    , plan = { units = [], unitOf = prepared.plan.unitOf, buckets = prepared.plan.buckets }
                    , owners = prepared.owners
                    , generated = Dict.empty
                    , out = s0
                    , census = Units.emptyCensus
                    , nodesMs = 0
                    , lambdasMs = 0
                    , sortMs = 0
                    , emitMs = 0
                    , unitEmitMs = []
                    , lambdaSymbols = []
                    , dumpRows = []
                    , shared = emptyShared
                    , slices =
                        if slicesOn ecoConfig || cache /= Nothing then
                            Just { stamp = Slices.stamp ecoConfig, memo = Slices.emptyMemo, rows = [], slicesMs = 0, opHashMs = 0 }

                        else
                            Nothing
                    , cache = cache
                    , managers = Set.empty
                    , reusedLambdas = Set.empty
                    }
                    |> Task.map (\loop -> ( loop, tableTimes ))
            )
        |> Task.andThen (finishUnits ecoConfig main ports flagsDecoder flagsType writer.emit)


{-| Generates and emits the units left in `st.remaining`, one per Task step. -}
unitLoop : Config.EcoConfig -> Writer s -> Loop s -> Task Never (Loop s)
unitLoop ecoConfig writer st =
    case st.remaining of
        [] ->
            Task.succeed st

        ( unit, specs ) :: rest ->
            unitSliceStep ecoConfig st.slices st.ctx unit specs
                |> Task.andThen
                    (\( slices, maybeKey ) ->
                        cacheLookupStep st.cache unit maybeKey
                            |> Task.andThen
                                (\( cache, maybeLookup ) ->
                                    let
                                        st1 =
                                            { st | slices = noteLookup ecoConfig unit maybeLookup slices, cache = cache }
                                    in
                                    case reusable cache maybeLookup of
                                        Just ( record, bytes ) ->
                                            timeTask (\() -> Task.succeed (reuseUnit ecoConfig writer st1 unit rest record bytes))
                                                |> Task.map
                                                    (\( st2, ms ) ->
                                                        { st2 | cache = Maybe.map (\c -> { c | replayMs = c.replayMs + ms }) st2.cache }
                                                    )

                                        Nothing ->
                                            generateUnit ecoConfig writer st1 unit specs rest maybeKey maybeLookup
                                )
                    )
                |> Task.andThen (unitLoop ecoConfig writer)


{-| The unit's record and fragment, when the cache has both and is there to be
used (`CacheOn`).
-}
reusable : Maybe CacheState -> Maybe Lookup -> Maybe ( UnitRecord, Bytes.Bytes )
reusable maybeCache maybeLookup =
    case ( Maybe.map .mode maybeCache, maybeLookup ) of
        ( Just Config.CacheOn, Just found ) ->
            Maybe.map2 (\( record, _ ) bytes -> ( record, bytes )) found.record found.fragment

        _ ->
            Nothing


{-| Takes the unit `unit` from the cache in place of generating it (C5): adds its
fragment to the output, and does what generating it does for the rest of the
build, from its record `record`:

  - the duplicate check over its symbols and kernel declarations;
  - the types its code names are registered, so that the descriptor pool, which
    every build generates, has their descriptors;
  - the effect managers it reaches, for the main entry;
  - its row of the census.

A lambda that is generated in this build in one unit and taken from the cache in
another is not compared here (MONO\_019): the loader compares the two functions
(`eco::loadProgramModule`).

-}
reuseUnit :
    Config.EcoConfig
    -> Writer s
    -> Loop s
    -> Units.UnitId
    -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    -> UnitRecord
    -> Bytes.Bytes
    -> Loop s
reuseUnit ecoConfig writer st unit rest record bytes =
    let
        shared : Shared
        shared =
            noteSymbols (isLambdaOf st) unit record.decls [] (List.map Tuple.first record.decls ++ record.symbols) st.shared

        ctx : Ctx.Context
        ctx =
            List.foldl (\t c -> Tuple.second (Ctx.getOrCreateTypeIdForMonoType t c)) st.ctx record.types

        isForeign : String -> Bool
        isForeign name =
            case Dict.get name st.owners of
                Just owner ->
                    Units.unitOfSymbol st.plan owner /= unit

                Nothing ->
                    False
    in
    { st
        | ctx = nextUnitContext ecoConfig ctx
        , remaining = rest
        , out = writer.reuse { unit = unit, bytes = bytes, hash = record.fragment } st.out
        , census =
            Units.addUnitCensus
                { specs = record.specs
                , ops = record.ops
                , foreign = List.length (List.filter isForeign record.lambdas)
                , requeued = List.length (List.filter (isLambdaOf st) record.lambdas)
                }
                st.census
        , shared = shared
        , managers = List.foldl Set.insert st.managers record.managers
        , reusedLambdas = List.foldl Set.insert st.reusedLambdas record.lambdas
    }


{-| Whether a unit before this one has a lambda of the name `name`, generated or
from the cache.
-}
isLambdaOf : Loop s -> String -> Bool
isLambdaOf st name =
    Dict.member name st.generated || Set.member name st.reusedLambdas


{-| Generates and emits the unit `unit` and writes it to the cache, and returns the
loop's state after it, with `rest` left to do.
-}
generateUnit :
    Config.EcoConfig
    -> Writer s
    -> Loop s
    -> Units.UnitId
    -> List ( Int, Mono.MonoNode )
    -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    -> Maybe String
    -> Maybe Lookup
    -> Task Never (Loop s)
generateUnit ecoConfig writer st unit specs rest maybeKey maybeLookup =
    timeTask (\() -> Task.succeed (generateUnitNodes st.ctx specs))
        |> Task.andThen
            (\( ( chunks, ctxNodes ), nodesMs ) ->
                timeTask (\() -> Task.succeed (unitLambdas ecoConfig st.generated ctxNodes))
                    |> Task.andThen
                        (\( lam, lambdasMs ) ->
                            timeTask (\() -> Task.succeed (unitOutput ecoConfig st unit (List.concatMap Tuple.second chunks ++ lam.ops) lam.ctx))
                                |> Task.andThen
                                    (\( uo, sortMs ) ->
                                        timeTask (\() -> writer.emit uo.out st.out)
                                            |> Task.andThen
                                                (\( out, emitMs ) ->
                                                    unitOpHashStep ecoConfig st.slices unit maybeKey uo.out.ops
                                                        |> Task.andThen
                                                            (\slices ->
                                                                writer.last out
                                                                    |> Maybe.map (\fragment -> ( unitRecordOf unit chunks lam uo fragment, fragment ))
                                                                    |> cacheStoreStep st.cache unit maybeKey maybeLookup
                                                                    |> Task.map
                                                                        (\cache ->
                                                                            afterUnit ecoConfig { st | slices = slices, cache = cache } unit rest chunks lam uo out nodesMs lambdasMs sortMs emitMs
                                                                        )
                                                            )
                                                )
                                    )
                        )
            )


{-| The key record of a generated unit. -}
unitRecordOf : Units.UnitId -> List ( String, List MlirOp ) -> UnitLambdas -> UnitResult -> Bundle.Fragment -> UnitRecord
unitRecordOf unit chunks lam uo fragment =
    let
        declSymbols : Set.Set String
        declSymbols =
            Set.fromList (List.map Tuple.first uo.declHashes)
    in
    { unit = Units.unitLabel unit
    , fragment = fragment.hash
    , specs = List.length chunks
    , ops = List.length uo.out.ops
    , symbols = List.map Units.opSymbol uo.out.ops |> List.filter (\sym -> not (Set.member sym declSymbols))
    , lambdas = lam.own
    , decls = uo.declHashes
    , managers = Set.toList lam.ctx.ecoSystemManagers
    , types = Ctx.usedTypes lam.ctx
    }


{-| With slices on, computes the slices of the unit's specs, timing it, and returns
the unit's key. With `names.slicesDump` set it adds their dump rows.
-}
unitSliceStep : Config.EcoConfig -> Maybe SliceState -> Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> Task Never ( Maybe SliceState, Maybe String )
unitSliceStep ecoConfig maybeState ctx unit specs =
    case maybeState of
        Nothing ->
            Task.succeed ( Nothing, Nothing )

        Just ss ->
            timeTask (\() -> Task.succeed (Slices.unitSlices (slicesOn ecoConfig) ss.stamp ctx unit specs ss.memo))
                |> Task.map
                    (\( ( us, memo ), slicesMs ) ->
                        ( Just
                            { ss
                                | memo = memo
                                , rows = List.reverse us.rows ++ ss.rows
                                , slicesMs = ss.slicesMs + slicesMs
                            }
                        , Just us.key
                        )
                    )


{-| With `names.slicesDump` set, hashes the unit's ops `ops`, timing it, and adds
their dump rows and the unit's.
-}
unitOpHashStep : Config.EcoConfig -> Maybe SliceState -> Units.UnitId -> Maybe String -> List MlirOp -> Task Never (Maybe SliceState)
unitOpHashStep ecoConfig maybeState unit maybeKey ops =
    case ( maybeState, slicesOn ecoConfig ) of
        ( Just ss, True ) ->
            timeTask (\() -> Task.succeed (opHashesOf ops))
                |> Task.map
                    (\( hashes, opHashMs ) ->
                        Just { ss | rows = unitOpRows unit (Maybe.withDefault "" maybeKey) hashes ss.rows, opHashMs = ss.opHashMs + opHashMs }
                    )

        _ ->
            Task.succeed maybeState


{-| With `names.slicesDump` set, adds the row `cache <unit> <what was found>`. -}
noteLookup : Config.EcoConfig -> Units.UnitId -> Maybe Lookup -> Maybe SliceState -> Maybe SliceState
noteLookup ecoConfig unit maybeLookup maybeState =
    case ( maybeLookup, maybeState, slicesOn ecoConfig ) of
        ( Just found, Just ss, True ) ->
            Just { ss | rows = String.join "\t" [ "cache", Units.unitLabel unit, found.state ] :: ss.rows }

        _ ->
            maybeState


{-| The lambdas one unit generated, as `Lambdas.processLambdasUnit` returns them.
-}
type alias UnitLambdas =
    { ops : List MlirOp, ctx : Ctx.Context, generated : Dict.Dict String Ctx.PendingLambda, requeued : Int, own : List String }


{-| One unit's output (`unitOutput`): the ops for the writer, the duplicate
check's state after it, its kernel declarations, and with `Config.bundleOn` the
hash of each of those under its symbol.
-}
type alias UnitResult =
    { out : UnitOut, shared : Shared, sharedOps : List MlirOp, declHashes : List ( String, String ) }


{-| The lambdas one unit's nodes queued: with `Config.bundleOn` all of them
(`Lambdas.processLambdasUnit`), otherwise those no earlier unit generated
(`Lambdas.processLambdasAfter`).
-}
unitLambdas : Config.EcoConfig -> Dict.Dict String Ctx.PendingLambda -> Ctx.Context -> UnitLambdas
unitLambdas ecoConfig generated ctx =
    if Config.bundleOn ecoConfig.names then
        Lambdas.processLambdasUnit generated ctx

    else
        Lambdas.processLambdasAfter generated ctx


{-| A unit's output from its code ops and the context after them: with
`Config.bundleOn` the code ops together with the unit's own kernel declarations
(`sharedOps`), checked against the copies earlier units emitted
(`checkShared`); otherwise the code ops alone. Sorted by symbol.
-}
unitOutput :
    Config.EcoConfig
    -> Loop s
    -> Units.UnitId
    -> List MlirOp
    -> Ctx.Context
    -> UnitResult
unitOutput ecoConfig st unit codeOps ctx =
    if Config.bundleOn ecoConfig.names then
        let
            declOps =
                kernelDeclOpsOf ctx

            declHashes =
                opHashesOf declOps

            ops =
                Units.sortOps (codeOps ++ declOps)

            ( shared, fresh ) =
                checkShared (isLambdaOf st) unit declHashes [] ops st.shared
        in
        { out = { unit = unit, ops = ops, fresh = fresh }, shared = shared, sharedOps = declOps, declHashes = declHashes }

    else
        let
            ops =
                Units.sortOps codeOps
        in
        { out = { unit = unit, ops = ops, fresh = ops }, shared = st.shared, sharedOps = [], declHashes = [] }


{-| The front end's duplicate check over one unit's ops `ops`, of which
`decls` are its kernel declarations and `descs` its type descriptors, each with
the hash of the op
(plans/incremental-front-end-04-mlir-fragment-cache.md C2): a symbol an
earlier unit emitted must be a kernel declaration or a type descriptor equal to
the earlier copy, or a lambda an earlier unit has (`isLambda`, on its name; already
checked to be the same lambda by `Lambdas.processLambdasUnit`); anything else
crashes the compile. Returns the state with the unit's ops added and the ops no
earlier unit emitted.
-}
checkShared : (String -> Bool) -> Units.UnitId -> List ( String, String ) -> List ( String, String ) -> List MlirOp -> Shared -> ( Shared, List MlirOp )
checkShared isLambda unit decls descs ops shared0 =
    ( noteSymbols isLambda unit decls descs (List.map Units.opSymbol ops) shared0
    , List.filter (\op -> not (Units.opSymbol op /= "" && Set.member (Units.opSymbol op) shared0.emitted)) ops
    )


{-| The duplicate check of `checkShared` over the symbols `syms` of a unit's ops,
and the state with them added.
-}
noteSymbols : (String -> Bool) -> Units.UnitId -> List ( String, String ) -> List ( String, String ) -> List String -> Shared -> Shared
noteSymbols isLambda unit decls descs syms shared0 =
    let
        firstCopy kind ( sym, opHash ) firsts =
            case Dict.get sym firsts of
                Just first ->
                    if first == opHash then
                        firsts

                    else
                        crash
                            ("output units: two units emit different "
                                ++ kind
                                ++ " under the symbol "
                                ++ sym
                                ++ " (the second in "
                                ++ Units.unitLabel unit
                                ++ "; plans/incremental-front-end-04-mlir-fragment-cache.md C2)"
                            )

                Nothing ->
                    Dict.insert sym opHash firsts

        firstDecls =
            List.foldl (firstCopy "kernel declarations") shared0.firstDecls decls

        firstDescs =
            List.foldl (firstCopy "type descriptors") shared0.firstDescs descs

        lambdaRepeats =
            List.foldl
                (\sym n ->
                    if sym == "" || not (Set.member sym shared0.emitted) || Dict.member sym firstDecls || Dict.member sym firstDescs then
                        n

                    else if isLambda (dropCapSuffix sym) then
                        n + 1

                    else
                        crash
                            ("output units: the symbol "
                                ++ sym
                                ++ " is emitted by two units (the second "
                                ++ Units.unitLabel unit
                                ++ "), and it is no kernel declaration, type descriptor or lambda (NAME_001)"
                            )
                )
                0
                syms
    in
    { emitted = List.foldl Set.insert shared0.emitted syms
    , firstDecls = firstDecls
    , firstDescs = firstDescs
    , declCopies = shared0.declCopies + List.length decls
    , descCopies = shared0.descCopies + List.length descs
    , lambdaCopies = shared0.lambdaCopies + lambdaRepeats
    }


{-| Generates the nodes `specs` of one unit, in order, and returns each one's
ops under its symbol, with the context after the last.
-}
generateUnitNodes : Ctx.Context -> List ( Int, Mono.MonoNode ) -> ( List ( String, List MlirOp ), Ctx.Context )
generateUnitNodes ctx0 specs =
    let
        ( revChunks, ctxOut ) =
            List.foldl
                (\( specId, node ) ( acc, ctx ) ->
                    let
                        ( ops, ctx1 ) =
                            generateNodeOps ctx specId node
                    in
                    ( ( StableNames.symbolOf ctx.registry specId, ops ) :: acc, ctx1 )
                )
                ( [], ctx0 )
                specs
    in
    ( List.reverse revChunks, ctxOut )


{-| The context for the next unit: `ctx` with every function-local field
emptied, so that nothing one unit's last function recorded reaches the next
unit's first, and with `Config.bundleOn` the unit's kernel declarations
and effect managers emptied too, so that the next unit records only those its own
code uses (`Loop.managers` has every unit's), as are the types asked for when
they are collected. The registered types are kept: their descriptors go to the descriptor pool
(`Units.typeDescUnit`), and a type's descriptor symbol does not depend on when
it was registered.
-}
nextUnitContext : Config.EcoConfig -> Ctx.Context -> Ctx.Context
nextUnitContext ecoConfig lctx =
    let
        cleared =
            { lctx
                | nextVar = 0
                , varMappings = Dict.empty
                , currentLetSiblings = Dict.empty
                , decoderExprs = Dict.empty
                , currentFuncName = ""
                , localFnOrdinal = 0
                , localEvaluatorParams = Dict.empty
                , fwdRefdLetNames = Set.empty
                , tailRecLetBody = Nothing
                , splitAggParams = Dict.empty
                , sretTailLayout = Nothing
                , sretTailCtor = Nothing
            }
    in
    if not (Config.bundleOn ecoConfig.names) then
        cleared

    else if cleared.typeRegistry.used == Nothing then
        { cleared | kernelDecls = Dict.empty, ecoSystemManagers = Set.empty }

    else
        Ctx.collectUsedTypes { cleared | kernelDecls = Dict.empty, ecoSystemManagers = Set.empty }


{-| The loop state after one unit: the next unit's context (`nextUnitContext`);
the census and the dumps with the unit's rows added; the times added up.
-}
afterUnit :
    Config.EcoConfig
    -> Loop s
    -> Units.UnitId
    -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    -> List ( String, List MlirOp )
    -> UnitLambdas
    -> UnitResult
    -> s
    -> Int
    -> Int
    -> Int
    -> Int
    -> Loop s
afterUnit ecoConfig st unit rest chunks lam uo out nodesMs lambdasMs sortMs emitMs =
    let
        lctx =
            lam.ctx

        lambdaSyms =
            List.map Units.opSymbol lam.ops

        ownerOf sym =
            Dict.get (dropCapSuffix sym) st.owners

        foreign =
            List.foldl
                (\sym n ->
                    case ownerOf sym of
                        Just owner ->
                            if Units.unitOfSymbol st.plan owner /= unit then
                                n + 1

                            else
                                n

                        Nothing ->
                            n
                )
                0
                lambdaSyms

        label =
            Units.unitLabel unit

        dumpRows =
            if String.isEmpty ecoConfig.names.unitsDump then
                []

            else
                List.concatMap
                    (\( specSym, nodeOps ) ->
                        List.map (\op -> String.join "\t" [ label, Units.opSymbol op, "spec", specSym ]) nodeOps
                    )
                    chunks
                    ++ List.map (\sym -> String.join "\t" [ label, sym, "lambda", Maybe.withDefault "-" (ownerOf sym) ]) lambdaSyms
                    ++ List.map (\op -> String.join "\t" [ label, Units.opSymbol op, "shared", "-" ]) uo.sharedOps
    in
    { st
        | ctx = nextUnitContext ecoConfig lctx
        , remaining = rest
        , generated = lam.generated
        , out = out
        , census =
            Units.addUnitCensus
                { specs = List.length chunks, ops = List.length uo.out.ops, foreign = foreign, requeued = lam.requeued }
                st.census
        , nodesMs = st.nodesMs + nodesMs
        , lambdasMs = st.lambdasMs + lambdasMs
        , sortMs = st.sortMs + sortMs
        , emitMs = st.emitMs + emitMs
        , unitEmitMs = emitMs :: st.unitEmitMs
        , lambdaSymbols =
            if String.isEmpty ecoConfig.names.dump then
                st.lambdaSymbols

            else
                lambdaSyms ++ st.lambdaSymbols
        , dumpRows = List.reverse dumpRows ++ st.dumpRows
        , shared = uo.shared
        , managers = Set.union lctx.ecoSystemManagers st.managers
    }


{-| A lambda's function symbol without the `$cap` suffix of a fast clone. -}
dropCapSuffix : String -> String
dropCapSuffix sym =
    if String.endsWith "$cap" sym then
        String.dropRight 4 sym

    else
        sym


{-| Generates and emits what follows the units, and returns the writer's state
and the census with every time. Without `Config.bundleOn` that is the shared
unit (the kernel declarations, then the type information) and the link unit
(the main entry). With it, the units of the type descriptor pool, each holding
the descriptors whose symbol hashes to it (`Units.typeDescUnit`), and then the
link unit, carrying its own kernel declarations as every unit does.
-}
finishUnits :
    Config.EcoConfig
    -> Mono.MainInfo
    -> List Mono.PortRegistration
    -> Maybe Mono.SpecId
    -> Maybe Mono.MonoType
    -> (UnitOut -> s -> Task Never s)
    -> ( Loop s, List ( String, Int ) )
    -> Task Never ( s, TypeCensus )
finishUnits ecoConfig main ports flagsDecoder flagsType emit ( st, tableTimes ) =
    let
        bundle =
            Config.bundleOn ecoConfig.names

        unitsCtx =
            st.ctx

        tailCtx =
            { unitsCtx | ecoSystemManagers = Set.union st.managers unitsCtx.ecoSystemManagers }
    in
    timeTask (\() -> Task.succeed (generateTail main ports flagsDecoder flagsType st.lambdaSymbols tailCtx))
        |> Task.andThen
            (\( tail, tailMs ) ->
                let
                    ( linkOut, sharedAfter ) =
                        if bundle then
                            let
                                ops =
                                    Units.sortOps (tail.mainOps ++ tail.kernelDeclOps)

                                ( shared, fresh ) =
                                    checkShared (isLambdaOf st) Units.linkUnit (opHashesOf tail.kernelDeclOps) [] ops st.shared
                            in
                            ( { unit = Units.linkUnit, ops = ops, fresh = fresh }, shared )

                        else
                            ( { unit = Units.linkUnit, ops = tail.mainOps, fresh = tail.mainOps }, st.shared )

                    before =
                        if bundle then
                            descPoolUnits tail.typeOps

                        else
                            let
                                ops =
                                    tail.kernelDeclOps ++ tail.typeOps
                            in
                            [ { unit = Units.sharedUnit, ops = ops, fresh = ops } ]
                in
                timeTask
                    (\() ->
                        List.foldl (\u acc -> acc |> Task.andThen (emit u)) (Task.succeed st.out) before
                            |> Task.andThen (emit linkOut)
                    )
                    |> Task.map
                        (\( out, emitTailMs ) ->
                            let
                                linkLabel =
                                    Units.unitLabel Units.linkUnit

                                unitsDump =
                                    if String.isEmpty ecoConfig.names.unitsDump then
                                        []

                                    else
                                        (Dict.toList st.plan.buckets
                                            |> List.map (\( home, k ) -> String.join "\t" [ "module", home, String.fromInt k ])
                                        )
                                            ++ List.reverse st.dumpRows
                                            ++ List.concatMap
                                                (\u -> List.map (\op -> String.join "\t" [ Units.unitLabel u.unit, Units.opSymbol op, "shared", "-" ]) u.ops)
                                                before
                                            ++ (if bundle then
                                                    List.map (\op -> String.join "\t" [ linkLabel, Units.opSymbol op, "shared", "-" ]) tail.kernelDeclOps

                                                else
                                                    []
                                               )
                                            ++ List.map (\op -> String.join "\t" [ linkLabel, Units.opSymbol op, "link", "-" ]) tail.mainOps

                                tc =
                                    tail.typeCensus

                                ( slicesRows, sliceTimes ) =
                                    case ( st.slices, slicesOn ecoConfig ) of
                                        ( Just ss, False ) ->
                                            ( [], [ ( "slices", ss.slicesMs ) ] )

                                        ( Just ss, True ) ->
                                            let
                                                contentRows u acc =
                                                    let
                                                        hashes =
                                                            opHashesOf u.ops
                                                    in
                                                    unitOpRows u.unit (Slices.contentUnitKey ss.stamp u.unit (List.map Tuple.second hashes)) hashes acc
                                            in
                                            ( List.reverse (List.foldl contentRows ss.rows (before ++ [ linkOut ]))
                                            , [ ( "slices", ss.slicesMs ), ( "op hashes", ss.opHashMs ) ]
                                            )

                                        ( Nothing, _ ) ->
                                            ( [], [] )

                                cacheTimes =
                                    case st.cache of
                                        Just cache ->
                                            [ ( "cache lookup", cache.lookupMs ), ( "cache replay", cache.replayMs ), ( "cache write", cache.writeMs ) ]

                                        Nothing ->
                                            []

                                fragmentsInfo =
                                    if bundle then
                                        " fragments="
                                            ++ String.fromInt (List.length st.unitEmitMs + List.length before + 1)
                                            ++ " kernelDecls="
                                            ++ String.fromInt (Dict.size sharedAfter.firstDecls)
                                            ++ "/"
                                            ++ String.fromInt sharedAfter.declCopies
                                            ++ " typeDescs="
                                            ++ String.fromInt (List.length tail.typeOps)
                                            ++ " requeuedLambdaCopies="
                                            ++ String.fromInt sharedAfter.lambdaCopies
                                            ++ " encodeMsPerUnit(median/p90/max)="
                                            ++ String.fromInt (percentile 50 st.unitEmitMs)
                                            ++ "/"
                                            ++ String.fromInt (percentile 90 st.unitEmitMs)
                                            ++ "/"
                                            ++ String.fromInt (List.maximum st.unitEmitMs |> Maybe.withDefault 0)

                                    else
                                        ""
                            in
                            ( out
                            , { tc
                                | timings =
                                    tableTimes
                                        ++ [ ( "node generation", st.nodesMs )
                                           , ( "lambda processing", st.lambdasMs )
                                           , ( "unit sorting", st.sortMs )
                                           , ( "trailer generation", tailMs )
                                           , ( "encoding", st.emitMs + emitTailMs )
                                           ]
                                        ++ sliceTimes
                                        ++ cacheTimes
                                , slicesDump = slicesRows
                                , unitsLine = Units.renderSizes st.census ++ fragmentsInfo
                                , unitsDump = unitsDump
                                , cacheLine = Maybe.withDefault "" (Maybe.map renderCache st.cache)
                              }
                            )
                        )
            )


{-| The units of the type descriptor pool (`Units.typeDescUnit`) that hold
any of the descriptors `descOps`, in unit order, each with its descriptors by
symbol.
-}
descPoolUnits : List MlirOp -> List UnitOut
descPoolUnits descOps =
    List.foldl
        (\op acc ->
            let
                ( _, _, bucket ) =
                    Units.typeDescUnit (Units.opSymbol op)
            in
            Dict.update bucket (\ops -> Just (op :: Maybe.withDefault [] ops)) acc
        )
        Dict.empty
        descOps
        |> Dict.toList
        |> List.map
            (\( bucket, revOps ) ->
                let
                    ops =
                        Units.sortOps revOps
                in
                { unit = ( 3, "typedesc", bucket ), ops = ops, fresh = ops }
            )


{-| The `p`-th percentile of `xs` (0 for none), nearest rank. -}
percentile : Int -> List Int -> Int
percentile p xs =
    let
        sorted =
            List.sort xs

        n =
            List.length sorted
    in
    if n == 0 then
        0

    else
        List.drop (min (n - 1) ((p * n) // 100)) sorted |> List.head |> Maybe.withDefault 0


{-| What the result-promotion rules need to know about constructors: the
program's constructor shapes, the constructor of each constructor spec, and
whether a single-constructor custom result with two or three fields may be
promoted too (`repr.sretCtors`, plans/constructor-representation-levels.md S1).
-}
type alias SretEnv =
    { ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    , ctorBySpec : Kv Int Mono.CtorShape
    , ctors : Bool
    }


{-| Returns the result promotion of a function whose result type is
`resultType`: its tuple layout and slot types, when `resultType` is a tuple
(of two or three elements), or, under `env.ctors`, a custom type with one
constructor of two or three fields, whose fields are then laid out as a tuple's
(S1); and `Nothing` for any other type.
-}
sretInfoOf : SretEnv -> Mono.MonoType -> Maybe Ctx.SretInfo
sretInfoOf env resultType =
    case resultType of
        Mono.MTuple ts ->
            let
                layout =
                    Types.computeTupleLayout (Mono.tupleMap Hash.value ts)
            in
            Just { layout = layout, slotTypes = Types.tupleSlotTypes layout, ctor = Nothing }

        Mono.MCustom _ _ _ ->
            if env.ctors then
                case Mono.layoutMapGet resultType env.ctorShapes of
                    Just [ shape ] ->
                        case shape.fieldTypes of
                            [ a, b ] ->
                                let
                                    layout =
                                        Types.computeTupleLayout (Mono.T2 a b)
                                in
                                Just { layout = layout, slotTypes = Types.tupleSlotTypes layout, ctor = Just shape }

                            [ a, b, c ] ->
                                let
                                    layout =
                                        Types.computeTupleLayout (Mono.T3 a b c)
                                in
                                Just { layout = layout, slotTypes = Types.tupleSlotTypes layout, ctor = Just shape }

                            _ ->
                                Nothing

                    _ ->
                        Nothing

            else
                Nothing

        _ ->
            Nothing


{-| What a result-spine leaf must be for a promotion: its slot types, the
constructor it must call when the result is a custom type (S1), and the
program's constructor specs to recognise the call.
-}
type alias SretKey =
    { slotTys : List MlirType
    , ctor : Maybe Name.Name
    , ctorBySpec : Kv Int Mono.CtorShape
    }


keyOf : SretEnv -> Ctx.SretInfo -> SretKey
keyOf env info =
    { slotTys = Mono.tupleToList info.slotTypes
    , ctor = Maybe.map .name info.ctor
    , ctorBySpec = env.ctorBySpec
    }


{-| Tells whether `e` is a saturated call of the constructor `key.ctor` whose
fields have the slot types `key.slotTys` (S1).
-}
sretCtorLeafOk : SretKey -> Mono.MonoExpr -> Bool
sretCtorLeafOk key e =
    case ( key.ctor, e ) of
        ( Just ctorName, Mono.MonoCall _ (Mono.MonoVarGlobal _ sid _) args _ _ ) ->
            case Kv.get sid key.ctorBySpec of
                Just shape ->
                    shape.name
                        == ctorName
                        && List.length args
                        == List.length shape.fieldTypes
                        && (case shape.fieldTypes of
                                [ a, b ] ->
                                    Mono.tupleToList (Types.tupleSlotTypes (Types.computeTupleLayout (Mono.T2 a b))) == key.slotTys

                                [ a, b, c ] ->
                                    Mono.tupleToList (Types.tupleSlotTypes (Types.computeTupleLayout (Mono.T3 a b c))) == key.slotTys

                                _ ->
                                    False
                           )

                Nothing ->
                    False

        _ ->
            False


{-| Returns the result-promotion table: the specs that get a `$sret` worker,
by SpecId, each with its tuple layout and slot types. It is empty when
`sretResults` is off.

A spec is a base member when all of these hold:

  - it is a function with at least one parameter, whose result
    is a 2- or 3-tuple;
  - every leaf of its _result spine_ is a tuple literal with the same slot types
    as the result. The result spine is the body, followed through the bodies of
    `let` and destructuring and into every branch of an `if` or `case`;
  - somewhere in the graph a `let` binds the result of a direct call to it.
    Without such a call the worker would only add a hop.

When `sretTailFuncs` is on, a tail-recursive function whose residual result is
a 2- or 3-tuple qualifies on the leaf and call-site terms, with a tail call
counting as a leaf.

When `sretFresh` is on, a leaf may also be a direct call to a member (itself
included) with the same slot types. That table is the greatest fixpoint, computed by
`sretFreshGreatest` from the base members and every define of the right shape
that has a let-bound call site.

-}
buildSretPromoted : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Kv Int Mono.CtorShape -> Array (Maybe Mono.MonoNode) -> Kv Int Ctx.SretInfo
buildSretPromoted config ctorShapes ctorBySpec nodes =
    if not config.sretResults then
        Kv.empty

    else
        let
            env =
                { ctorShapes = ctorShapes, ctorBySpec = ctorBySpec, ctors = config.repr.sretCtors }

            candidates =
                Tuple.second
                    (Array.foldl
                        (\maybeNode ( specId, acc ) ->
                            case maybeNode of
                                Just (Mono.MonoDefine (Mono.MonoClosure cinfo cbody _) monoType) ->
                                    if not (List.isEmpty cinfo.params) then
                                        case sretInfoOf env (Ctx.closureResultType monoType) of
                                            Just info ->
                                                if sretTailOk (keyOf env info) cbody then
                                                    ( specId + 1, Kv.insert specId info acc )

                                                else
                                                    ( specId + 1, acc )

                                            Nothing ->
                                                ( specId + 1, acc )

                                    else
                                        ( specId + 1, acc )

                                Just (Mono.MonoTailFunc tparams tbody monoType) ->
                                    case sretInfoOf env (Ctx.residualResultType (List.length tparams) monoType) of
                                        Just info ->
                                            if config.sretTailFuncs && sretTailFuncOk (keyOf env info) tbody then
                                                ( specId + 1, Kv.insert specId info acc )

                                            else
                                                ( specId + 1, acc )

                                        Nothing ->
                                            ( specId + 1, acc )

                                _ ->
                                    ( specId + 1, acc )
                        )
                        ( 0, Kv.empty )
                        nodes
                    )

            calledInLetPosition =
                Array.foldl
                    (\maybeNode acc ->
                        case maybeNode of
                            Just node ->
                                nodeExprs node
                                    |> List.foldl
                                        (\e acc2 ->
                                            MonoTraverse.foldExpr collectSretSites acc2 e
                                        )
                                        acc

                            Nothing ->
                                acc
                    )
                    Set.empty
                    nodes

            base =
                Kv.foldUnordered
                    (\specId _ acc ->
                        if Set.member specId calledInLetPosition then
                            acc

                        else
                            Kv.remove specId acc
                    )
                    candidates
                    candidates

            -- The base members plus every define of the right shape with a
            -- let-bound call site, admitted without looking at its body.
            optimistic =
                Tuple.second
                    (Array.foldl
                        (\maybeNode ( specId, acc ) ->
                            case maybeNode of
                                Just (Mono.MonoDefine (Mono.MonoClosure cinfo _ _) monoType) ->
                                    if not (List.isEmpty cinfo.params) && Set.member specId calledInLetPosition && not (Kv.member specId acc) then
                                        case sretInfoOf env (Ctx.closureResultType monoType) of
                                            Just info ->
                                                ( specId + 1, Kv.insert specId info acc )

                                            Nothing ->
                                                ( specId + 1, acc )

                                    else
                                        ( specId + 1, acc )

                                _ ->
                                    ( specId + 1, acc )
                        )
                        ( 0, base )
                        nodes
                    )
        in
        if config.sretFresh then
            sretFreshGreatest env nodes optimistic

        else
            base


{-| Returns the greatest fixpoint of the `sretFresh` admission rule, starting
from `table`, by a worklist with no pass limit
(plans/incremental-front-end-03-order-free-output.md B5).

Every define in `table` is checked once; a define whose result spine fails
`sretFreshTailOk` against the current table is dropped, and the members whose
result spine calls it at a leaf (`sretLeafCallees`) are checked again. Whether a
member passes is monotone in the table (a smaller table admits no more), so the
greatest fixpoint is unique, the order of the checks does not matter, and each
drop removes a member, so it ends. At the fixpoint every surviving member's
call leaves are surviving members, which is the consistency code generation
needs. Tail-recursive functions in `table` are never re-checked or dropped.

A least fixpoint cannot admit a group of functions whose result leaves are
calls to each other, as in a recursive descent where each case calls the next:
each waits for another to be admitted first. Starting from every candidate and
removing failures admits them. It would also admit a cycle with no tuple
literal anywhere in it, but such functions agree with each other, so the table
is still consistent.

-}
sretFreshGreatest : SretEnv -> Array (Maybe Mono.MonoNode) -> Kv Int Ctx.SretInfo -> Kv Int Ctx.SretInfo
sretFreshGreatest env nodes table =
    let
        bodyOf sid =
            case Array.get sid nodes of
                Just (Just (Mono.MonoDefine (Mono.MonoClosure _ cbody _) _)) ->
                    Just cbody

                _ ->
                    Nothing

        checked : List Int
        checked =
            Kv.foldUnordered
                (\sid _ acc ->
                    case bodyOf sid of
                        Just _ ->
                            sid :: acc

                        Nothing ->
                            acc
                )
                []
                table

        -- For each member, the checked members whose result spine calls it at a leaf.
        callersOf : Dict.Dict Int (List Int)
        callersOf =
            List.foldl
                (\sid acc ->
                    case bodyOf sid of
                        Just body ->
                            List.foldl (\callee a -> Dict.update callee (\v -> Just (sid :: Maybe.withDefault [] v)) a) acc (sretLeafCallees body [])

                        Nothing ->
                            acc
                )
                Dict.empty
                checked

        go work tbl =
            case work of
                [] ->
                    tbl

                sid :: rest ->
                    case ( Kv.get sid tbl, bodyOf sid ) of
                        ( Just info, Just body ) ->
                            if sretFreshTailOk tbl (keyOf env info) body then
                                go rest tbl

                            else
                                go (Maybe.withDefault [] (Dict.get sid callersOf) ++ rest) (Kv.remove sid tbl)

                        _ ->
                            go rest tbl
    in
    go checked table


{-| The SpecIds that the result spine of `e` calls directly at a leaf, as
`sretFreshTailOk` walks it, put in front of `acc`.
-}
sretLeafCallees : Mono.MonoExpr -> List Int -> List Int
sretLeafCallees e acc =
    case e of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ sid _) _ _ _ ->
            sid :: acc

        Mono.MonoLet _ b _ ->
            sretLeafCallees b acc

        Mono.MonoDestruct _ b _ ->
            sretLeafCallees b acc

        Mono.MonoIf brs fin _ ->
            List.foldl sretLeafCallees acc (fin :: List.map Tuple.second brs)

        Mono.MonoCase _ _ decider jumps _ ->
            List.foldl (\( _, je ) a -> sretLeafCallees je a) (sretDeciderCallees decider acc) jumps

        _ ->
            acc


{-| `sretLeafCallees` over the inline leaves of a `case` decision tree.
-}
sretDeciderCallees : Mono.Decider Mono.MonoChoice -> List Int -> List Int
sretDeciderCallees d acc =
    case d of
        Mono.Leaf (Mono.Inline e) ->
            sretLeafCallees e acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ ok fail ->
            sretDeciderCallees fail (sretDeciderCallees ok acc)

        Mono.FanOut _ edges fb ->
            List.foldl (\( _, sub ) a -> sretDeciderCallees sub a) (sretDeciderCallees fb acc) (NE.toList edges)


{-| Tells whether every leaf of the result spine of `e` is either a tuple literal
with slot types `slotTys` or a direct call to a member of `table` with those
slot types. Any other leaf fails.
-}
sretFreshTailOk : Kv Int Ctx.SretInfo -> SretKey -> Mono.MonoExpr -> Bool
sretFreshTailOk table key e =
    case e of
        Mono.MonoTupleCreate _ _ leafTy ->
            key.ctor == Nothing && sretLeafMatches key.slotTys leafTy

        Mono.MonoCall _ (Mono.MonoVarGlobal _ sid _) _ _ _ ->
            sretCtorLeafOk key e
                || (Kv.get sid table |> Maybe.map (\i -> ( Mono.tupleToList i.slotTypes, Maybe.map .name i.ctor ))) == Just ( key.slotTys, key.ctor )

        Mono.MonoLet _ b _ ->
            sretFreshTailOk table key b

        Mono.MonoDestruct _ b _ ->
            sretFreshTailOk table key b

        Mono.MonoIf brs fin _ ->
            List.all (sretFreshTailOk table key) (fin :: List.map Tuple.second brs)

        Mono.MonoCase _ _ decider jumps _ ->
            sretFreshDeciderOk table key decider
                && List.all (\( _, je ) -> sretFreshTailOk table key je) jumps

        _ ->
            False


{-| Applies `sretFreshTailOk` to every inline leaf of a `case` decision tree. A
jump leaf passes here; its target is checked with the `case`'s jumps.
-}
sretFreshDeciderOk : Kv Int Ctx.SretInfo -> SretKey -> Mono.Decider Mono.MonoChoice -> Bool
sretFreshDeciderOk table key d =
    case d of
        Mono.Leaf (Mono.Inline e) ->
            sretFreshTailOk table key e

        Mono.Leaf (Mono.Jump _) ->
            True

        Mono.Chain _ s f ->
            sretFreshDeciderOk table key s && sretFreshDeciderOk table key f

        Mono.FanOut _ edges fb ->
            List.all (\( _, sub ) -> sretFreshDeciderOk table key sub) (NE.toList edges)
                && sretFreshDeciderOk table key fb


{-| Returns the body of a define or a tail-recursive function, and nothing for
any other kind of node.
-}
nodeExprs : Mono.MonoNode -> List Mono.MonoExpr
nodeExprs node =
    case node of
        Mono.MonoDefine e _ ->
            [ e ]

        Mono.MonoTailFunc _ e _ ->
            [ e ]

        _ ->
            []


{-| Adds to `acc` the SpecId of the callee when `e` is a `let` whose value is a
direct call to a global, and returns `acc` unchanged otherwise.
-}
collectSretSites : Mono.MonoExpr -> Set.Set Int -> Set.Set Int
collectSretSites e acc =
    case e of
        Mono.MonoLet (Mono.MonoDef _ (Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) _ _ _)) _ _ ->
            Set.insert specId acc

        _ ->
            acc


{-| Tells whether every leaf of the result spine of a tail-recursive function's
body `e` is a tuple literal with slot types `slotTys` or a tail call. A tail
call goes round the loop again rather than returning, so it passes.
-}
sretTailFuncOk : SretKey -> Mono.MonoExpr -> Bool
sretTailFuncOk key e =
    case e of
        Mono.MonoTailCall _ _ _ ->
            True

        Mono.MonoTupleCreate _ _ leafTy ->
            key.ctor == Nothing && sretLeafMatches key.slotTys leafTy

        Mono.MonoLet _ b _ ->
            sretTailFuncOk key b

        Mono.MonoDestruct _ b _ ->
            sretTailFuncOk key b

        Mono.MonoIf brs fin _ ->
            List.all (sretTailFuncOk key) (fin :: List.map Tuple.second brs)

        Mono.MonoCase _ _ decider jumps _ ->
            sretTailFuncDeciderOk key decider
                && List.all (\( _, je ) -> sretTailFuncOk key je) jumps

        Mono.MonoCall _ _ _ _ _ ->
            sretCtorLeafOk key e

        _ ->
            False


{-| Applies `sretTailFuncOk` to every inline leaf of a `case` decision tree. A
jump leaf passes here; its target is checked with the `case`'s jumps.
-}
sretTailFuncDeciderOk : SretKey -> Mono.Decider Mono.MonoChoice -> Bool
sretTailFuncDeciderOk key d =
    case d of
        Mono.Leaf (Mono.Inline e) ->
            sretTailFuncOk key e

        Mono.Leaf (Mono.Jump _) ->
            True

        Mono.Chain _ s f ->
            sretTailFuncDeciderOk key s && sretTailFuncDeciderOk key f

        Mono.FanOut _ edges fb ->
            List.all (\( _, sub ) -> sretTailFuncDeciderOk key sub) (NE.toList edges)
                && sretTailFuncDeciderOk key fb


{-| Tells whether a tuple literal of type `leafMonoType` has exactly the slot
types `slotTys`.

Comparing arity is not enough: a tuple in the body may be specialized
differently from the function's declared result type, and a tuple whose slot is
boxed where the result's is unboxed cannot be returned through the worker.

-}
sretLeafMatches : List MlirType -> Mono.MonoType -> Bool
sretLeafMatches slotTys leafMonoType =
    case leafMonoType of
        Mono.MTuple ts ->
            Mono.tupleToList (Types.tupleSlotTypes (Types.computeTupleLayout (Mono.tupleMap Hash.value ts))) == slotTys

        _ ->
            False


{-| Tells whether every leaf of the result spine of `e` is a tuple literal with
slot types `slotTys`.
-}
sretTailOk : SretKey -> Mono.MonoExpr -> Bool
sretTailOk key e =
    case e of
        Mono.MonoTupleCreate _ _ leafTy ->
            key.ctor == Nothing && sretLeafMatches key.slotTys leafTy

        Mono.MonoLet _ b _ ->
            sretTailOk key b

        Mono.MonoDestruct _ b _ ->
            sretTailOk key b

        Mono.MonoIf brs fin _ ->
            List.all (sretTailOk key) (fin :: List.map Tuple.second brs)

        Mono.MonoCase _ _ decider jumps _ ->
            sretDeciderTailOk key decider
                && List.all (\( _, je ) -> sretTailOk key je) jumps

        Mono.MonoCall _ _ _ _ _ ->
            sretCtorLeafOk key e

        _ ->
            False


{-| Applies `sretTailOk` to every inline leaf of a `case` decision tree. A jump
leaf passes here; its target is checked with the `case`'s jumps.
-}
sretDeciderTailOk : SretKey -> Mono.Decider Mono.MonoChoice -> Bool
sretDeciderTailOk key d =
    case d of
        Mono.Leaf (Mono.Inline e) ->
            sretTailOk key e

        Mono.Leaf (Mono.Jump _) ->
            True

        Mono.Chain _ s f ->
            sretDeciderTailOk key s && sretDeciderTailOk key f

        Mono.FanOut _ edges fb ->
            List.all (\( _, sub ) -> sretDeciderTailOk key sub) (NE.toList edges)
                && sretDeciderTailOk key fb


{-| Returns the parameter-promotion table: the specs that get a `$psplit` worker,
by SpecId, each with a plan for every parameter. It is empty when
`psplitParams` is off.

A spec is a member when all of these hold:

  - it is a define (not a tail-recursive function) with at least one
    parameter, and is not in `sretPromoted`;
  - at least one parameter is a 2- or 3-tuple, or a custom type with one
    constructor of 2 to 6 fields, and `Expr.paramSplitAdmissible` accepts every
    use of it in the body, so the worker never has to rebuild it;
  - somewhere in the graph a direct call to it passes, at such a position, an
    argument already in pieces: a matching tuple literal or constructor call, a
    variable `let`-bound to one, one of the caller's own split parameters, or,
    at a tuple position, a call to a result-promoted function of the same
    arity or a variable `let`-bound to such a call.
    Without such a call the worker would only add a hop.

The table is computed by `psplitFixpoint`.

-}
buildPsplitPromoted : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Kv Int Mono.CtorShape -> Kv Int Ctx.SretInfo -> Array (Maybe Mono.MonoNode) -> Dict.Dict Int Ctx.PsplitInfo
buildPsplitPromoted config ctorShapes ctorBySpec sretPromoted nodes =
    if not config.psplitParams then
        Dict.empty

    else
        let
            -- Every pass that changes the table adds a split parameter, so no
            -- more passes than parameters can change it.
            maxPasses =
                Array.foldl
                    (\maybeNode n ->
                        case maybeNode of
                            Just (Mono.MonoDefine (Mono.MonoClosure cinfo _ _) _) ->
                                n + List.length cinfo.params

                            _ ->
                                n
                    )
                    1
                    nodes
        in
        psplitFixpoint ctorShapes ctorBySpec sretPromoted nodes maxPasses 0 Dict.empty


{-| Returns the parameter-promotion table, by repeating `psplitOnePass` from
`prev` until a pass returns its input unchanged, with no pass limit
(plans/incremental-front-end-03-order-free-output.md B5). Each pass judges the
whole program against the table before it (Jacobi), so the result does not
depend on the order specs are visited in.

Each pass judges against the previous pass's table, which lets a parameter be
passed whole to a member's split position without disqualifying it, and lets a
call made inside a member's body, with one of the member's own split
parameters, justify its callee. A larger previous table only admits more, so
the table grows from pass to pass: every pass that changes it adds a member or
a split parameter, so it ends. Code generation consults the same table, so it
needs every member to qualify against the final one. More than `maxPasses`
passes (one per parameter of a define, plus one) could only come from a table
that does not grow monotonically, a compiler bug, and crash.

-}
psplitFixpoint : Mono.LayoutMap (List Mono.CtorShape) -> Kv Int Mono.CtorShape -> Kv Int Ctx.SretInfo -> Array (Maybe Mono.MonoNode) -> Int -> Int -> Dict.Dict Int Ctx.PsplitInfo -> Dict.Dict Int Ctx.PsplitInfo
psplitFixpoint ctorShapes ctorBySpec sretPromoted nodes maxPasses iter prev =
    let
        next =
            psplitOnePass ctorShapes ctorBySpec sretPromoted nodes prev
    in
    if next == prev then
        next

    else if iter > maxPasses then
        crash "psplit: the parameter-promotion table did not settle (non-monotone pass; plans/incremental-front-end-03-order-free-output.md B5)"

    else
        psplitFixpoint ctorShapes ctorBySpec sretPromoted nodes maxPasses (iter + 1) next


{-| Returns the members chosen by one pass of the parameter-promotion rule, judged
against `prev`, the table from the pass before.
-}
psplitOnePass : Mono.LayoutMap (List Mono.CtorShape) -> Kv Int Mono.CtorShape -> Kv Int Ctx.SretInfo -> Array (Maybe Mono.MonoNode) -> Dict.Dict Int Ctx.PsplitInfo -> Dict.Dict Int Ctx.PsplitInfo
psplitOnePass ctorShapes ctorBySpec sretPromoted nodes prev =
    let
        planForParam ( name, monoTy ) body =
            case monoTy of
                Mono.MTuple ts ->
                    let
                        layout =
                            Types.computeTupleLayout (Mono.tupleMap Hash.value ts)
                    in
                    if Expr.paramSplitAdmissible prev (Mono.tupleContainerKind ts) name body then
                        Just { spec = Ctx.SplitTuple layout, slotTypes = Mono.tupleToList (Types.tupleSlotTypes layout) }

                    else
                        Nothing

                Mono.MCustom _ _ _ ->
                    case Mono.layoutMapGet monoTy ctorShapes of
                        Just [ shape ] ->
                            if List.length shape.fieldTypes >= 2 && List.length shape.fieldTypes <= 6 then
                                let
                                    clayout =
                                        Types.computeCtorLayout shape
                                in
                                if Expr.paramSplitAdmissible prev (Mono.CustomContainer shape.name) name body then
                                    Just { spec = Ctx.SplitCtor clayout, slotTypes = Types.ctorSlotTypes clayout }

                                else
                                    Nothing

                            else
                                Nothing

                        _ ->
                            Nothing

                _ ->
                    Nothing

        candidates =
            Tuple.second
                (Array.foldl
                    (\maybeNode ( specId, acc ) ->
                        case maybeNode of
                            Just (Mono.MonoDefine (Mono.MonoClosure cinfo cbody _) _) ->
                                if
                                    not (List.isEmpty cinfo.params)
                                        && not (Kv.member specId sretPromoted)
                                then
                                    let
                                        plans =
                                            List.map (\p -> planForParam p cbody) cinfo.params
                                    in
                                    if List.any ((/=) Nothing) plans then
                                        ( specId + 1, Dict.insert specId { paramPlans = plans } acc )

                                    else
                                        ( specId + 1, acc )

                                else
                                    ( specId + 1, acc )

                            _ ->
                                ( specId + 1, acc )
                    )
                    ( 0, Dict.empty )
                    nodes
                )

        -- The node's own parameters that `prev` splits are already in pieces
        -- inside its worker, so passing one on counts like a literal.
        seedShapes specId node =
            case ( Dict.get specId prev, node ) of
                ( Just info, Mono.MonoDefine (Mono.MonoClosure cinfo _ _) _ ) ->
                    List.map2 Tuple.pair cinfo.params info.paramPlans
                        |> List.foldl
                            (\( ( pname, _ ), mPlan ) sh ->
                                case mPlan of
                                    Just plan ->
                                        Dict.insert pname (psplitPlanShape plan) sh

                                    Nothing ->
                                        sh
                            )
                            Dict.empty

                _ ->
                    Dict.empty

        justified =
            Tuple.second
                (Array.foldl
                    (\maybeNode ( specId, acc ) ->
                        case maybeNode of
                            Just node ->
                                ( specId + 1
                                , nodeExprs node
                                    |> List.foldl
                                        (\e acc2 ->
                                            Tuple.second
                                                (psplitScanExpr ctorBySpec sretPromoted candidates e ( seedShapes specId node, acc2 ))
                                        )
                                        acc
                                )

                            Nothing ->
                                ( specId + 1, acc )
                    )
                    ( 0, Set.empty )
                    nodes
                )
    in
    Dict.filter (\specId _ -> Set.member specId justified) candidates


{-| Returns the shape key of the value a parameter plan splits: `"t"` for a tuple,
or `"c:"` followed by the constructor name, paired with the number of fields.
-}
psplitPlanShape : Ctx.SlotPlan -> ( String, Int )
psplitPlanShape plan =
    case plan.spec of
        Ctx.SplitTuple layout ->
            ( "t", Mono.tupleArity layout.elements )

        Ctx.SplitCtor clayout ->
            ( "c:" ++ clayout.name, List.length clayout.fields )


{-| Walks `e` and adds to the justified set every candidate called with an
argument already in pieces at a split position (`psplitSiteHit`), returning the
updated shapes and justified set.

`shapes` maps a variable name to the shape key of the value it is bound to.
The walk is pre-order: a `let`'s value is scanned first, then its name is
recorded, then its body is scanned, so the calls in the body see the binding.
Otherwise scope is ignored, and a binding recorded in one branch stays visible
after it. This can only over-count, which is safe because the scan only decides
whether a worker is worth having; each call is checked exactly when it is
generated.

-}
psplitScanExpr :
    Kv Int Mono.CtorShape
    -> Kv Int Ctx.SretInfo
    -> Dict.Dict Int Ctx.PsplitInfo
    -> Mono.MonoExpr
    -> ( Dict.Dict String ( String, Int ), Set.Set Int )
    -> ( Dict.Dict String ( String, Int ), Set.Set Int )
psplitScanExpr ctorBySpec sretPromoted candidates e (( shapes, justified ) as acc) =
    let
        go e2 a =
            psplitScanExpr ctorBySpec sretPromoted candidates e2 a

        goList es a =
            List.foldl go a es
    in
    case e of
        Mono.MonoLet (Mono.MonoDef x rhs) body _ ->
            let
                ( _, j1 ) =
                    go rhs acc

                binderShape =
                    case psplitConstructShape ctorBySpec rhs of
                        Just sh ->
                            Just sh

                        Nothing ->
                            -- The result of a call to a result-promoted function
                            -- is bound as separate slots, so it counts too.
                            case rhs of
                                Mono.MonoCall _ (Mono.MonoVarGlobal _ sid _) _ _ _ ->
                                    Kv.get sid sretPromoted
                                        |> Maybe.map (\sinfo -> ( "t", Mono.tupleArity sinfo.layout.elements ))

                                _ ->
                                    Nothing

                shapes1 =
                    case binderShape of
                        Just sh ->
                            Dict.insert x sh shapes

                        Nothing ->
                            shapes
            in
            go body ( shapes1, j1 )

        Mono.MonoLet (Mono.MonoTailDef _ _ rhs) body _ ->
            go body (go rhs acc)

        Mono.MonoCall _ f args _ _ ->
            let
                accJ =
                    case f of
                        Mono.MonoVarGlobal _ fsid _ ->
                            case Dict.get fsid candidates of
                                Just info ->
                                    if psplitSiteHit ctorBySpec sretPromoted shapes info args then
                                        ( shapes, Set.insert fsid justified )

                                    else
                                        acc

                                Nothing ->
                                    acc

                        _ ->
                            acc
            in
            goList args (go f accJ)

        Mono.MonoClosure info body _ ->
            go body (goList (List.map (\( _, ce, _ ) -> ce) info.captures) acc)

        Mono.MonoTailCall _ args _ ->
            goList (List.map Tuple.second args) acc

        Mono.MonoIf branches final _ ->
            go final (List.foldl (\( c, b ) a -> go b (go c a)) acc branches)

        Mono.MonoDestruct _ inner _ ->
            go inner acc

        Mono.MonoCase _ _ decider jumps _ ->
            goList (List.map Tuple.second jumps) (psplitScanDecider ctorBySpec sretPromoted candidates decider acc)

        Mono.MonoList _ items _ ->
            goList items acc

        Mono.MonoRecordCreate fields _ ->
            goList (List.map Tuple.second fields) acc

        Mono.MonoRecordAccess inner _ _ ->
            go inner acc

        Mono.MonoRecordUpdate base updates _ ->
            goList (List.map Tuple.second updates) (go base acc)

        Mono.MonoTupleCreate _ elements _ ->
            goList (Mono.tupleToList elements) acc

        Mono.MonoLiteral _ _ ->
            acc

        Mono.MonoVarLocal _ _ ->
            acc

        Mono.MonoVarGlobal _ _ _ ->
            acc

        Mono.MonoVarKernel _ _ _ _ _ ->
            acc

        Mono.MonoUnit ->
            acc

        Mono.MonoAccessorValue _ _ _ ->
            acc


{-| Applies `psplitScanExpr` to every inline leaf of a `case` decision tree.
-}
psplitScanDecider :
    Kv Int Mono.CtorShape
    -> Kv Int Ctx.SretInfo
    -> Dict.Dict Int Ctx.PsplitInfo
    -> Mono.Decider Mono.MonoChoice
    -> ( Dict.Dict String ( String, Int ), Set.Set Int )
    -> ( Dict.Dict String ( String, Int ), Set.Set Int )
psplitScanDecider ctorBySpec sretPromoted candidates decider acc =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            psplitScanExpr ctorBySpec sretPromoted candidates e acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            psplitScanDecider ctorBySpec
                sretPromoted
                candidates
                failure
                (psplitScanDecider ctorBySpec sretPromoted candidates success acc)

        Mono.FanOut _ edges fallback ->
            psplitScanDecider ctorBySpec
                sretPromoted
                candidates
                fallback
                (List.foldl (\( _, d ) a -> psplitScanDecider ctorBySpec sretPromoted candidates d a) acc (NE.toList edges))


{-| Tells whether a call passing `args` to a candidate with plans `info` justifies
it: at least one split position receives a matching tuple literal or
constructor call, a variable whose entry in `shapes` matches, or, for a tuple
position, a direct call to a result-promoted function of the same arity. The
last compares arity only.
-}
psplitSiteHit : Kv Int Mono.CtorShape -> Kv Int Ctx.SretInfo -> Dict.Dict String ( String, Int ) -> Ctx.PsplitInfo -> List Mono.MonoExpr -> Bool
psplitSiteHit ctorBySpec sretPromoted shapes info args =
    List.map2 Tuple.pair info.paramPlans args
        |> List.any
            (\( mPlan, arg ) ->
                case mPlan of
                    Just plan ->
                        case psplitConstructShape ctorBySpec arg of
                            Just sh ->
                                psplitShapeMatches plan sh

                            Nothing ->
                                case arg of
                                    Mono.MonoVarLocal v _ ->
                                        Dict.get v shapes
                                            |> Maybe.map (psplitShapeMatches plan)
                                            |> Maybe.withDefault False

                                    Mono.MonoCall _ (Mono.MonoVarGlobal _ sid2 _) _ _ _ ->
                                        case ( plan.spec, Kv.get sid2 sretPromoted ) of
                                            ( Ctx.SplitTuple layout, Just sinfo ) ->
                                                Mono.tupleArity sinfo.layout.elements == Mono.tupleArity layout.elements

                                            _ ->
                                                False

                                    _ ->
                                        False

                    Nothing ->
                        False
            )


{-| Returns the shape key of `e` when it is a tuple literal, or a call to a
constructor in `ctorBySpec` passing all its fields; otherwise `Nothing`.
-}
psplitConstructShape : Kv Int Mono.CtorShape -> Mono.MonoExpr -> Maybe ( String, Int )
psplitConstructShape ctorBySpec e =
    case e of
        Mono.MonoTupleCreate _ es _ ->
            Just ( "t", Mono.tupleArity es )

        Mono.MonoCall _ (Mono.MonoVarGlobal _ sid _) cargs _ _ ->
            case Kv.get sid ctorBySpec of
                Just shape ->
                    if List.length cargs == List.length shape.fieldTypes then
                        Just ( "c:" ++ shape.name, List.length cargs )

                    else
                        Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Tells whether a shape key is the shape `plan` splits: the same kind, the same
constructor name for a constructor, and the same number of fields.
-}
psplitShapeMatches : Ctx.SlotPlan -> ( String, Int ) -> Bool
psplitShapeMatches plan ( tag, n ) =
    case plan.spec of
        Ctx.SplitTuple layout ->
            tag == "t" && n == Mono.tupleArity layout.elements

        Ctx.SplitCtor clayout ->
            tag == ("c:" ++ clayout.name) && n == List.length clayout.fields


{-| Returns the shape of every `MonoCtor` node (enum nodes are not included), by
SpecId.
-}
buildCtorBySpec : Array (Maybe Mono.MonoNode) -> Kv Int Mono.CtorShape
buildCtorBySpec nodes =
    Tuple.second
        (Array.foldl
            (\maybeNode ( specId, acc ) ->
                case maybeNode of
                    Just (Mono.MonoCtor _ shape _) ->
                        ( specId + 1, Kv.insert specId shape acc )

                    _ ->
                        ( specId + 1, acc )
            )
            ( 0, Kv.empty )
            nodes
        )


{-| Returns `ConstThunks.report` for this graph, computed from the same inputs
code generation gives `ConstThunks.build`.
-}
constThunkReport : Config.EcoConfig -> Mono.MonoGraph -> String
constThunkReport ecoConfig (Mono.MonoGraph { nodes, main, registry }) =
    ConstThunks.report ecoConfig.constThunks
        registry
        (Ctx.buildSignatures nodes)
        nodes
        main
        (buildNullConsBySpec nodes)
        (buildConstCtorBySpec nodes)


{-| Returns the specs of `Maybe`'s `Nothing`, by SpecId, each mapped to the name
`"Nothing"`, so that a reference to one can be emitted as the constant instead
of a call.

`Nothing` is not a null-cons constructor (see `Compiler.IR.Runtime.CtorTag`), so
`buildNullConsBySpec` leaves it out, but its spec's whole body is a constant
all the same. `Nothing` is never an enum (`Maybe` has `Just a`), so only
constructor nodes are looked at.

-}
buildConstCtorBySpec : Array (Maybe Mono.MonoNode) -> Kv Int String
buildConstCtorBySpec nodes =
    Tuple.second
        (Array.foldl
            (\maybeNode ( specId, acc ) ->
                ( specId + 1
                , case maybeNode of
                    Just (Mono.MonoCtor home shape _) ->
                        if List.isEmpty shape.fieldTypes && isMaybeNothing home shape.name then
                            Kv.insert specId "Nothing" acc

                        else
                            acc

                    _ ->
                        acc
                )
            )
            ( 0, Kv.empty )
            nodes
        )


{-| The null word of each nullary constructor spec whose type is nullable
(`repr.nullable`), by SpecId.
-}
buildNullWordBySpec : Mono.LayoutMap Mono.NullableInfo -> Array (Maybe Mono.MonoNode) -> Kv Int Mono.NullWord
buildNullWordBySpec nullable nodes =
    Tuple.second
        (Array.foldl
            (\maybeNode ( specId, acc ) ->
                ( specId + 1
                , case maybeNode of
                    Just (Mono.MonoCtor _ shape t) ->
                        case ( shape.fieldTypes, Mono.layoutMapGet t nullable ) of
                            ( [], Just info ) ->
                                Kv.insert specId info.nullWord acc

                            _ ->
                                acc

                    _ ->
                        acc
                )
            )
            ( 0, Kv.empty )
            nodes
        )


{-| Tells whether the constructor `ctorName` of module `home` is `Maybe`'s
`Nothing`, judged by the module as well as the name, so that a program's own
constructor named `Nothing` does not count.
-}
isMaybeNothing : ModuleName.Canonical -> Name.Name -> Bool
isMaybeNothing home ctorName =
    ctorName == "Nothing" && CtorTag.isEmbeddedConstantCtor home ctorName


{-| Returns the tag of every spec that is a null-cons constant, by SpecId: each
nullary constructor node that `CtorTag.embedsAsNullCons` accepts, judged by
the node's home module and the constructor's name, and each enum node
(no enum is one of the embedded constants, see `Functions.generateEnum`). A
reference to one can then be emitted as the constant instead of a call.

The tag is taken from the node as it is. Whether it fits in a null-cons
constant is not checked here.

-}
buildNullConsBySpec : Array (Maybe Mono.MonoNode) -> Kv Int Int
buildNullConsBySpec nodes =
    Tuple.second
        (Array.foldl
            (\maybeNode ( specId, acc ) ->
                ( specId + 1
                , case maybeNode of
                    Just (Mono.MonoCtor home shape _) ->
                        if List.isEmpty shape.fieldTypes && CtorTag.embedsAsNullCons home shape.name then
                            Kv.insert specId shape.tag acc

                        else
                            acc

                    Just (Mono.MonoEnum _ _ tag _) ->
                        Kv.insert specId tag acc

                    _ ->
                        acc
                )
            )
            ( 0, Kv.empty )
            nodes
        )


{-| The constructor census table of the program as `CtorCensus.render`
writes it, for the file named by `repr.census`.
-}
ctorCensusText : Config.EcoConfig -> Mono.MonoGraph -> String
ctorCensusText ecoConfig monoGraph =
    CtorCensus.render (ctorCensusTable ecoConfig monoGraph)


{-| The `$hashed` worker promotion of the program
(`Compiler.GenerateMlir.HashedSpine.promote`), leaving out the specs that have a
`$sret` or `$psplit` worker: their entry points do not take or return the plain
ABI a worker copies.
-}
hashedPromotion : Config.EcoConfig -> Array (Maybe Mono.MonoNode) -> Kv Int Mono.CtorShape -> Kv Int Ctx.SretInfo -> Dict.Dict Int Ctx.PsplitInfo -> HashedSpine.Promotion
hashedPromotion ecoConfig nodes ctorBySpec sretPromoted psplitPromoted =
    HashedSpine.promote ecoConfig
        nodes
        ctorBySpec
        (\specId -> Kv.member specId sretPromoted || Dict.member specId psplitPromoted)


{-| The census of the program's `Hash.hashed` call sites and `$hashed` workers
(`Compiler.GenerateMlir.HashedSpine.census`), one line per count, for the
`hashedCensus` report.
-}
hashedCensusReport : Config.EcoConfig -> Mono.MonoGraph -> String
hashedCensusReport ecoConfig (Mono.MonoGraph { nodes, ctorShapes }) =
    let
        ctorBySpec =
            buildCtorBySpec nodes

        sretPromoted =
            buildSretPromoted ecoConfig ctorShapes ctorBySpec nodes

        psplitPromoted =
            buildPsplitPromoted ecoConfig ctorShapes ctorBySpec sretPromoted nodes
    in
    HashedSpine.census nodes ctorBySpec (hashedPromotion ecoConfig nodes ctorBySpec sretPromoted psplitPromoted)
