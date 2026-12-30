module TestLogic.Monomorphize.FullyMonomorphicNoCEcoValue exposing (expectFullyMonomorphicNoCEcoValue, expectFullyMonomorphicNoCEcoValueSubst, Violation)

{-| Checks that a specialization whose key type is concrete has a concrete
signature: no type variable, of either constraint, in the types that the key
determines.

A _specialization_ is one copy of a definition made for one type, its _key
type_, and the graph's specialization registry records each by its SpecId. A
key type is _fully monomorphic_ when it holds no type variable (`MVar`) of
either constraint. Only those specializations are checked; one whose key still
holds a variable is skipped.

`expectFullyMonomorphicNoCEcoValue` compiles a program with
`TestLogic.TestPipeline.runToMono`, which uses the solver engine
(`EngineSolver`, the default), and `expectFullyMonomorphicNoCEcoValueSubst`
with `TestLogic.TestPipeline.runToMonoStage5`, which uses the substitution
engine (`EngineSubst`). Both then make the same checks. In each such
specialization they search its _signature_ for an `MVar _ CEcoValue` (a variable
whose values are always boxed) or an `MVar _ CNumber` (a variable known only to
be a number): the node's own type, the parameter types of a `MonoTailFunc`, and,
for a `MonoDefine` whose body is a closure, that closure's type and parameter
types. A constructor or enum node has its own type checked. A variable in any of
these means that the specialization's key was computed wrongly, or that what the
key says of the variable did not reach the node. Each type is searched to any
depth.

Separately, every registry entry's key type is searched for an
`MVar _ CNumber`, fully monomorphic or not. Both engines keep a number variable
as a residual until `Compiler.Monomorphize.Prune` closes it to `MInt`, and
Prune closes `registry.reverseMapping` as well as the nodes, so a key that still
holds one is a residual Prune failed to close. Without this check such a key
would only be skipped as not fully monomorphic.

Among what is not checked: the types inside a body. A `CNumber` variable there is
Prune's to close, and nothing here looks for one it left. A rule of no
`CEcoValue` variable anywhere in the node would be too strong, because correct
output has them there: in an empty list or a `let`-bound function whose type is
never constrained (`let add x y = x`, whose `y` stays a variable), and in the
result of a comparison operator in the programs that hit a known gap in the type
checker, where a type variable recorded for an expression is in no constraint,
or comes from no enclosing type scheme. `MonoExtern` nodes and effect-manager
leaves are not checked either.

@docs expectFullyMonomorphicNoCEcoValue, expectFullyMonomorphicNoCEcoValueSubst, Violation

-}

import Array
import Compiler.Core.Id as Id
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Dict
import Expect exposing (Expectation)
import Hash
import TestLogic.TestPipeline as Pipeline


{-| One type found holding a type variable: a type in a signature, or a registry
key type.

`context` names the specialization by its SpecId and key type, then says
`registry key`, or gives the position in the signature, after `closure` for a
type of the node's closure. `message` gives the whole type and the ids of the
variables, a `CNumber` one marked `(number)`, and for a signature the position
again.

-}
type alias Violation =
    { context : String
    , message : String
    }


{-| Compiles `srcModule` with `TestLogic.TestPipeline.runToMono` and passes
when no specialization with a fully monomorphic key type holds a type variable
in its signature and no registry key type holds a number variable, as the module
docstring describes. If `runToMono` returns an error, it fails with that error,
and otherwise with a count and list of the violations.
-}
expectFullyMonomorphicNoCEcoValue : Src.Module -> Expectation
expectFullyMonomorphicNoCEcoValue =
    expectWith Pipeline.runToMono


{-| `expectFullyMonomorphicNoCEcoValue` under the substitution engine: the
program is compiled with `TestLogic.TestPipeline.runToMonoStage5`.
-}
expectFullyMonomorphicNoCEcoValueSubst : Src.Module -> Expectation
expectFullyMonomorphicNoCEcoValueSubst =
    expectWith Pipeline.runToMonoStage5


{-| Compiles `srcModule` with `runner` and makes the checks of the module
docstring on the graph it returns.
-}
expectWith : (Src.Module -> Result String Pipeline.MonoArtifacts) -> Src.Module -> Expectation
expectWith runner srcModule =
    case runner srcModule of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { monoGraph } ->
            let
                violations =
                    checkFullyMonomorphicNoCEcoValue monoGraph
            in
            if List.isEmpty violations then
                Expect.pass

            else
                Expect.fail (formatViolations violations)


