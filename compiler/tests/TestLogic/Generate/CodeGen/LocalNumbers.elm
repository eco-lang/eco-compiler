module TestLogic.Generate.CodeGen.LocalNumbers exposing (expectNumbersDoNotShow, expectNumbersDoNotShowIn, expectSharedNamesInKey)

{-| The check that the numbers in the names of locals do not show in the code.

The compiler makes names of the form `mono_cse$<n>` and `$ka<n>`, with a number from a counter. The key of a unit writes such
a name as its position among them (`Compiler.GenerateMlir.Slices`), so programs that differ only in the numbers have one key,
and the code of one is taken for the other. So code generation must give both the same code. It would not if it put names in
the order of their text, say.

The check gives every local name of a program such a number, in two ways: in the second, the order of any two names as text is
the reverse of that in the first. The bytes of the code of each specialization must be the same. Bytecode has no names of
values.

Two parts of a program that have a name in common are another matter, since code generation can bring them together. For that the
module has `expectSharedNamesInKey`.

@docs expectNumbersDoNotShow, expectNumbersDoNotShowIn, expectSharedNamesInKey

-}

import Array
import Compiler.Config as Config
import Compiler.Core.StableHash as StableHash
import Compiler.GenerateMlir.Backend as Backend
import Compiler.GenerateMlir.Bundle as Bundle
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Lambdas as Lambdas
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Source as Src
import Data.NonEmptyList as NE
import Dict
import Expect
import TestLogic.TestPipeline as Pipeline


{-| Compiles the module with the configuration and passes when `expectNumbersDoNotShowIn` does for the program after all
optimizations.
-}
expectNumbersDoNotShow : Config.EcoConfig -> Src.Module -> Expect.Expectation
expectNumbersDoNotShow config srcModule =
    case Pipeline.runToGlobalOptWith config srcModule of
        Err msg ->
            Expect.fail ("Failed to optimize: " ++ msg)

        Ok { optimizedMonoGraph } ->
            expectNumbersDoNotShowIn config optimizedMonoGraph


{-| Passes when each node of the graph gives the same code with either numbering of its locals.
-}
expectNumbersDoNotShowIn : Config.EcoConfig -> Mono.MonoGraph -> Expect.Expectation
expectNumbersDoNotShowIn config graph =
    List.map2
        (\( symbol, up ) ( _, down ) ->
            if up == down then
                []

            else
                [ symbol ]
        )
        (codeOf config (renamed (\hash -> 4503599627370496 + hash) graph))
        (codeOf config (renamed (\hash -> 9007199254740991 - hash) graph))
        |> List.concat
        |> Expect.equal []


{-| Compiles the module, which has an encoder in a function that `testValue` calls, and passes when the key of the code of `testValue`
says whether the two functions have names in common. They have in the program as it is, and do not when the locals of
one get other numbers than those of the other.
-}
expectSharedNamesInKey : Config.EcoConfig -> Src.Module -> Expect.Expectation
expectSharedNamesInKey config srcModule =
    case Pipeline.runToGlobalOptWith config srcModule of
        Err msg ->
            Expect.fail ("Failed to optimize: " ++ msg)

        Ok { optimizedMonoGraph } ->
            let
                (Mono.MonoGraph g) =
                    optimizedMonoGraph

                named : String -> Int -> Bool
                named name specId =
                    case Registry.lookupSpecKey specId g.registry of
                        Just ( Mono.Global _ n, _ ) ->
                            n == name

                        _ ->
                            False

                numbers : Int -> Int -> Int
                numbers offset hash =
                    offset + hash

                caller : List ( Int, Maybe Mono.MonoNode )
                caller =
                    Array.toIndexedList g.nodes |> List.filter (\( specId, node ) -> named "testValue" specId && node /= Nothing)

                keyWith : Int -> List String
                keyWith offset =
                    let
                        nodes : Array.Array (Maybe Mono.MonoNode)
                        nodes =
                            Array.indexedMap
                                (\specId ->
                                    Maybe.map
                                        (inNode
                                            (numbered
                                                (numbers
                                                    (if named "testValue" specId then
                                                        4503599627370496

                                                     else
                                                        offset
                                                    )
                                                )
                                            )
                                        )
                                )
                                g.nodes

                        ctx : Ctx.Context
                        ctx =
                            Backend.buildContext config (Mono.MonoGraph { g | nodes = nodes })
                    in
                    List.filterMap
                        (\( specId, _ ) ->
                            Array.get specId nodes
                                |> Maybe.andThen identity
                                |> Maybe.map (\node -> (Reads.everythingLoaded (Tuple.first (Slices.unitSlices False "" ctx Units.sharedUnit [ ( specId, node ) ] Slices.emptyMemo))).key)
                        )
                        caller
            in
            Expect.all
                [ \() -> List.length caller |> Expect.equal 1
                , \() -> keyWith 4503599627370496 |> Expect.notEqual (keyWith 4503599627370497)
                , \() -> keyWith 4503599627370497 |> Expect.equal (keyWith 4503599627370498)
                ]
                ()


{-| The hash of the code of each node with its closures, after its symbol.
-}
codeOf : Config.EcoConfig -> Mono.MonoGraph -> List ( String, String )
codeOf config ((Mono.MonoGraph g) as graph) =
    let
        ctx : Ctx.Context
        ctx =
            Backend.buildContext config graph

        ofNode : Int -> Maybe Mono.MonoNode -> Maybe ( String, String )
        ofNode specId =
            Maybe.map
                (\node ->
                    let
                        ( ops, after ) =
                            Backend.generateNodeOps ctx specId node
                    in
                    ( Ctx.symbolOf specId ctx
                    , (Bundle.encodeFragment Units.sharedUnit (ops ++ (Lambdas.processLambdasUnit Dict.empty after).ops)).hash
                    )
                )
    in
    Array.toList (Array.indexedMap ofNode g.nodes) |> List.filterMap identity


