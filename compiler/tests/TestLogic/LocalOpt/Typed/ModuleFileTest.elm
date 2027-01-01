module TestLogic.LocalOpt.Typed.ModuleFileTest exposing (suite)

{-| A build that leaves modules out takes what it needs of them from the front of their `.ecot` files, without reading a body. A fact that is
wrong there gives wrong code and no message. These tests write the file of each program of the standard suites and read it back in every way that there is.

What the tests establish, for each program:

  - the file read whole gives the same graph and type environment as the encoding of a typed graph and of a type environment
    (`Optimized.localGraphEncoder`, `TypeEnv.moduleTypeEnvEncoder`), which are written without this format, but for the classes of definitions inside
    others, which nothing reads;
  - the stub that is read alone says the same as the stub made from the graph that was read, and as the one made before writing;
  - each node read by itself is the node of the graph, and a name without a node gives nothing;
  - the file written again from what was read has the same bytes;
  - a file that is cut short, or has a byte more, does not open.

And of the comparison that a build with `test.stubCheck` makes (`Stub.differences`): "a changed stub" makes each kind of fact wrong in turn, and
each is named. "a changed module" does so for the comparison of a file with the artifact that it was made from
(`ModuleArtifact.stubDifferences`): that one also covers a body that only the stub has.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.IR.Source as Src
import Compiler.IR.Typed.ModuleArtifact as ModuleArtifact
import Compiler.IR.Typed.ModuleFile as ModuleFile
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.Stub as Stub exposing (Stub)
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Data.Map
import Dict
import Eco.Hash
import Expect exposing (Expectation)
import SourceIR.StubFactCases as StubFactCases
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.LocalOpt.Typed.StubFaults as StubFaults
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    Test.describe "Compiler.IR.Typed.ModuleFile"
        [ StandardTestSuites.expectSuite expectFile "is read back from its .ecot file"
        , StandardTestSuites.expectSuite expectNamed "has a stub in which a wrong fact is found"
        , StandardTestSuites.expectSuite expectChecked "passes the check of the stubs, and a changed module does not"
        , Test.describe "a program with facts of a kind that is rare"
            (List.concatMap
                (\( label, source ) ->
                    let
                        program : (Src.Module -> Expectation) -> () -> Expectation
                        program check _ =
                            case source of
                                Ok modul ->
                                    check modul

                                Err reason ->
                                    Expect.fail reason
                    in
                    [ Test.test (label ++ ": is read back from its .ecot file") (program expectFile)
                    , Test.test (label ++ ": passes the check of the stubs, and a changed module does not") (program expectChecked)
                    ]
                )
                StubFactCases.programs
            )
        , Test.test "each kind of fact is in one of these programs, and is found when it is wrong" everyFault
        ]


{-| Makes each fact wrong in turn (`StubFaults.faults`) in every one of the programs of `StubFactCases`, and names the faults that none of these programs has a
fact for, and those that the comparison of two stubs does not find.

Three have no program here. The test pipeline cannot compile an effect module, nor a module that imports `Debug`, and it gives a stub no imports. The small programs of
test/incremental/small have all three (`manager-not-reached` the manager).
-}
everyFault : () -> Expectation
everyFault _ =
    let
        stubs : List (Result String (Stub String))
        stubs =
            List.map
                (\( label, source ) ->
                    source
                        |> Result.andThen Pipeline.runToTypedOpt
                        |> Result.map (\{ localGraph, canonical } -> Stub.of_ { typedGraph = localGraph, typeEnv = TypeEnv.fromCanonical [] canonical })
                        |> Result.mapError (\reason -> label ++ ": " ++ reason)
                )
                StubFactCases.programs

        right : List (Stub String)
        right =
            List.filterMap Result.toMaybe stubs

        changed : (Stub String -> Stub String) -> List ( Stub String, Stub String )
        changed fault =
            List.map (\stub -> ( fault stub, stub )) right |> List.filter (\( wrong, stub ) -> wrong /= stub)
    in
    Expect.equal
        { failed = [], noProgram = [ "manager-as-link", "debug", "imports-last" ], notFound = [] }
        { failed =
            List.filterMap
                (\stub ->
                    case stub of
                        Err reason ->
                            Just reason

                        Ok _ ->
                            Nothing
                )
                stubs
        , noProgram = List.filter (\( _, fault ) -> List.isEmpty (changed fault)) StubFaults.faults |> List.map Tuple.first
        , notFound = List.filter (\( _, fault ) -> List.any (\( wrong, stub ) -> List.isEmpty (Stub.differences wrong stub)) (changed fault)) StubFaults.faults |> List.map Tuple.first
        }


type alias Made =
    { typedGraph : TOpt.LocalGraph String, typeEnv : TypeEnv.ModuleTypeEnv }


withMade : (Made -> Expectation) -> Src.Module -> Expectation
withMade check source =
    case Pipeline.runToTypedOpt source of
        Err e ->
            Expect.fail e

        Ok { localGraph, canonical } ->
            check { typedGraph = localGraph, typeEnv = TypeEnv.fromCanonical [] canonical }


expectFile : Src.Module -> Expectation
expectFile =
    withMade
        (\made ->
            let
                bytes : Bytes
                bytes =
                    ModuleFile.encode made

                plain : Maybe Made
                plain =
                    Maybe.map2 Made
                        (BD.decode TOpt.localGraphDecoder (BE.encode (TOpt.localGraphEncoder made.typedGraph)))
                        (BD.decode TypeEnv.moduleTypeEnvDecoder (BE.encode (TypeEnv.moduleTypeEnvEncoder made.typeEnv)))
            in
            case ( plain, ModuleFile.open bytes |> Maybe.andThen (\opened -> Maybe.map (Tuple.pair opened) (ModuleFile.artifact ModuleFile.named opened)) ) of
                ( Just old, Just ( opened, read ) ) ->
                    let
                        (TOpt.LocalGraph graph) =
                            read.typedGraph

                        alone : List ( String, Bool )
                        alone =
                            case ModuleFile.node ModuleFile.named opened of
                                Just nodeOf ->
                                    ( "a name without a node", nodeOf "no such name" == Nothing )
                                        :: List.map (\( TOpt.Global _ name, node ) -> ( name, nodeOf name == Just node )) (Data.Map.toList graph.nodes)

                                Nothing ->
                                    [ ( "the bodies", False ) ]
                    in
                    Expect.equal
                        { graph = [], env = True, stub = Just [], stubBefore = [], alone = [], again = True, cut = Nothing, longer = Nothing }
                        { graph = otherParts graph (dataOf old.typedGraph)
                                |> List.filter (\what -> not (List.member what (List.map (\name -> "classes " ++ name ++ ": lost") (locals (dataOf old.typedGraph)))))
                        , env = read.typeEnv == old.typeEnv
                        , stub = Maybe.map (\stub -> Stub.differences stub (Stub.of_ read)) (ModuleFile.stub ModuleFile.named opened)
                        , stubBefore = Stub.differences read.stub (Stub.of_ old)
                        , alone = List.filter (Tuple.second >> not) alone
                        , again = Eco.Hash.bytes128 (ModuleFile.encode { typedGraph = read.typedGraph, typeEnv = read.typeEnv }) == Eco.Hash.bytes128 (ModuleFile.encode old)
                        , cut = BD.decode (BD.bytes (Bytes.width bytes - 1)) bytes |> Maybe.andThen ModuleFile.open |> Maybe.map (\_ -> "opened")
                        , longer = ModuleFile.open (BE.encode (BE.sequence [ BE.bytes bytes, BE.unsignedInt8 0 ])) |> Maybe.map (\_ -> "opened")
                        }

                _ ->
                    Expect.fail "the file, or the plain encoding, cannot be read"
        )


dataOf : TOpt.LocalGraph id -> TOpt.LocalGraphData id
dataOf (TOpt.LocalGraph data) =
    data


{-| Returns the names with classes that have no node: polymorphic definitions inside others, of which a file does not keep the classes.
-}
locals : TOpt.LocalGraphData id -> List String
locals data =
    let
        nodes : List String
        nodes =
            List.map (\( TOpt.Global _ name, _ ) -> name) (Data.Map.toList data.nodes)
    in
    List.filter (\name -> not (List.member name nodes)) (Dict.keys data.schemeRoots)


{-| Names the parts of two graphs that are not equal: nodes, declared types and classes, by name.
-}
otherParts : TOpt.LocalGraphData String -> TOpt.LocalGraphData String -> List String
otherParts a b =
    let
        other : String -> List ( String, value ) -> List ( String, value ) -> List String
        other what xs ys =
            Dict.merge
                (\name _ acc -> (what ++ " " ++ name ++ ": added") :: acc)
                (\name x y acc ->
                    if x == y then
                        acc

                    else
                        (what ++ " " ++ name ++ ": another one") :: acc
                )
                (\name _ acc -> (what ++ " " ++ name ++ ": lost") :: acc)
                (Dict.fromList xs)
                (Dict.fromList ys)
                []

        nodes : TOpt.LocalGraphData String -> List ( String, TOpt.Node String )
        nodes data =
            List.map (Tuple.mapFirst TOpt.toComparableGlobal) (Data.Map.toList data.nodes)
    in
    other "node" (nodes a) (nodes b)
        ++ other "declared type" (Dict.toList a.annotations) (Dict.toList b.annotations)
        ++ other "classes" (Dict.toList a.schemeRoots) (Dict.toList b.schemeRoots)


{-| Changes one fact of each kind in the stub of a program, for as many kinds as it has, and expects each to be found.
-}
expectNamed : Src.Module -> Expectation
expectNamed =
    withMade
        (\made ->
            let
                right : Stub String
                right =
                    Stub.of_ made

                inFirst : (Stub.Entry String -> Maybe (Stub.Entry String)) -> Maybe (Stub String)
                inFirst change =
                    Dict.toList right.globals
                        |> List.filterMap (\( name, entry ) -> Maybe.map (Tuple.pair name) (change entry))
                        |> List.head
                        |> Maybe.map (\( name, entry ) -> { right | globals = Dict.insert name entry right.globals })

                inBody : (Stub.Definition String -> Stub.Definition String) -> Maybe (Stub String)
                inBody change =
                    inFirst
                        (\entry ->
                            case entry.shape of
                                Stub.Body it ->
                                    Just { entry | shape = Stub.Body (change it) }

                                _ ->
                                    Nothing
                        )

                wrong : List ( String, Maybe (Stub String) )
                wrong =
                    [ ( "Debug", Just { right | usesDebug = not right.usesDebug } )
                    , ( "a kernel function", Just { right | kernels = ( "Elm", "Nowhere", "none" ) :: right.kernels } )
                    , ( "a global that is named", Just { right | uses = List.drop 1 right.uses } |> whenNot (List.isEmpty right.uses) )
                    , ( "a node", Just { right | globals = Dict.fromList (List.drop 1 (Dict.toList right.globals)) } |> whenNot (Dict.isEmpty right.globals) )
                    , ( "the number of parameters", inBody (\it -> { it | callee = { arity = it.callee.arity + 1, cost = it.callee.cost } }) )
                    , ( "the size", inBody (\it -> { it | callee = { arity = it.callee.arity, cost = it.callee.cost + 1 } }) )
                    , ( "a name in a body", inBody (\it -> { it | names = "none" :: it.names }) )
                    , ( "tracked", inBody (\it -> { it | tracked = not it.tracked }) )
                    , ( "a class of a type variable", inFirst (\entry -> Maybe.map (\_ -> { entry | roots = Nothing }) entry.roots) )
                    , ( "a declared type", inFirst (\entry -> Maybe.map (\_ -> { entry | annotation = Nothing }) entry.annotation) )
                    ]
            in
            List.filterMap (\( what, changed ) -> Maybe.map (\it -> ( what, List.length (Stub.differences it right) )) changed) wrong
                |> List.filter (\( _, found ) -> found /= 1)
                |> Expect.equal []
        )


{-| Runs both comparisons of `test.stubCheck` on the file of a program, then the one with the artifact again after a change to the artifact.
-}
expectChecked : Src.Module -> Expectation
expectChecked =
    withMade
        (\made ->
            let
                bytes : Bytes
                bytes =
                    ModuleFile.encode made

                data : TOpt.LocalGraphData String
                data =
                    dataOf made.typedGraph

                env : TypeEnv.ModuleTypeEnv
                env =
                    made.typeEnv

                without : TOpt.Global -> Made
                without global =
                    { made | typedGraph = TOpt.LocalGraph { data | nodes = Data.Map.fromList TOpt.toComparableGlobal (List.filter (\( other, _ ) -> other /= global) (Data.Map.toList data.nodes)) } }

                found : Made -> Bool
                found changed =
                    not (List.isEmpty (ModuleArtifact.stubDifferences changed bytes))
            in
            Expect.equal
                { stored = Just [], compiled = [], nodesNotFound = [], importsFound = True }
                { stored = Maybe.map Tuple.second (BD.decode ModuleArtifact.checkedModuleArtifactDecoder bytes)
                , compiled = ModuleArtifact.stubDifferences made bytes
                , nodesNotFound =
                    Data.Map.keys data.nodes
                        |> List.filter (\global -> not (found (without global)))
                        |> List.map TOpt.toComparableGlobal
                , importsFound = found { made | typeEnv = { env | imports = env.home :: env.imports } }
                }
        )


whenNot : Bool -> Maybe a -> Maybe a
whenNot none value =
    if none then
        Nothing

    else
        value
