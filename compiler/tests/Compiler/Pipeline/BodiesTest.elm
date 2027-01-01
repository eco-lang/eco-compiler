module Compiler.Pipeline.BodiesTest exposing (suite)

{-| A build that follows an edit decodes the bodies of some modules only and runs the passes on
them (`Compiler.Pipeline.Bodies`). The tests establish:

  - For every program of `SourceIR.Suite.StandardTestSuites`, followed by itself: no module is decoded,
    and each module that is asked for after that comes out as in the whole program.
  - For programs of four modules, of which one is edited: which modules are decoded, and that
    everything that is there is as in the whole program after the edit.
  - The file of each of those programs' modules gives the program that its graph gives, with the same ids
    after the passes.
  - The solver gives back the same for both, with the files of the build before: the state file, the
    definitions file, the hash of the program and the symbols.

An edit of a library must have the modules decoded that read something else of it after the edit, and
no others: another target of an alias, also through an alias in between, and another number of parameters.

-}

import Builder.GraphAssembly as GA
import Array
import Bytes exposing (Bytes)
import Bytes.Decode
import Compiler.Config as Config
import Compiler.Elm.Interface.Basic as Basic
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.ModuleFile as ModuleFile
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.Stub as Stub
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.TypeSubst as TypeSubst
import Compiler.Nitpick.Debug as Nitpick
import Compiler.PackageCompilation as PackageCompilation
import Compiler.Pipeline.Bodies as Bodies
import Compiler.Pipeline.Steps as Steps
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.EtaExpand as EtaExpand
import Compiler.PreMono.AssignMVarIdsHelpers as Helpers
import Data.Map as DMap
import Dict exposing (Dict)
import Eco.Hash
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Bodies on demand"
        (StandardTestSuites.expectSuite expectNothingDecoded "decodes nothing when nothing changed, and then what is asked for"
            :: StandardTestSuites.expectSuite expectFromFile "has the same program from the module's file"
            :: List.map editTest edits
        )


expectNothingDecoded : Src.Module -> Expectation
expectNothingDecoded srcModule =
    case Pipeline.runToTypedOpt srcModule of
        Err e ->
            Expect.fail e

        Ok { canonical, localGraph } ->
            let
                graph : TOpt.GlobalGraph SharedType.Var
                graph =
                    Helpers.decodedGraph (Pipeline.localGraphToGlobalGraph localGraph)

                (Can.Module { name }) =
                    canonical
            in
            case fileOf srcModule name graph of
                Err e ->
                    Expect.fail e

                Ok files ->
                    Expect.all
                        [ \_ -> expectSame name graph (Bodies.prepare { rows = DefFacts.rowsOf files.definitions, artefact = \_ -> "one" } (programOf name graph)) []
                        , \_ -> expectSameRun srcModule files (\_ -> "one") name graph [] 0
                        ]
                        ()


