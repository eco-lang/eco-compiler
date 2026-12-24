module TestLogic.Monomorphize.RegistryNodeTypeConsistency exposing (expectRegistryNodeTypeConsistency, Violation)

{-| Checks that the specialization registry and the graph's nodes agree on the
type of every specialization, so that code reading a specialization's type
from the registry sees the type its node was built with.

A _specialization_ is one definition at one `MonoType`, numbered by a
`SpecId`. A monomorphized `MonoGraph` holds each specialization in two places,
both indexed by that `SpecId`: its node in `nodes`, which carries the node's
own `MonoType`, and its entry in the registry's `reverseMapping`, which pairs
the specialized global with a separately stored `MonoType`. Monomorphization
writes and updates the two at different points, and nothing in their types
keeps them equal.

`expectRegistryNodeTypeConsistency` runs a source module through
`TestLogic.TestPipeline.runToMono` (`Config.default`: the solver engine with
lambda-set specialization) and checks the graph it returns:

  - A module that fails to compile fails the check, with the pipeline's
    message.
  - Each `reverseMapping` entry that holds a specialization must have a node
    at the same `SpecId`. A missing node is reported.
  - Where both exist, the registry's type must have the node type's layout
    (`sameLayout`: `Mono.eqLayout` with type variables compared by constraint
    only), including how a function type groups its parameters into stages.
    Lambda-set annotations are not compared. Under the solver engine a registry
    key records the set of the demand, the use that created the specialization,
    while the node records its own type as solved, whose set can be ⊤ (not
    known). A partially applied two-argument function can have the key
    `LSet [2]` and the node `LTop 18`. Whether the two annotations should also
    have to agree is an open question.
  - A constructor specialization (`MonoCtor` node) is registered at the
    function type it was requested at (`Int -> Box`) while its node holds the
    constructed type (`Box`). The registry type's parameters must have the
    layouts of the constructor's field types, and its final result the node
    type's layout. Lambda-set analysis reads a constructor's payload sets from
    those parameters.

Empty `reverseMapping` slots, which pruning leaves for removed
specializations, are skipped. Every violation found is reported in one
failure, in `SpecId` order.

Among what is not checked: a node with no registry entry, the graph of the
substitution engine, and the graph after global optimization.

@docs expectRegistryNodeTypeConsistency, Violation

-}

import Array
import Compiler.Core.Id as Id
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Dict
import Expect exposing (Expectation)
import Hash
import TestLogic.TestPipeline as Pipeline


{-| One disagreement found by the check. `context` names the specialization,
as `SpecId` followed by its number, and `message` says what is wrong with it.
-}
type alias Violation =
    { context : String
    , message : String
    }


{-| Compiles `srcModule` to a monomorphized graph and passes if every
specialization in the registry has a node whose type agrees with the registry's
type for it, as the module docstring defines agreement. Otherwise it fails, with
every violation found, or with the pipeline's message if the module does not
compile.
-}
expectRegistryNodeTypeConsistency : Src.Module -> Expectation
expectRegistryNodeTypeConsistency srcModule =
    case Pipeline.runToMono srcModule of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { monoGraph } ->
            let
                violations =
                    checkRegistryNodeTypeConsistency monoGraph
            in
            if List.isEmpty violations then
                Expect.pass

            else
                Expect.fail (formatViolations violations)


{-| Returns one violation for each registry entry that has no node at its
`SpecId`, or whose type does not agree with its node's, in `SpecId` order.
Agreement is `ctorRowMatches` for a `MonoCtor` node and `sameLayout` for any
other. Empty registry slots are skipped.
-}
checkRegistryNodeTypeConsistency : Mono.MonoGraph -> List Violation
checkRegistryNodeTypeConsistency (Mono.MonoGraph data) =
    Array.toIndexedList data.registry.reverseMapping
        |> List.foldl
            (\( specId, maybeEntry ) acc ->
                case maybeEntry of
                    Nothing ->
                        acc

                    Just ( _, regMonoType ) ->
                        case Array.get specId data.nodes |> Maybe.andThen identity of
                            Nothing ->
                                acc
                                    ++ [ { context = "SpecId " ++ String.fromInt specId
                                         , message =
                                            "MONO_017 violation: SpecId in registry.reverseMapping but not in graph.nodes"
                                         }
                                       ]

                            Just (Mono.MonoCtor _ shape nType) ->
                                if ctorRowMatches shape.fieldTypes nType regMonoType then
                                    acc

                                else
                                    acc
                                        ++ [ { context = "SpecId " ++ String.fromInt specId
                                             , message =
                                                "MONO_017 violation (constructor): registry MonoType is not the function from the fields to the node MonoType\n"
                                                    ++ "  registry: "
                                                    ++ monoTypeToString regMonoType
                                                    ++ "\n"
                                                    ++ "  node:     "
                                                    ++ monoTypeToString nType
                                             }
                                           ]

                            Just node ->
                                let
                                    nType =
                                        nodeType node
                                in
                                if not (sameLayout nType regMonoType) then
                                    acc
                                        ++ [ { context = "SpecId " ++ String.fromInt specId
                                             , message =
                                                "MONO_017 violation: registry MonoType != node MonoType\n"
                                                    ++ "  registry: "
                                                    ++ monoTypeToString regMonoType
                                                    ++ "\n"
                                                    ++ "  node:     "
                                                    ++ monoTypeToString nType
                                             }
                                           ]

                                else
                                    acc
            )
            []