{-| Returns, in SpecId order, a violation for every registry key type that
holds a number variable, and the violations in every specialization of the
graph whose key type is fully monomorphic. An empty registry slot, which is a
pruned specialization, and a SpecId with no node are skipped.
-}
checkFullyMonomorphicNoCEcoValue : Mono.MonoGraph -> List Violation
checkFullyMonomorphicNoCEcoValue (Mono.MonoGraph data) =
    Array.toIndexedList data.registry.reverseMapping
        |> List.foldl
            (\( specId, maybeEntry ) acc ->
                case maybeEntry of
                    Nothing ->
                        acc

                    Just ( _, keyMonoType ) ->
                        if hasNumberVar keyMonoType then
                            acc
                                ++ [ { context = "SpecId " ++ String.fromInt specId ++ " (key: " ++ monoTypeToString keyMonoType ++ ") registry key"
                                     , message =
                                        "MONO_028 violation: a number type variable survived Prune in the registry's key type\n"
                                            ++ "  type: "
                                            ++ monoTypeToString keyMonoType
                                            ++ "\n"
                                            ++ "  type variables: "
                                            ++ String.join ", " (collectTypeVars keyMonoType)
                                     }
                                   ]

                        else if not (isFullyMonomorphic keyMonoType) then
                            acc

                        else
                            case Array.get specId data.nodes |> Maybe.andThen identity of
                                Nothing ->
                                    acc

                                Just node ->
                                    acc ++ checkNodeSignature specId keyMonoType node
            )
            []



-- ============================================================================
-- FULLY MONOMORPHIC CHECK
-- ============================================================================


{-| Returns whether `monoType` holds an `MVar _ CNumber` at any depth.
-}
hasNumberVar : Mono.MonoType -> Bool
hasNumberVar monoType =
    List.any (String.endsWith "(number)") (collectTypeVars monoType)


{-| Returns whether `monoType` holds no type variable of either constraint.
-}
isFullyMonomorphic : Mono.MonoType -> Bool
isFullyMonomorphic monoType =
    not (Mono.containsAnyMVar monoType)



-- ============================================================================
-- NODE-LEVEL CHECK
-- ============================================================================


{-| Returns the violations in the signature of `node`, the node of
specialization `specId` with key type `keyType`, each with a context naming
both.

A `MonoExtern` node (what a kernel definition, among others, becomes) or an
effect-manager leaf is not checked. A constructor or enum node has its own type
checked. Any other node has its type checked, with the parameter types of a
`MonoTailFunc`, and the type and parameter types of the closure a `MonoDefine`
is, when it is one.

-}
checkNodeSignature : Int -> Mono.MonoType -> Mono.MonoNode -> List Violation
checkNodeSignature specId keyType node =
    let
        ctx =
            "SpecId " ++ String.fromInt specId ++ " (key: " ++ monoTypeToString keyType ++ ")"
    in
    case node of
        Mono.MonoDefine expr monoType ->
            checkType ctx "node type" monoType
                ++ (case expr of
                        Mono.MonoClosure info _ closureType ->
                            checkType (ctx ++ " closure") "closure type" closureType
                                ++ checkParamTypes (ctx ++ " closure") info.params

                        _ ->
                            []
                   )

        Mono.MonoTailFunc params _ monoType ->
            checkType ctx "node type" monoType
                ++ checkParamTypes ctx params

        Mono.MonoPortIncoming _ monoType ->
            checkType ctx "node type" monoType

        Mono.MonoPortOutgoing _ monoType ->
            checkType ctx "node type" monoType

        Mono.MonoExtern _ ->
            []

        Mono.MonoManagerLeaf _ _ ->
            []

        Mono.MonoCtor _ _ monoType ->
            checkType ctx "ctor type" monoType

        Mono.MonoEnum _ _ _ monoType ->
            checkType ctx "enum type" monoType



-- ============================================================================
-- TYPE CHECK HELPERS
-- ============================================================================


