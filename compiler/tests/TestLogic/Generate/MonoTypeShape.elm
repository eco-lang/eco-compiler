module TestLogic.Generate.MonoTypeShape exposing (expectMonoTypesFullyElaborated)

{-| Code generation chooses a representation from a type, and `Int` and `Float`
have different ones, so the program handed to it must hold no number variable: an
`MVar` with the `CNumber` constraint, which stands for an `Int` or a `Float` not
yet chosen. Any other variable is an `MVar _ CEcoValue`, whose value is always
boxed, and may remain.

`expectMonoTypesFullyElaborated` runs a program through the pipeline of an
optimized build, `TestLogic.TestPipeline.runToGlobalOpt`: the solver
monomorphization engine with lambda-set specialization, then the
post-monomorphization inliner and the global optimizer. It fails if a type
stored in the optimized graph is a number variable, at the positions
`MonoTraverse.anyNodeType` reaches (node, expression, parameter, capture and
most call-metadata types, and the branches a case holds inline) and at any
depth (inside lists, tuples, records, custom type arguments and functions).

The solver engine's final prune closes number variables, but the inliner and the
global optimizer run after it. Code generation stops only at a number variable
whose type it describes for the runtime, so one those passes introduced elsewhere
could go unnoticed.

Among what is not checked: the substitution engine's graph, and the call-metadata
types `anyNodeType` leaves out.

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Dict
import Expect
import Hash
import TestLogic.TestPipeline as Pipeline


{-| Returns an expectation that passes when no type the module docstring
describes, in the globally optimized graph of `srcModule`, holds a number variable.
It fails with the pipeline's message when the pipeline fails, and otherwise
with one line per node holding one, labelled with the node's `SpecId`.
-}
expectMonoTypesFullyElaborated : Src.Module -> Expect.Expectation
expectMonoTypesFullyElaborated srcModule =
    case Pipeline.runToGlobalOpt srcModule of
        Err msg ->
            Expect.fail ("solver+LSS pipeline failed: " ++ msg)

        Ok { optimizedMonoGraph } ->
            let
                issues =
                    collectMonoTypeIssues optimizedMonoGraph
            in
            if List.isEmpty issues then
                Expect.pass

            else
                Expect.fail (String.join "\n" issues)


{-| Returns one line per node of the graph holding a number variable in some type.
-}
collectMonoTypeIssues : Mono.MonoGraph -> List String
collectMonoTypeIssues (Mono.MonoGraph data) =
    Array.toIndexedList data.nodes
        |> List.filterMap
            (\( specId, maybeNode ) ->
                case maybeNode of
                    Just node ->
                        if MonoTraverse.anyNodeType hasNumberVar node then
                            Just ("SpecId " ++ String.fromInt specId ++ ": a type holds an MVar with CNumber constraint (MONO_001/MONO_002)")

                        else
                            Nothing

                    Nothing ->
                        Nothing
            )


{-| Returns whether `monoType` holds an `MVar _ CNumber` at any depth.
-}
hasNumberVar : Mono.MonoType -> Bool
hasNumberVar monoType =
    case monoType of
        Mono.MVar _ Mono.CNumber ->
            True

        Mono.MList elemType ->
            hasNumberVar (Hash.value elemType)

        Mono.MTuple elemTypes ->
            List.any (\t -> hasNumberVar (Hash.value t)) (Mono.tupleToList elemTypes)

        Mono.MRecord fields ->
            List.any (\t -> hasNumberVar (Hash.value t)) (Dict.values fields)

        Mono.MCustom _ _ typeArgs ->
            List.any (\t -> hasNumberVar (Hash.value t)) typeArgs

        Mono.MFunction _ paramTypes returnType ->
            List.any (\t -> hasNumberVar (Hash.value t)) paramTypes || hasNumberVar (Hash.value returnType)

        _ ->
            False