{-| Expects that the file of the module gives the program that its graph gives: what the stub has, and the nodes after the passes, with their ids.
-}
expectFromFile : Src.Module -> Expectation
expectFromFile srcModule =
    case Pipeline.runToTypedOpt srcModule of
        Err e ->
            Expect.fail e

        Ok { canonical, localGraph } ->
            let
                typeEnv : TypeEnv.ModuleTypeEnv
                typeEnv =
                    TypeEnv.fromCanonical [] canonical

                bytes : Bytes
                bytes =
                    ModuleFile.encode { typedGraph = localGraph, typeEnv = typeEnv }

                nothing : TOpt.GlobalGraph SharedType.Var
                nothing =
                    TOpt.GlobalGraph DMap.empty Dict.empty DMap.empty DMap.empty

                wholeGraph : Maybe (TOpt.GlobalGraph SharedType.Var)
                wholeGraph =
                    Bytes.Decode.decode TMod.sharedModuleArtifactDecoder bytes
                        |> Maybe.map (\read -> GA.addTypedLocalGraph read.typedGraph nothing)

                fromStub : Maybe Bodies.Stubs
                fromStub =
                    ModuleFile.open bytes
                        |> Maybe.andThen (\file -> Bodies.withModule file (Bodies.noModules nothing DMap.empty))
                        |> Maybe.map Tuple.second
            in
            case ( wholeGraph, fromStub ) of
                ( Just graph, Just stubs ) ->
                    let
                        program : Bodies.Program
                        program =
                            Bodies.programOf Pipeline.productionConfig typeEnv.home stubs
                    in
                    Expect.all
                        [ \_ -> Expect.equal True (( stubs.outside, stubs.whole ) == AssignMVarIds.leavingOut (\_ -> True) graph)
                        , \_ ->
                            Expect.equal
                                (Nitpick.typedDebugModules (case typeEnv.home of ModuleName.Canonical pkg _ -> pkg) graph)
                                (List.map (\(ModuleName.Canonical _ name) -> name) stubs.debug)
                        , \_ -> expectSame typeEnv.home graph (Bodies.prepare { rows = Dict.empty, artefact = \_ -> "" } program) (Dict.keys (homesOf graph))
                        ]
                        ()

                _ ->
                    Expect.fail "the file cannot be read"


{-| Expects that what was decoded are the modules `expected`, and that what is there then, and each
other module when it is asked for, is as in the whole program.
-}
expectSame : ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> Result String Bodies.Decoded -> List String -> Expectation
expectSame home graph result expected =
    case result of
        Err e ->
            Expect.fail e

        Ok decoded ->
            let
                whole : Steps.PreMono
                whole =
                    Steps.preMono Pipeline.productionConfig (Steps.prepareRoot Pipeline.productionConfig home graph)

                wholeNodes =
                    nodesOf whole.assigned.graph

                factsOf : Steps.PreMono -> TOpt.Global -> List Int
                factsOf pre =
                    Maybe.withDefault (\_ -> []) pre.etaFacts

                isOther : Dict String () -> TOpt.Global -> Bool
                isOther modules (TOpt.Global h _) =
                    not (Dict.member (DefFacts.moduleKey h) modules)

                unlikeNodes : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId) -> DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId) -> List String
                unlikeNodes nodes ofWhole =
                    DMap.toList nodes
                        |> List.filter (\( g, node ) -> DMap.get TOpt.toComparableGlobal g ofWhole /= Just node)
                        |> List.map (\( g, _ ) -> TOpt.toComparableGlobal g)

                unlike : Steps.PreMonoWithout -> List String
                unlike part =
                    List.map ((++) "node ") (unlikeNodes (nodesOf part.passed.assigned.graph) wholeNodes)
                        ++ (DMap.toList wholeNodes
                                |> List.filter (\( g, _ ) -> factsOf part.passed g /= factsOf whole g)
                                |> List.map (\( g, _ ) -> "facts " ++ TOpt.toComparableGlobal g)
                           )
                        ++ (DMap.toList part.outside
                                |> List.filter (\( _, shape ) -> List.any (isUnlikeClass part.passed) (variablesOf shape))
                                |> List.map (\( g, _ ) -> "class " ++ TOpt.toComparableGlobal g)
                           )

                isUnlikeClass : Steps.PreMono -> TypeIds.MVarId -> Bool
                isUnlikeClass part id =
                    Dict.get (Engine.mvarIdKey id) part.assigned.mvarState.superVars /= Dict.get (Engine.mvarIdKey id) whole.assigned.mvarState.superVars

                others : List String
                others =
                    Dict.keys (Dict.diff (homesOf graph) decoded.modules)

                prepared : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
                prepared =
                    nodesOf (Steps.prepareRoot Pipeline.productionConfig home graph).graph

                decode : Dict String () -> Result String Bodies.More
                decode =
                    Bodies.decodeWith (programOf home graph) decoded

                classesOf : Dict String () -> Dict Int Vars.SuperType
                classesOf modules =
                    let
                        numbering : AssignMVarIds.Numbering
                        numbering =
                            AssignMVarIds.numbering whole.assigned.mvarState

                        numbers : List Int
                        numbers =
                            DMap.toList wholeNodes
                                |> List.filter (\( g, _ ) -> not (isOther modules g))
                                |> List.filterMap (\( TOpt.Global h _, _ ) -> Dict.get (ModuleName.toComparableCanonical h) numbering.modules)
                    in
                    Dict.filter (\id _ -> List.member (modBy numbering.step id) numbers) whole.assigned.mvarState.superVars

                -- What is not as in the whole program: a node, one that is missing, or one that is too many, before and after the passes, and a class.
                unlikeMore : Dict String () -> Bodies.More -> List String
                unlikeMore modules part =
                    let
                        here : DMap.Dict String TOpt.Global a -> DMap.Dict String TOpt.Global a
                        here =
                            DMap.filter (\g _ -> not (isOther modules g))
                    in
                    List.map ((++) "before ") (unlikeNodes part.before prepared)
                        ++ List.map ((++) "after ") (unlikeNodes part.after wholeNodes)
                        ++ List.map ((++) "missing before ") (unlikeNodes (here prepared) part.before)
                        ++ List.map ((++) "missing after ") (unlikeNodes (here wholeNodes) part.after)
                        ++ List.map ((++) "of another module ") (DMap.toList (DMap.filter (\g _ -> isOther modules g) part.after) |> List.map (Tuple.first >> TOpt.toComparableGlobal))
                        ++ (if part.classes == classesOf modules then
                                []

                            else
                                [ "the classes of the type variables" ]
                           )

                -- The modules one by one, and all of them at once.
                asked : List ( List String, Result String (List String) )
                asked =
                    (others :: List.map List.singleton others)
                        |> List.map
                            (\keys ->
                                let
                                    modules : Dict String ()
                                    modules =
                                        Dict.fromList (List.map (\key -> ( key, () )) keys)
                                in
                                ( keys, decode modules |> Result.map (unlikeMore modules) )
                            )
            in
            Expect.all
                [ \_ -> Dict.keys decoded.modules |> Expect.equal expected
                , \_ -> unlike decoded.program |> Expect.equal []
                , \_ -> asked |> Expect.equal (List.map (\( keys, _ ) -> ( keys, Ok [] )) asked)
                ]
                ()


