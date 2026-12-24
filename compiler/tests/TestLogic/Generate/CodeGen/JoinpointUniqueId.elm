module TestLogic.Generate.CodeGen.JoinpointUniqueId exposing (expectJoinpointUniqueId)

{-| A self-tail-recursive function must become a loop in the generated MLIR, and
nothing in `Mlir.Mlir` says that it did. This module checks it.

The `eco` dialect has an `eco.joinpoint` op (a loop head, identified within its
function by an integer `id`) and an `eco.jump` that re-enters one by `id`; two
joinpoints with the same `id` would make a jump ambiguous. The code generator
does not use that pair for tail recursion: `Compiler.GenerateMlir.TailRec`
lowers a self-tail-recursive function (a `MonoTailFunc`) to an `scf.while` loop.
A check of joinpoint ids alone would therefore find nothing to check on
generated MLIR. This module checks the lowering that is generated, and keeps the
id check for any joinpoint that does appear.

`expectJoinpointUniqueId` compiles a source module to MLIR with
`TestLogic.TestPipeline.runToMlir` and reports:

  - for each `MonoTailFunc` node of the monomorphized graph whose body holds a
    `MonoTailCall`, when the module has a top-level `func.func` for it: that
    function holds no `scf.while` (the tail call was not lowered to a loop), or
    holds an `eco.jump` (the code generator emits none:
    `Compiler.GenerateMlir.Expr.generateExpr` crashes on a `MonoTailCall` that
    `TailRec` did not lower). The function is the one whose `sym_name` is the
    spec's symbol, `StableNames.symbolOf`. When a function returns the fields of
    its result separately, that one is a shim which calls a worker with `$sret`
    added to the name, and the worker is checked instead;
  - within any top-level `func.func`, an `eco.joinpoint` with no integer `id`,
    or one whose `id` an earlier joinpoint of the same function already has.

Among what is not checked: tail calls of let-bound tail functions
(`MonoTailDef`), a tail-recursive function with no `func.func` of its name in the
module, and whether the loop computes the right thing.
`TestLogic.Generate.CodeGen.JumpTarget` checks each `eco.jump` in a top-level
`func.func` against its enclosing joinpoints.

@docs expectJoinpointUniqueId

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Dict
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirModule, MlirOp)
import TestLogic.Generate.CodeGen.Invariants
    exposing
        ( Violation
        , findFuncOps
        , getIntAttr
        , getStringAttr
        , violationsToExpectation
        , walkOpAndChildren
        )
import TestLogic.TestPipeline exposing (runToMlir)


{-| Returns an expectation that compiles `srcModule` to MLIR and passes when
no `func.func` breaks a rule listed in the module docstring. It fails with the
compiler's message when compilation fails, and otherwise with the violations.
-}
expectJoinpointUniqueId : Src.Module -> Expectation
expectJoinpointUniqueId srcModule =
    case runToMlir srcModule of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule, monoGraph } ->
            violationsToExpectation
                (checkTailLoops monoGraph mlirModule ++ checkJoinpointUniqueness mlirModule)


{-| Returns a violation for each function generated for a tail-recursive
`MonoTailFunc` that holds no `scf.while` or holds an `eco.jump`.
-}
checkTailLoops : Mono.MonoGraph -> MlirModule -> List Violation
checkTailLoops (Mono.MonoGraph data) mlirModule =
    let
        funcsByName =
            findFuncOps mlirModule
                |> List.filterMap (\op -> getStringAttr "sym_name" op |> Maybe.map (\name -> ( name, op )))
                |> Dict.fromList

        -- Where there is a `$sret` worker, the function named for the spec is
        -- a shim that calls it, and the worker holds the loop.
        funcOfSpec specId =
            let
                name =
                    StableNames.symbolOf data.registry specId
            in
            Dict.get name funcsByName
                |> Maybe.map (\op -> Dict.get (name ++ "$sret") funcsByName |> Maybe.withDefault op)

        isTailRecursive body =
            MonoTraverse.foldExpr
                (\e found ->
                    case e of
                        Mono.MonoTailCall _ _ _ ->
                            True

                        _ ->
                            found
                )
                False
                body
    in
    Array.toIndexedList data.nodes
        |> List.filterMap
            (\( specId, maybeNode ) ->
                case ( maybeNode, Maybe.andThen (\_ -> funcOfSpec specId) maybeNode ) of
                    ( Just (Mono.MonoTailFunc _ body _), Just funcOp ) ->
                        if isTailRecursive body then
                            let
                                opNames =
                                    List.map .name (walkOpAndChildren funcOp)

                                violation message =
                                    Just { opId = funcOp.id, opName = funcOp.name, message = message }
                            in
                            if List.member "eco.jump" opNames then
                                violation "tail-recursive function holds an eco.jump instead of an scf.while loop"

                            else if not (List.member "scf.while" opNames) then
                                violation "tail-recursive function was not lowered to an scf.while loop"

                            else
                                Nothing

                        else
                            Nothing

                    _ ->
                        Nothing
            )


{-| Returns the joinpoint violations found in the top-level `func.func` ops of
`mlirModule`, each function checked on its own.
-}
checkJoinpointUniqueness : MlirModule -> List Violation
checkJoinpointUniqueness mlirModule =
    let
        funcOps =
            findFuncOps mlirModule
    in
    List.concatMap checkFunctionJoinpoints funcOps


{-| Returns the violations among the joinpoints nested anywhere in `funcOp`: one
for each joinpoint with no integer `id`, and one for each joinpoint whose `id`
an earlier joinpoint, in walk order, already has.

The function is named by its `sym_name`, or `unknown` when it has none. The
violations come out in the reverse of walk order.

-}
checkFunctionJoinpoints : MlirOp -> List Violation
checkFunctionJoinpoints funcOp =
    let
        funcName =
            getStringAttr "sym_name" funcOp |> Maybe.withDefault "unknown"

        joinpoints =
            findJoinpointsInOp funcOp

        ( violations, _ ) =
            List.foldl
                (\jp ( accViolations, seenIds ) ->
                    let
                        maybeId =
                            getIntAttr "id" jp
                    in
                    case maybeId of
                        Nothing ->
                            ( { opId = jp.id
                              , opName = jp.name
                              , message = "eco.joinpoint missing id attribute"
                              }
                                :: accViolations
                            , seenIds
                            )

                        Just id ->
                            case Dict.get id seenIds of
                                Just firstOpId ->
                                    ( { opId = jp.id
                                      , opName = jp.name
                                      , message =
                                            "Duplicate joinpoint id "
                                                ++ String.fromInt id
                                                ++ " in function "
                                                ++ funcName
                                                ++ ", first at "
                                                ++ firstOpId
                                      }
                                        :: accViolations
                                    , seenIds
                                    )

                                Nothing ->
                                    ( accViolations
                                    , Dict.insert id jp.id seenIds
                                    )
                )
                ( [], Dict.empty )
                joinpoints
    in
    violations


{-| Returns `op` itself if it is an `eco.joinpoint`, followed by every
`eco.joinpoint` nested in its regions, in walk order.
-}
findJoinpointsInOp : MlirOp -> List MlirOp
findJoinpointsInOp op =
    List.filter (\o -> o.name == "eco.joinpoint") (walkOpAndChildren op)
