module Compiler.MonoOpt.Representation exposing (run)

{-| Applies two changes to how custom types are represented, erasure and nullable
types, so that they share one walk over the expressions of a node instead of
taking one each.

_Erasure_ (`Compiler.MonoOpt.EraseWrappers`) replaces a type that only wraps
another by the type inside. A _nullable_ type
(`Compiler.MonoOpt.NullableMaybe`) stores the field of one constructor in place
of an object, and stands for the other constructor with a constant word. Those
two modules decide which types change and supply the rewrite of an expression;
the decisions are made before `run` and passed to it.

@docs run

-}

import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Set


{-| Applies the erasure `plan` and, if there is one, the nullable `choice` to
`graph`. Returns the new graph with the statistics of the erasure and, when there
was a choice, those of the choice.

The choice must have been made on the constructors as they are after the
erasure (`plan.ctorShapes`). The chosen types are recorded in the graph's
representation information, where code generation finds them.

-}
run : EraseWrappers.Plan -> Maybe NullableMaybe.Choice -> Mono.MonoGraph -> ( Mono.MonoGraph, EraseWrappers.EraseStats, Maybe NullableMaybe.NullStats )
run plan choice graph =
    let
        nullable =
            Maybe.map .nullable choice |> Maybe.withDefault Mono.layoutMapEmpty

        rewritten =
            if EraseWrappers.erasableIsEmpty plan.erasable && Mono.layoutMapIsEmpty nullable then
                Nothing

            else
                Just
                    (EraseWrappers.rewriteNodes plan
                        (NullableMaybe.touchesNode nullable)
                        (NullableMaybe.rewriteStep (EraseWrappers.eraseType plan.erasable) nullable)
                        0
                        graph
                    )

        ( erased, eraseStats ) =
            case rewritten of
                Just r ->
                    EraseWrappers.finish plan r graph

                Nothing ->
                    EraseWrappers.finish plan
                        { nodes = (\(Mono.MonoGraph g) -> g.nodes) graph, nextLambda = 0, counts = { calls = 0, steps = 0, lastRemoved = Nothing }, extra = 0, visited = Set.empty }
                        graph

        testsRewritten =
            Maybe.map .extra rewritten |> Maybe.withDefault 0
    in
    case choice of
        Just c ->
            let
                stats =
                    c.stats
            in
            ( NullableMaybe.recordNullable c erased, eraseStats, Just { stats | testsRewritten = testsRewritten } )

        Nothing ->
            ( erased, eraseStats, Nothing )
