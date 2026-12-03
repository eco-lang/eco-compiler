module TestLogic.Generate.CodeGen.CallTargetValidity exposing (expectCallTargetValidity)

{-| A call in the generated MLIR that names a function the module does not
define, or that reaches an extern placeholder while a real definition of the
same function exists, is a code generation error (CGEN\_044). This module checks
the MLIR generated for one test program for both.

The program is compiled to MLIR with `TestLogic.TestPipeline.runToMlir`. Every
`eco.call` op, at any depth, is then looked up by its `callee` among the
`func.func` ops at the top level of the module, keyed by their `sym_name`. A
call is a violation when its callee names no top-level `func.func`, which
includes a name that belongs to some other kind of op, or when its callee is an
extern placeholder and another function with the same base name is a real
definition.

An _extern placeholder_ is the `func.func` that
`Compiler.GenerateMlir.Functions.generateExtern` emits for a `MonoExtern` node
of the monomorphized graph: a body that only returns a default value, standing
in for an implementation the linker provides. It is recognised through the
graph, not by the shape of its body, so a real function whose body happens to
fold to a constant is not mistaken for one. A function is matched to its node
by the registry's explicit stable identity map; one that is not, such as a kernel
declaration, is never a placeholder.

The _base name_ is the package-qualified source global from immutable registry
provenance. No symbol parser establishes ownership.

An `eco.call` with no `callee` attribute is not checked.

@docs expectCallTargetValidity

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Compiler.StableIdentity as Identity
import Dict exposing (Dict)
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirModule, MlirOp)
import Set exposing (Set)
import TestLogic.Generate.CodeGen.Invariants
    exposing
        ( Violation
        , findOpsNamed
        , findSymbolOps
        , getStringAttr
        , violationsToExpectation
        )
import TestLogic.TestPipeline exposing (runToMlir)


{-| Compiles `srcModule` to MLIR and returns an expectation that passes when
no `eco.call` in the result is a violation, as the module docstring defines
one: a callee that is not a top-level `func.func`, or an extern placeholder
whose base name is shared by a real definition.

When compilation fails, the expectation fails with a message that starts
`Compilation failed:` and continues with the pipeline's message.

-}
expectCallTargetValidity : Src.Module -> Expectation
expectCallTargetValidity srcModule =
    case runToMlir srcModule of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule, monoGraph } ->
            let
                (Mono.MonoGraph graph) = monoGraph
                symbols = Identity.build graph.registry
                externs = Set.toList (externSpecIds monoGraph) |> List.map (\sid -> (Identity.identityFor symbols sid).symbol) |> Set.fromList
                globals = Array.toIndexedList graph.registry.reverseMapping |> List.filterMap (\( sid, entry ) -> entry |> Maybe.map (\( global, _ ) -> ( (Identity.identityFor symbols sid).symbol, Identity.globalKey global ))) |> Dict.fromList
            in
            violationsToExpectation (checkCallTargetValidity externs globals mlirModule)


{-| The SpecIds of the `MonoExtern` nodes of `monoGraph`.
-}
externSpecIds : Mono.MonoGraph -> Set Int
externSpecIds (Mono.MonoGraph data) =
    Array.toIndexedList data.nodes
        |> List.filterMap
            (\( specId, maybeNode ) ->
                case maybeNode of
                    Just (Mono.MonoExtern _) ->
                        Just specId

                    _ ->
                        Nothing
            )
        |> Set.fromList


{-| Returns one violation for each `eco.call` in `mlirModule` whose callee is
undefined, or is an extern placeholder (its SpecId is in `externs`) while a
function with its base name is a real definition, in the order the calls are
found.
-}
checkCallTargetValidity : Set String -> Dict String String -> MlirModule -> List Violation
checkCallTargetValidity externs globals mlirModule =
    let
        funcDefs =
            buildFuncDefMap mlirModule

        callOps =
            findOpsNamed "eco.call" mlirModule
    in
    List.filterMap (checkCallOp externs globals funcDefs) callOps


{-| Returns the module's top-level `func.func` ops keyed by their `sym_name`.
Of two with the same name, the later one is kept.
-}
buildFuncDefMap : MlirModule -> Dict String MlirOp
buildFuncDefMap mlirModule =
    let
        symbolOps =
            findSymbolOps mlirModule
    in
    List.foldl
        (\( name, op ) acc ->
            if op.name == "func.func" then
                Dict.insert name op acc

            else
                acc
        )
        Dict.empty
        symbolOps


{-| Returns the violation for the `eco.call` `op`, if it has one, given the
function definitions `funcDefs`.

A leading `@` is dropped from the callee before it is looked up. An op with no
`callee` attribute gives `Nothing`.

-}
checkCallOp : Set String -> Dict String String -> Dict String MlirOp -> MlirOp -> Maybe Violation
checkCallOp externs globals funcDefs op =
    case getStringAttr "callee" op of
        Nothing ->
            Nothing

        Just callee ->
            let
                calleeName =
                    if String.startsWith "@" callee then
                        String.dropLeft 1 callee

                    else
                        callee
            in
            case Dict.get calleeName funcDefs of
                Nothing ->
                    Just
                        { opId = op.id
                        , opName = op.name
                        , message = "eco.call references undefined function '" ++ calleeName ++ "'"
                        }

                Just _ ->
                    if isExternPlaceholder externs calleeName then
                        case findRealDefinition externs globals calleeName funcDefs of
                            Nothing ->
                                Nothing

                            Just realName ->
                                Just
                                    { opId = op.id
                                    , opName = op.name
                                    , message =
                                        "eco.call targets extern placeholder '"
                                            ++ calleeName
                                            ++ "' but real definition '"
                                            ++ realName
                                            ++ "' exists"
                                    }

                    else
                        Nothing


{-| The explicit stable symbol of a node known to be an extern. -}
isExternPlaceholder : Set String -> String -> Bool
isExternPlaceholder externs name = Set.member name externs


{-| Returns the name of a function in `funcDefs`, other than `stubName`, that
has the same base name as `stubName` and is not an extern placeholder. Of
several, the first in name order is returned.
-}
findRealDefinition : Set String -> Dict String String -> String -> Dict String MlirOp -> Maybe String
findRealDefinition externs globals stubName funcDefs =
    let
        baseName =
            Dict.get stubName globals
    in
    Dict.keys funcDefs
        |> List.filter
            (\funcName ->
                funcName
                    /= stubName
                    && Dict.get funcName globals
                    == baseName
                    && baseName /= Nothing
                    && not (isExternPlaceholder externs funcName)
            )
        |> List.head