{-| The type variables of the types that a stub has of a definition.
-}
variablesOf : Stub.Shape TypeIds.MVarId -> List TypeIds.MVarId
variablesOf shape =
    case shape of
        Stub.Whole _ ->
            []

        Stub.Body definition ->
            TypeSubst.collectMVarIds definition.tipe []

        Stub.Group cycle ->
            List.foldl (\member -> TypeSubst.collectMVarIds member.tipe) [] (cycle.values ++ cycle.functions)


homesOf : TOpt.GlobalGraph id -> Dict String ()
homesOf graph =
    DMap.foldl (\(TOpt.Global home _) _ -> Dict.insert (DefFacts.moduleKey home) ()) Dict.empty (nodesOf graph)


nodesOf : TOpt.GlobalGraph id -> DMap.Dict String TOpt.Global (TOpt.Node id)
nodesOf (TOpt.GlobalGraph nodes _ _ _) =
    nodes


{-| The program as its stubs have it, with the bodies of each module behind a function.
-}
programOf : ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> Bodies.Program
programOf home graph =
    let
        ( outside, whole ) =
            AssignMVarIds.leavingOut (\_ -> True) graph
    in
    { config = Pipeline.productionConfig
    , rootHome = home
    , whole = whole
    , outside = outside
    , bodies =
        \key ->
            DMap.toList (nodesOf graph)
                |> List.filter
                    (\( TOpt.Global h _, node ) ->
                        (DefFacts.moduleKey h == key)
                            && (case Stub.shapeOf h node of
                                    Stub.Whole _ ->
                                        False

                                    _ ->
                                        True
                               )
                    )
                |> Just
    }