{-| Returns one violation if `monoType` holds an `MVar` of either constraint at
any depth, and none otherwise. Its context is `ctx` followed by `position`.
-}
checkType : String -> String -> Mono.MonoType -> List Violation
checkType ctx position monoType =
    let
        vars =
            collectTypeVars monoType
    in
    if List.isEmpty vars then
        []

    else
        [ { context = ctx ++ " " ++ position
          , message =
                "MONO_024 violation: type variable in the signature of a fully monomorphic specialization\n"
                    ++ "  position: "
                    ++ position
                    ++ "\n"
                    ++ "  type: "
                    ++ monoTypeToString monoType
                    ++ "\n"
                    ++ "  type variables: "
                    ++ String.join ", " vars
          }
        ]


{-| Returns the violations in the types of `params`, each with a position naming
its parameter.
-}
checkParamTypes : String -> List ( String, Mono.MonoType ) -> List Violation
checkParamTypes ctx params =
    List.concatMap
        (\( paramName, paramType ) ->
            checkType ctx ("param=" ++ paramName) paramType
        )
        params


{-| Returns the ids of the type variables in `monoType`, searched through lists,
functions, tuples, records and custom type arguments, one entry per
occurrence. A `CNumber` variable's id is followed by `(number)`.
-}
collectTypeVars : Mono.MonoType -> List String
collectTypeVars monoType =
    case monoType of
        Mono.MVar mvarId Mono.CEcoValue ->
            [ String.fromInt (Id.toComparable mvarId) ]

        Mono.MVar mvarId Mono.CNumber ->
            [ String.fromInt (Id.toComparable mvarId) ++ " (number)" ]

        Mono.MList inner ->
            collectTypeVars (Hash.value inner)

        Mono.MFunction _ args result ->
            List.concatMap (\arg -> collectTypeVars (Hash.value arg)) args
                ++ collectTypeVars (Hash.value result)

        Mono.MTuple elems ->
            List.concatMap (\el -> collectTypeVars (Hash.value el)) (Mono.tupleToList elems)

        Mono.MRecord fields ->
            Dict.foldl (\_ fieldType acc -> acc ++ collectTypeVars (Hash.value fieldType)) [] fields

        Mono.MCustom _ _ args ->
            List.concatMap (\arg -> collectTypeVars (Hash.value arg)) args

        _ ->
            []



-- ============================================================================
-- FORMATTING
-- ============================================================================


{-| Returns the failure message for `violations`: a heading with their count,
then each violation's context and message, separated by blank lines.
-}
formatViolations : List Violation -> String
formatViolations violations =
    "MONO_024/MONO_028 violations found ("
        ++ String.fromInt (List.length violations)
        ++ "):\n\n"
        ++ (violations
                |> List.map (\v -> v.context ++ ": " ++ v.message)
                |> String.join "\n\n"
           )


{-| Returns a short rendering of `monoType` for messages. A custom type shows
only its name, a type variable only its id, and a function no lambda set; a
record's fields appear in reverse alphabetical order.
-}
monoTypeToString : Mono.MonoType -> String
monoTypeToString monoType =
    case monoType of
        Mono.MInt ->
            "Int"

        Mono.MFloat ->
            "Float"

        Mono.MBool ->
            "Bool"

        Mono.MChar ->
            "Char"

        Mono.MString ->
            "String"

        Mono.MUnit ->
            "()"

        Mono.MList elementType ->
            "List " ++ monoTypeToString (Hash.value elementType)

        Mono.MTuple elements ->
            "(" ++ String.join ", " (List.map (\e -> monoTypeToString (Hash.value e)) (Mono.tupleToList elements)) ++ ")"

        Mono.MRecord fields ->
            let
                fieldStrs =
                    Dict.foldl
                        (\name ty acc -> (name ++ " : " ++ monoTypeToString (Hash.value ty)) :: acc)
                        []
                        fields
            in
            "{ " ++ String.join ", " fieldStrs ++ " }"

        Mono.MCustom _ name _ ->
            name

        Mono.MFunction _ params result ->
            let
                paramStr =
                    case params of
                        [ single ] ->
                            monoTypeToString (Hash.value single)

                        multiple ->
                            "(" ++ String.join ", " (List.map (\p -> monoTypeToString (Hash.value p)) multiple) ++ ")"
            in
            paramStr ++ " -> " ++ monoTypeToString (Hash.value result)

        Mono.MVar mvarId _ ->
            String.fromInt (Id.toComparable mvarId)
