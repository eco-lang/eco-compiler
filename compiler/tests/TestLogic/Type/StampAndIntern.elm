module TestLogic.Type.StampAndIntern exposing (expectStampAndIntern, problems)

{-| A check of `Compiler.Type.SolverRoots.stampAndInternNodes`, which stamps a module's node types and
interns each stamped type for the typed-graph encoder.

The encoder writes a type's row from its interned id, so three things must hold or a cached artifact
changes or decodes to the wrong types:

  - the stamped node types are exactly those `stampArrowRoots` gives node by node (the stamping memo
    hands back a stamped type only for an input equal to the one it was made from);
  - every stamped type is already in the interner, with the id its variable's entry gives it, so
    interning it structurally adds nothing and gives that id;
  - filing the node types with `TypeTable.internStamped` into `TypeTable.fromIds` gives the ids and the
    entry count that `TypeTable.intern` gives into an empty builder.

`expectStampAndIntern` runs a module through `TestLogic.TestPipeline.runToPostSolve` and checks the
three on its post-PostSolve node types. `problems` takes the stamping function, so that a test can hand
it a broken one and see the check fail.

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.IR.Canonical.TypeIntern as TypeIntern
import Compiler.IR.Canonical.TypeTable as TypeTable
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Type.SolverRoots as SolverRoots
import Compiler.Type.SolverSnapshot exposing (SolverState)
import Compiler.Type.State.Ground as Ground
import Expect
import TestLogic.TestPipeline as Pipeline


{-| Fails with every problem `problems` finds in `srcModule` under the production stamping.
-}
expectStampAndIntern : Src.Module -> Expect.Expectation
expectStampAndIntern srcModule =
    case problems SolverRoots.stampAndInternNodes srcModule of
        Err msg ->
            Expect.fail msg

        Ok [] ->
            Expect.pass

        Ok found ->
            Expect.fail (String.join "\n" (List.take 10 found))


{-| The problems the three checks find in `srcModule` with `stamp` as the stamping, one line each, or
the pipeline's message when the module does not get through PostSolve.
-}
problems :
    (SolverState -> Ground.Table -> Array (Maybe (Can.Type Name)) -> Array (Maybe Vars.Variable) -> ( Array (Maybe (Can.Type Name)), TypeIntern.TypeIds ))
    -> Src.Module
    -> Result String (List String)
problems stamp srcModule =
    Result.map
        (\r ->
            let
                roots =
                    SolverRoots.normalizeNodeVars r.solverState r.nodeVars

                ( stamped, ids ) =
                    stamp r.solverState r.ground r.nodeTypesPost roots

                expected =
                    Array.indexedMap
                        (\i maybeType ->
                            case ( maybeType, Maybe.withDefault Nothing (Array.get i roots) ) of
                                ( Just t, Just v ) ->
                                    Just (SolverRoots.stampArrowRoots r.solverState t v)

                                _ ->
                                    maybeType
                        )
                        r.nodeTypesPost

                nodes =
                    List.map2 (\i ( got, want ) -> ( i, got, want ))
                        (List.range 0 (Array.length expected - 1))
                        (List.map2 Tuple.pair (Array.toList stamped) (Array.toList expected))

                stampProblems =
                    List.filterMap
                        (\( i, got, want ) ->
                            if got == want then
                                Nothing

                            else
                                Just ("node " ++ String.fromInt i ++ ": stamped type differs from stampArrowRoots's")
                        )
                        nodes
                        ++ (if Array.length stamped /= Array.length expected then
                                [ "the stamping returned " ++ String.fromInt (Array.length stamped) ++ " node types, not " ++ String.fromInt (Array.length expected) ]

                            else
                                []
                           )

                withVar =
                    List.filterMap
                        (\( i, got, _ ) ->
                            case ( got, Maybe.withDefault Nothing (Array.get i roots) ) of
                                ( Just t, Just v ) ->
                                    Just ( i, v, t )

                                _ ->
                                    Nothing
                        )
                        nodes

                internProblems =
                    List.filterMap
                        (\( i, Vars.Pt v, t ) ->
                            let
                                ( gid, types1 ) =
                                    TypeIntern.internType t ids.types

                                entry =
                                    List.filter (\( t0, _ ) -> t0 == t) (Maybe.withDefault [] (Array.get v ids.byVar))
                            in
                            if TypeIntern.size types1 /= TypeIntern.size ids.types then
                                Just ("node " ++ String.fromInt i ++ ": its stamped type was not interned")

                            else
                                case entry of
                                    ( _, g ) :: _ ->
                                        if g == gid then
                                            Nothing

                                        else
                                            Just ("node " ++ String.fromInt i ++ ": its variable's entry gives id " ++ String.fromInt g ++ ", interning gives " ++ String.fromInt gid)

                                    [] ->
                                        Just ("node " ++ String.fromInt i ++ ": its variable has no entry for its stamped type")
                        )
                        withVar

                fileMeta =
                    List.foldl
                        (\( _, Vars.Pt v, t ) ( acc, b ) -> let ( id, b1 ) = TypeTable.internStamped v t b in ( id :: acc, b1 ))
                        ( [], TypeTable.fromIds ids )
                        withVar

                fileStructural =
                    List.foldl
                        (\( _, _, t ) ( acc, b ) -> let ( id, b1 ) = TypeTable.intern t b in ( id :: acc, b1 ))
                        ( [], TypeTable.empty )
                        withVar

                tableProblems =
                    if Tuple.first fileMeta /= Tuple.first fileStructural || TypeTable.size (Tuple.second fileMeta) /= TypeTable.size (Tuple.second fileStructural) then
                        [ "internStamped over the stamped ids gives other table ids than intern" ]

                    else
                        []
            in
            stampProblems ++ internProblems ++ tableProblems
        )
        (Pipeline.runToPostSolve srcModule)