{-| The solver gives back of a program without most bodies what it gives back of the whole program, with the files of an
earlier build. `expected` are the modules that are decoded before the run, and `late` is how many more are decoded in it.
-}
expectSameRun : Src.Module -> Files -> (String -> String) -> ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> List String -> Int -> Expectation
expectSameRun srcModule files artefact home graph expected late =
    let
        config : Config.EcoConfig
        config =
            Pipeline.productionConfig

        given : Bodies.Rows
        given =
            { rows = DefFacts.rowsOf files.definitions, artefact = artefact }

        program : Bodies.Program
        program =
            programOf home graph

        whole : Result String Ran
        whole =
            let
                prepared =
                    Steps.prepareRoot config home graph

                pre =
                    Steps.preMono config prepared
            in
            Pipeline.runSolverOn config
                { mode = Config.CacheOn
                , bytes = Just files.state
                , identify = True
                , leave = False
                , without = Engine.nothingWithout
                , definitions =
                    Maybe.map
                        (\eta ->
                            { artefact = artefact
                            , node = \g -> DMap.get TOpt.toComparableGlobal g (nodesOf prepared.graph)
                            , eta = eta
                            , numbering = AssignMVarIds.numbering pre.assigned.mvarState
                            , besideDiffers = \_ -> []
                            , bytes = Just files.definitions
                            }
                        )
                        pre.etaFacts
                }
                pre.assigned
                srcModule
                |> Result.map ranOf

        onDemand : Result String ( List String, Ran )
        onDemand =
            Bodies.prepare given program
                |> Result.andThen
                    (\decoded ->
                        let
                            input =
                                Bodies.solverInput (Just files.definitions) given program decoded
                        in
                        Pipeline.runSolverOn config
                            { mode = Config.CacheOn, bytes = Just files.state, identify = True, leave = False, without = input.without, definitions = input.definitions }
                            decoded.program.passed.assigned
                            srcModule
                            |> Result.map (ranOf >> Tuple.pair (Dict.keys decoded.modules))
                    )
    in
    Expect.all
        [ \_ -> Bodies.prepare given program |> Result.map (wrongParameters given program home graph) |> Expect.equal (Ok [])
        , \_ -> Result.map (Tuple.second >> .text) onDemand |> Expect.equal (Result.map .text whole)
        , \_ -> Result.map Tuple.first onDemand |> Expect.equal (Ok expected)
        , \_ -> Result.map (Tuple.second >> .bodies) onDemand |> Expect.equal (Ok late)
        , \_ -> Result.map (Tuple.second >> .forNames) onDemand |> Expect.equal (Ok 0)
        , \_ ->
            if List.isEmpty expected then
                -- Checking the records reads no body.
                Result.map (Tuple.second >> .targetBodies) onDemand |> Expect.equal (Ok 0)

            else
                Expect.pass
        ]
        ()