{-| The graph with every local name replaced by `mono_cse$<n>`, where `n` is what `number` makes of the name's hash, which is
below 2^52. Both numberings used here give 16 digits, so the order of the names is that of the numbers.
-}
renamed : (Int -> Int) -> Mono.MonoGraph -> Mono.MonoGraph
renamed number (Mono.MonoGraph g) =
    Mono.MonoGraph { g | nodes = Array.map (Maybe.map (inNode (numbered number))) g.nodes }


{-| The name `mono_cse$<n>` that `renamed` gives to `name`.
-}
numbered : (Int -> Int) -> String -> String
numbered number name =
    StableNames.csePrefix ++ String.fromInt (number (StableHash.finish (StableHash.string name StableHash.init)))


inNode : (String -> String) -> Mono.MonoNode -> Mono.MonoNode
inNode new node =
    case node of
        Mono.MonoDefine expr t ->
            Mono.MonoDefine (inExpr new expr) t

        Mono.MonoTailFunc params expr t ->
            Mono.MonoTailFunc (inFirst new params) (inExpr new expr) t

        Mono.MonoPortIncoming expr t ->
            Mono.MonoPortIncoming (inExpr new expr) t

        Mono.MonoPortOutgoing expr t ->
            Mono.MonoPortOutgoing (inExpr new expr) t

        _ ->
            node


inFirst : (String -> String) -> List ( String, a ) -> List ( String, a )
inFirst new =
    List.map (Tuple.mapFirst new)


inExpr : (String -> String) -> Mono.MonoExpr -> Mono.MonoExpr
inExpr new expr =
    let
        go : Mono.MonoExpr -> Mono.MonoExpr
        go =
            inExpr new
    in
    case expr of
        Mono.MonoVarLocal n t ->
            Mono.MonoVarLocal (new n) t

        Mono.MonoList r elems t ->
            Mono.MonoList r (List.map go elems) t

        Mono.MonoClosure info body t ->
            Mono.MonoClosure
                { info
                    | captures = List.map (\( n, e, unboxed ) -> ( new n, go e, unboxed )) info.captures
                    , params = inFirst new info.params
                }
                (go body)
                t

        Mono.MonoCall r fn args t info ->
            Mono.MonoCall r (go fn) (List.map go args) t info

        Mono.MonoTailCall n args t ->
            Mono.MonoTailCall (new n) (List.map (Tuple.mapBoth new go) args) t

        Mono.MonoIf branches elseExpr t ->
            Mono.MonoIf (List.map (Tuple.mapBoth go go) branches) (go elseExpr) t

        Mono.MonoLet (Mono.MonoDef n e) body t ->
            Mono.MonoLet (Mono.MonoDef (new n) (go e)) (go body) t

        Mono.MonoLet (Mono.MonoTailDef n params e) body t ->
            Mono.MonoLet (Mono.MonoTailDef (new n) (inFirst new params) (go e)) (go body) t

        Mono.MonoDestruct (Mono.MonoDestructor n path dt) body t ->
            Mono.MonoDestruct (Mono.MonoDestructor (new n) (inPath new path) dt) (go body) t

        Mono.MonoCase label root decider jumps t ->
            Mono.MonoCase (new label) (new root) (inDecider new decider) (List.map (Tuple.mapSecond go) jumps) t

        Mono.MonoRecordCreate fields t ->
            Mono.MonoRecordCreate (List.map (Tuple.mapSecond go) fields) t

        Mono.MonoRecordAccess e n t ->
            Mono.MonoRecordAccess (go e) n t

        Mono.MonoRecordUpdate e fields t ->
            Mono.MonoRecordUpdate (go e) (List.map (Tuple.mapSecond go) fields) t

        Mono.MonoTupleCreate r elems t ->
            Mono.MonoTupleCreate r (Mono.tupleMap go elems) t

        _ ->
            expr


inPath : (String -> String) -> Mono.MonoPath -> Mono.MonoPath
inPath new path =
    case path of
        Mono.MonoIndex i kind t rest ->
            Mono.MonoIndex i kind t (inPath new rest)

        Mono.MonoField n t rest ->
            Mono.MonoField n t (inPath new rest)

        Mono.MonoUnbox t rest ->
            Mono.MonoUnbox t (inPath new rest)

        Mono.MonoRoot n t ->
            Mono.MonoRoot (new n) t


inDtPath : (String -> String) -> Mono.MonoDtPath -> Mono.MonoDtPath
inDtPath new path =
    case path of
        Mono.DtRoot n t ->
            Mono.DtRoot (new n) t

        Mono.DtIndex i kind t rest ->
            Mono.DtIndex i kind t (inDtPath new rest)

        Mono.DtUnbox t rest ->
            Mono.DtUnbox t (inDtPath new rest)


inDecider : (String -> String) -> Mono.Decider Mono.MonoChoice -> Mono.Decider Mono.MonoChoice
inDecider new decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            Mono.Leaf (Mono.Inline (inExpr new e))

        Mono.Leaf (Mono.Jump _) ->
            decider

        Mono.Chain tests yes no ->
            Mono.Chain (NE.map (Tuple.mapFirst (inDtPath new)) tests) (inDecider new yes) (inDecider new no)

        Mono.FanOut path edges fallback ->
            Mono.FanOut (inDtPath new path) (NE.map (Tuple.mapSecond (inDecider new)) edges) (inDecider new fallback)