{-| Returns whether `regT`, a constructor's registry type, is a function from
`fieldTypes` to `nodeT`, the constructed type, comparing with `sameLayout`. The
parameters may be grouped into any number of stages. For a constructor without
fields, `regT` must be the constructed type itself.
-}
ctorRowMatches : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType -> Bool
ctorRowMatches fieldTypes nodeT regT =
    case fieldTypes of
        [] ->
            sameLayout nodeT regT

        _ ->
            case regT of
                Mono.MFunction _ args result ->
                    if List.length args > List.length fieldTypes then
                        False

                    else
                        sameLayoutList (List.map Hash.value args) (List.take (List.length args) fieldTypes)
                            && ctorRowMatches (List.drop (List.length args) fieldTypes) nodeT (Hash.value result)

                _ ->
                    False


{-| Returns whether two types are equal as `Mono.eqLayout` decides it, except
that two type variables with the same constraint are equal whatever their ids.
An unresolved variable has no layout of its own, and the solver engine can
number the one in a phantom type argument differently in a registry key and in
the node it keys, such as `Box` keyed at `MVar 4` with its node at `MVar 124`.
-}
sameLayout : Mono.MonoType -> Mono.MonoType -> Bool
sameLayout a b =
    case ( a, b ) of
        ( Mono.MFunction _ argsA retA, Mono.MFunction _ argsB retB ) ->
            sameLayoutList (List.map Hash.value argsA) (List.map Hash.value argsB) && sameLayout (Hash.value retA) (Hash.value retB)

        ( Mono.MList xa, Mono.MList xb ) ->
            sameLayout (Hash.value xa) (Hash.value xb)

        ( Mono.MTuple xsa, Mono.MTuple xsb ) ->
            sameLayoutList (List.map Hash.value (Mono.tupleToList xsa)) (List.map Hash.value (Mono.tupleToList xsb))

        ( Mono.MRecord fieldsA, Mono.MRecord fieldsB ) ->
            Dict.keys fieldsA
                == Dict.keys fieldsB
                && sameLayoutList (List.map Hash.value (Dict.values fieldsA)) (List.map Hash.value (Dict.values fieldsB))

        ( Mono.MCustom homeA nameA argsA, Mono.MCustom homeB nameB argsB ) ->
            nameA == nameB && homeA == homeB && sameLayoutList (List.map Hash.value argsA) (List.map Hash.value argsB)

        ( Mono.MVar _ constraintA, Mono.MVar _ constraintB ) ->
            constraintA == constraintB

        _ ->
            a == b


{-| Returns whether two lists of types have the same length and are `sameLayout`
at each position.
-}
sameLayoutList : List Mono.MonoType -> List Mono.MonoType -> Bool
sameLayoutList xs ys =
    List.length xs == List.length ys && List.all identity (List.map2 sameLayout xs ys)


{-| Returns the `MonoType` a node carries. It gives the same result as
`Mono.nodeType`.
-}
nodeType : Mono.MonoNode -> Mono.MonoType
nodeType node =
    case node of
        Mono.MonoDefine _ t ->
            t

        Mono.MonoTailFunc _ _ t ->
            t

        Mono.MonoCtor _ _ t ->
            t

        Mono.MonoEnum _ _ _ t ->
            t

        Mono.MonoExtern t ->
            t

        Mono.MonoManagerLeaf _ t ->
            t

        Mono.MonoPortIncoming _ t ->
            t

        Mono.MonoPortOutgoing _ t ->
            t


{-| Builds the failure message: each violation as its context, a colon and its
message, separated by blank lines.
-}
formatViolations : List Violation -> String
formatViolations violations =
    violations
        |> List.map (\v -> v.context ++ ": " ++ v.message)
        |> String.join "\n\n"



-- ============================================================================
-- TYPE HELPERS
-- ============================================================================


{-| Renders a `MonoType` as Elm-like text for a failure message.

The rendering loses information, so two different types can print the same.
Lambda-set annotations and stored hashes are left out. A custom type shows
only its name, without its module or type arguments, and a type variable
shows only its id number. Record fields come out in reverse order of their
names, compared as strings. A function's single parameter is not
parenthesised, even when it is itself a function.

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