{-| The functions without a body of which the solver is told another number of parameters than they have in the whole program after the passes.
-}
wrongParameters : Bodies.Rows -> Bodies.Program -> ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> Bodies.Decoded -> List String
wrongParameters given program home graph decoded =
    let
        real : Dict String Int
        real =
            nodesOf (Steps.preMono Pipeline.productionConfig (Steps.prepareRoot Pipeline.productionConfig home graph)).assigned.graph
                |> DMap.toList
                |> List.concatMap (\( (TOpt.Global h _) as g, node ) -> parametersIn h g node)
                |> Dict.fromList

        parametersIn : ModuleName.Canonical -> TOpt.Global -> TOpt.Node TypeIds.MVarId -> List ( String, Int )
        parametersIn h g node =
            case node of
                TOpt.Define body _ _ ->
                    [ ( BodyHash.globalName g, written body ) ]

                TOpt.TrackedDefine _ body _ _ ->
                    [ ( BodyHash.globalName g, written body ) ]

                TOpt.Cycle _ _ functions _ ->
                    List.map
                        (\def ->
                            case def of
                                TOpt.Def _ name body _ ->
                                    ( BodyHash.globalName (TOpt.Global h name), written body )

                                TOpt.TailDef _ name args _ _ _ ->
                                    ( BodyHash.globalName (TOpt.Global h name), List.length args )
                        )
                        functions

                _ ->
                    []

        written : TOpt.Expr TypeIds.MVarId -> Int
        written body =
            case body of
                TOpt.Function _ params _ _ ->
                    List.length params

                TOpt.TrackedFunction _ params _ _ ->
                    List.length params

                _ ->
                    0
    in
    DMap.toList (Bodies.solverInput Nothing given program decoded).without.outside
        |> List.concatMap (\( g, shape ) -> EtaExpand.functionsOf g shape)
        |> List.filterMap
            (\( g, _, callee ) ->
                if Dict.get (BodyHash.globalName g) real == Just callee.arity then
                    Nothing

                else
                    Just (BodyHash.globalName g ++ ": " ++ String.fromInt callee.arity)
            )


{-| What a run gives back, as far as a later step or a later build reads it.
-}
type alias Ran =
    { text : List String
    , bodies : Int -- the modules that the run had decoded
    , targetBodies : Int -- the bodies that it read for the facts of a record
    , forNames : Int -- the modules that it had decoded for the names of members only
    }


ranOf : ( Mono.MonoGraph, SpecState.Output ) -> Ran
ranOf ( Mono.MonoGraph g, out ) =
    let
        hashOf : Maybe Bytes -> String
        hashOf =
            Maybe.map Eco.Hash.bytes128 >> Maybe.withDefault "unchanged"

        count : String -> Int
        count name =
            List.filter (Tuple.first >> (==) name) out.counts |> List.map Tuple.second |> List.head |> Maybe.withDefault -1
    in
    { text =
        [ "state " ++ hashOf out.bytes
        , "definitions " ++ hashOf out.definitions
        , "program " ++ Maybe.withDefault "none" out.program
        , "symbols " ++ String.join " " (Array.toList g.registry.symbols)
        , "computed " ++ String.join " " out.computed
        ]
    , bodies = count "decodedLate"
    , targetBodies = count "targetBodies"
    , forNames = count "decodedForParts" + Maybe.withDefault 0 (Dict.get "decodedForNames" g.nameCensus)
    }


type alias Files =
    { state : Bytes, definitions : Bytes }


{-| The files of a run on `graph`. The module is there for its types only.
-}
fileOf : Src.Module -> ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> Result String Files
fileOf srcModule home graph =
    Pipeline.runSolverWithStateOf (\_ -> { home = home, graph = graph }) Pipeline.productionConfig { mode = Config.CacheOn, bytes = Nothing, artefact = "one", definitions = Nothing } srcModule
        |> Result.andThen (\( _, out ) -> Result.fromMaybe "no files" (Maybe.map2 Files out.bytes out.definitions))



-- ====== EDITS ======


{-| A program of the modules `Lib`, `Mid` and `Test` of elm/core, which is a package without default imports, of which `Lib` is edited, with the modules that have to be decoded.
-}
type alias Edit =
    { name : String
    , lib : String
    , edited : String
    , mid : String
    , decoded : List String
    , late : Int -- how many more modules the solver has decoded
    }


edits : List Edit
edits =
    [ { name = "a body"
      , lib = lib "first" "first x y = x"
      , edited = lib "first" "first x y = y"
      , mid = mid "Lib.pick"
      , decoded = [ "Lib" ]
      , late = 0
      }
    , { name = "the target of an alias"
      , lib = lib "first" "first x y = x"
      , edited = lib "second" "first x y = x"
      , mid = mid "Lib.pick"
      , decoded = [ "Lib", "Mid", "Test" ]
      , late = 0
      }
    , { name = "the target of an alias that a body calls"
      , lib = lib "first" "first x y = x"
      , edited = lib "second" "first x y = x"
      , mid = mid "\\x y -> Lib.pick x (y + 1)"
      , decoded = [ "Lib", "Mid" ]
      , late = 0
      }
    , { name = "the number of parameters"
      , lib = lib "first" "first x y = x"
      , edited = lib "first" "first x = \\y -> List.foldl (+) x [ y, x ]"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib", "Mid" ]
      , late = 0
      }
    , { name = "a number of parameters that stays"
      , lib = lib "first" "first x y = x"
      , edited = lib "first" "first a b = a + b"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 0
      }
    , { name = "a known function of a module that is not decoded"
      , lib = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y ]"
      , edited = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y, \\y -> y ]"
      , mid = mid "\\x y -> case ( Lib.held x, [ Far.far ] ) of\n    ( f :: _, g :: _ ) -> g (f y) x\n    _ -> y"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a definition that the passes expand in a module that is decoded late"
      , lib = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y ]"
      , edited = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y, \\y -> y ]"
      , mid = mid "\\x y -> case Lib.held x of\n    f :: _ -> plus (f y)\n    _ -> y\n\nplus : Int -> Int\nplus = Far.far 1"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a definition that the passes expand by a module that is decoded before, in a module that is decoded late"
      , lib = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y ]"
      , edited = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y, \\y -> y ]"
      , mid = mid "\\x y -> case Lib.held x of\n    f :: _ -> plus (f y)\n    _ -> y\n\nplus : Int -> Int\nplus = Lib.first 1"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "functions that call each other in a module that is decoded late"
      , lib = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y ]"
      , edited = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y, \\y -> y ]"
      , mid = mid "\\x y -> if x > 10 then y else other (x + 1) y\n\nother : Int -> Int -> Int\nother x y = case Lib.held x of\n    f :: _ -> again x (f y)\n    _ -> y"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a function of a module that is not decoded at a new type"
      , lib = lib "first" "first x y = Far.same x y + y"
      , edited = lib "first" "first x y = if Far.same (x > y) True then x else y"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a function of a module that is not decoded that nothing used"
      , lib = lib "first" "first x y = Far.far x y + y"
      , edited = lib "first" "first x y = Far.same x y + y"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "functions of a module that is not decoded that call each other, at a new type"
      , lib = lib "first" "first x y = Far.ping 3 x + y"
      , edited = lib "first" "first x y = if Far.ping 3 (x > y) then x else y"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a known function in a module that is not decoded, at a new type"
      , lib = lib "first" "first x y = Far.use Far.same x y + y"
      , edited = lib "first" "first x y = if Far.use Far.same (x > y) True then x else y"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a known function in a module that is not decoded, for the first time"
      , lib = lib "first" "first x y = Far.far x y + y"
      , edited = lib "first" "first x y = Far.use Far.same x y + y"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a lambda that captures a function in a body that is decoded late"
      , lib = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y ]"
      , edited = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y, \\y -> y ]"
      , mid = mid "\\x y -> case Lib.held x of\n    f :: _ -> apply (\\c d -> f (c + d)) x y\n    _ -> y\n\napply : (Int -> Int -> Int) -> Int -> Int -> Int\napply f a b = f (b + 1) a"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a number that nothing fixes in a body that is decoded late"
      , lib = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y ]"
      , edited = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y, \\y -> y ]"
      , mid = mid "\\x y -> case Lib.held x of\n    f :: _ -> f (Far.size (\\n -> n + n))\n    _ -> y"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a function without parameters of a module that is not decoded, as a value"
      , lib = lib "first" "first x y = Far.far x y + y"
      , edited = lib "first" "first x y = Far.call Far.slow x + y"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a function of a module that is not decoded with many types"
      , lib = lib "first" "first x y = Far.size [ x ] + y"
      , edited = lib "first" "first x y = y + Far.size [ x ] + Far.size [[ x ]] + Far.size [[[ x ]]] + Far.size [[[[ x ]]]] + Far.size [[[[[ x ]]]]] + Far.size [[[[[[ x ]]]]]] + Far.size [[[[[[[ x ]]]]]]] + Far.size [[[[[[[[ x ]]]]]]]] + Far.size [[[[[[[[[ x ]]]]]]]]]"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a function of a module that is not decoded that gets more parameters than predicted, for the first time"
      , lib = lib "first" "first x y = Far.far x y + y"
      , edited = lib "first" "first x y = case Far.copy x y 3 of\n    ( _, r ) -> r"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a function of a module that is not decoded that gets more parameters than predicted, from another definition"
      , lib = lib "first" "first x y = case Far.copy x y 3 of\n    ( _, r ) -> r"
      , edited = lib "first" "first x y = case Far.copy x (y + 1) 3 of\n    ( r, _ ) -> r"
      , mid = mid "\\x y -> Lib.first x (y + 1)"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "the lambdas in a function's result"
      , lib = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y ]"
      , edited = lib "first" "first x y = x\n\nheld : Int -> List (Int -> Int)\nheld x = [ \\y -> x + y, \\y -> y ]"
      , mid = mid "\\x y -> case Lib.held x of\n    f :: _ -> f y\n    _ -> y"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a function that a parameter is known to be"
      , lib = lib "first" "first x y = x"
      , edited = lib "first" "first x y = y"
      , mid = mid "\\x y -> apply Lib.first x y\n\napply : (Int -> Int -> Int) -> Int -> Int -> Int\napply f a b = f (b + 1) a"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a number in a body that is decoded late"
      , lib = lib "first" "first x y = x"
      , edited = lib "first" "first x y = y"
      , mid = mid "\\x y -> apply Lib.first x (twice y)\n\ntwice : number -> number\ntwice n = n + n\n\napply : (Int -> Int -> Int) -> Int -> Int -> Int\napply f a b = f (twice b) a"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a number in a let of a body that is decoded late"
      , lib = lib "first" "first x y = x"
      , edited = lib "first" "first x y = y"
      , mid = mid "\\x y -> let dbl n = n + n in apply Lib.first x (if dbl 1 > dbl 2 then y else x)\n\napply : (Int -> Int -> Int) -> Int -> Int -> Int\napply f a b = f (b + 1) a"
      , decoded = [ "Lib" ]
      , late = 1
      }
    , { name = "a lambda that captures in a body that is decoded late"
      , lib = lib "first" "first x y = x"
      , edited = lib "first" "first x y = y"
      , mid = mid "\\x y -> apply (\\a b -> Lib.first a (b + x)) x y + apply Lib.first x y\n\napply : (Int -> Int -> Int) -> Int -> Int -> Int\napply f a b = f (b + 1) a"
      , decoded = [ "Lib" ]
      , late = 1
      }
    ]


lib : String -> String -> String
lib target first =
    String.join "\n"
        [ "module Lib exposing (..)"
        , "import Basics exposing (..)"
        , "import List"
        , "import Far"
        , "pick : Int -> Int -> Int"
        , "pick = " ++ target
        , "first : Int -> Int -> Int"
        , first
        , "second : Int -> Int -> Int"
        , "second x y = y"
        , ""
        ]


{-| A module that no edit concerns.
-}
far : String
far =
    String.join "\n"
        [ "module Far exposing (..)"
        , "import Basics exposing (..)"
        , "far : Int -> Int -> Int"
        , "far x y = x + x + y"
        , "same : a -> a -> a"
        , "same x y = x"
        , "use : (a -> a -> a) -> a -> a -> a"
        , "use f x y = f y x"
        , "slow : Int -> Int"
        , "slow = let k = ping 3 4 in (\\y -> y + k)"
        , "call : (Int -> Int) -> Int -> Int"
        , "call f y = f y"
        , "size : a -> Int"
        , "size x = 1"
        , "ping : Int -> a -> a"
        , "ping n x = if n > 0 then pong (n - 1) x else x"
        , "pong : Int -> a -> a"
        , "pong n x = if n > 0 then ping (n - 1) x else x"

        -- As written `copy` has two parameters, and after the passes three. The η-expansion predicts two: it takes the call of `copyHelp` for work, which
        -- it is not any more once `copyHelp` has a third parameter too.
        , "copy : Int -> Int -> Int -> ( Int, Int )"
        , "copy x y = andThen (\\c -> andThen (\\_ -> done c) (put y)) (copyHelp x y)"
        , "copyHelp : Int -> Int -> Int -> ( Int, Int )"
        , "copyHelp x y = andThen (\\n -> if n > x then done y else andThen (\\_ -> copyHelp x (y - 1)) (put (n + 1))) get"
        , "andThen : (a -> Int -> ( Int, b )) -> (Int -> ( Int, a )) -> Int -> ( Int, b )"
        , "andThen f act s = case act s of"
        , "    ( s1, a ) -> f a s1"
        , "done : a -> Int -> ( Int, a )"
        , "done a s = ( s, a )"
        , "put : Int -> Int -> ( Int, Int )"
        , "put n s = ( n, s )"
        , "get : Int -> ( Int, Int )"
        , "get s = ( s, s )"
        , ""
        ]


mid : String -> String
mid again =
    String.join "\n"
        [ "module Mid exposing (..)"
        , "import Basics exposing (..)"
        , "import Lib"
        , "import Far"
        , "again : Int -> Int -> Int"
        , "again = " ++ again
        , ""
        ]


{-| The module with the entry. It is the same in every program.
-}
entry : String
entry =
    String.join "\n"
        [ "module Test exposing (..)"
        , "import Basics exposing (..)"
        , "import List"
        , "import Mid"
        , "import Html"
        , "main = Html.text (Elm.Kernel.Debug.toString (List.foldl Mid.again 0 [ 1, 2 ]))"
        , ""
        ]


editTest : Edit -> Test
editTest edit =
    Test.test ("decodes what an edit of a library reaches: " ++ edit.name) <|
        \_ ->
            let
                graphOf : String -> Result String (TOpt.GlobalGraph SharedType.Var)
                graphOf source =
                    PackageCompilation.compileModulesInOrder Pkg.core Basic.testIfaces [ far, source, edit.mid, entry ]
                        |> Result.mapError (\( e, name ) -> name ++ ": " ++ PackageCompilation.errorToString e)
                        |> Result.map (List.foldl (\r g -> GA.addTypedLocalGraph r.typedObjects g) TOpt.emptyGlobalGraph >> Helpers.decodedGraph)

                -- A module of the same name as the one with the entry.
                empty : Result String Src.Module
                empty =
                    PackageCompilation.parseModule Pkg.core "module Test exposing (..)\ntestValue = 1\n"
                        |> Result.mapError (\_ -> "the module for the types does not parse")

                home : ModuleName.Canonical
                home =
                    ModuleName.Canonical Pkg.core "Test"

                keyOf : String -> String
                keyOf name =
                    "elm/core/" ++ name
            in
            case Result.map3 (\before after module_ -> fileOf module_ home before |> Result.map (\files -> ( module_, after, files ))) (graphOf edit.lib) (graphOf edit.edited) empty |> Result.andThen identity of
                Err e ->
                    Expect.fail e

                Ok ( module_, after, files ) ->
                    let
                        artefact : String -> String
                        artefact key =
                            if key == keyOf "Lib" then
                                "two"

                            else
                                "one"

                        expected : List String
                        expected =
                            List.map keyOf edit.decoded
                    in
                    Expect.all
                        [ \_ -> expectSame home after (Bodies.prepare { rows = DefFacts.rowsOf files.definitions, artefact = artefact } (programOf home after)) expected
                        , \_ -> expectSameRun module_ files artefact home after expected edit.late
                        ]
                        ()
