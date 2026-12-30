module TestLogic.Generate.MonoLayoutIntegrity exposing
    ( expectCtorLayoutsConsistent
    , expectRecordAccessMatchesLayout
    , expectRecordTupleLayoutsComplete
    )

{-| Expectations that a program's monomorphized graph agrees with itself about
the shape of its records, tuples and custom types, so that a record built
without one of its fields, a record access naming a field its record's type
lacks, or a constructor tag out of step with constructor order, is reported by
a test rather than left for code generation.

The _monomorphized graph_ is the program after each polymorphic definition
has been specialized to the types it is used at
(`Compiler.IR.Mono.MonoGraph`). Code generation computes the heap
layout of a record or tuple from its type alone, so the type carried by each
construction must describe exactly what is built. The graph's `ctorShapes`
table is keyed by custom type and holds the list of that type's constructors,
each with a name, a runtime tag and field types.

Each exposed expectation takes one source module and runs it through
`TestLogic.TestPipeline.runToMono`, so the module must meet that function's
requirements (it must define `testValue`). Monomorphization there is the
production pipeline's (the solver engine with lambda-set specialization), and
the representation passes, which erase some wrapper types, have run too. If
`runToMono` returns an error, the expectation fails with its message. Otherwise
it builds a list of checks from the graph and fails if any of them fails.

Types are compared with `Mono.eqLayout`, not `==`. The annotation on an arrow,
which says what functions can flow through it, belongs to one occurrence of the
type under the solver engine, and an annotation that says "any function" also
carries a code for where it came from, so two occurrences of one layout can
differ in their annotations only.

The expressions checked are those in the bodies of definitions, tail functions
and ports, at any depth, including the branches a `case` holds inline in its
decision tree (`MonoTraverse.foldExpr`).

What the expectations establish:

  - `expectRecordTupleLayoutsComplete`: a record creation names every field of
    its record type and no other, each with an expression of that field's type;
    a tuple creation has as many elements as its tuple type, each of the
    element's type; a record update's type is the type of the record it
    updates; and a tuple type has 2 or 3 elements, which `Mono.TupleShape`
    already guarantees, so that check cannot fail while tuples are held in one.
  - `expectRecordAccessMatchesLayout`: for each record access, the
    accessed expression has a record type that has the field, and the access
    has that field's type; for each record update, the updated expression has
    a record type holding every updated field.
  - `expectCtorLayoutsConsistent`: in every `ctorShapes` entry, the
    constructor at position `i` of the list has the tag
    `Compiler.IR.Runtime.CtorTag.effective` gives it: `i`, except for the
    constructors that function gives a reserved tag, such as elm/core's
    `Dict.RBNode_elm_builtin`.

Among what is not tested: constructor field counts and field types; a record
creation that names one field twice; the graph after global optimization; and
the substitution engine's graph.

-}

import Array
import Compiler.Core.Index as Index
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.IR.Source as Src
import Dict
import Expect
import Hash
import TestLogic.TestPipeline as Pipeline


{-| Returns an expectation that monomorphizes `srcModule` and checks that its
record and tuple constructions are complete, as the module documentation
describes.
-}
expectRecordTupleLayoutsComplete : Src.Module -> Expect.Expectation
expectRecordTupleLayoutsComplete srcModule =
    expectOnGraph srcModule
        (\graph -> collectExprChecks checkConstruction graph ++ collectTupleArityChecks graph)


{-| Returns an expectation that monomorphizes `srcModule` and fails if a record
access or record update names a field that the type of the record expression
does not have, is applied to an expression whose type is not a record, or (for
an access) has a type other than the field's.
-}
expectRecordAccessMatchesLayout : Src.Module -> Expect.Expectation
expectRecordAccessMatchesLayout srcModule =
    expectOnGraph srcModule (collectExprChecks checkRecordAccess)


{-| Returns an expectation that monomorphizes `srcModule` and fails if, for any
custom type in the graph's `ctorShapes` table, a constructor's tag differs
from the one `CtorTag.effective` gives its position.
-}
expectCtorLayoutsConsistent : Src.Module -> Expect.Expectation
expectCtorLayoutsConsistent srcModule =
    expectOnGraph srcModule collectCtorLayoutChecks


{-| Returns an expectation that monomorphizes `srcModule` and passes when every
check `collect` makes from the graph passes, or when it makes none. It fails with
the pipeline's message when `runToMono` returns an error.
-}
expectOnGraph : Src.Module -> (Mono.MonoGraph -> List (() -> Expect.Expectation)) -> Expect.Expectation
expectOnGraph srcModule collect =
    case Pipeline.runToMono srcModule of
        Err msg ->
            Expect.fail msg

        Ok { monoGraph } ->
            case collect monoGraph of
                [] ->
                    Expect.pass

                checks ->
                    Expect.all checks ()



-- ============================================================================
-- WALKS
-- ============================================================================


{-| Returns the node bodies of the graph with a label naming each node's
SpecId. Nodes without a body give none.
-}
nodeBodies : Mono.MonoGraph -> List ( String, Mono.MonoExpr )
nodeBodies (Mono.MonoGraph data) =
    Array.toIndexedList data.nodes
        |> List.filterMap
            (\( specId, maybeNode ) ->
                let
                    context =
                        "SpecId " ++ String.fromInt specId
                in
                case maybeNode of
                    Just (Mono.MonoDefine expr _) ->
                        Just ( context, expr )

                    Just (Mono.MonoTailFunc _ expr _) ->
                        Just ( context, expr )

                    Just (Mono.MonoPortIncoming expr _) ->
                        Just ( context, expr )

                    Just (Mono.MonoPortOutgoing expr _) ->
                        Just ( context, expr )

                    _ ->
                        Nothing
            )


{-| Applies `check` to every expression of every node body, at any depth, and
returns one failing check for each message it gives.
-}
collectExprChecks : (String -> Mono.MonoExpr -> List String) -> Mono.MonoGraph -> List (() -> Expect.Expectation)
collectExprChecks check graph =
    nodeBodies graph
        |> List.concatMap
            (\( context, body ) ->
                MonoTraverse.foldExpr (\e acc -> check context e ++ acc) [] body
            )
        |> List.map (\msg -> \() -> Expect.fail msg)


{-| Returns whether `p` holds of `monoType` or of any type inside it.
-}
anyTypeWithin : (Mono.MonoType -> Bool) -> Mono.MonoType -> Bool
anyTypeWithin p monoType =
    p monoType
        || (case monoType of
                Mono.MList elemType ->
                    anyTypeWithin p (Hash.value elemType)

                Mono.MTuple elemTypes ->
                    List.any (\t -> anyTypeWithin p (Hash.value t)) (Mono.tupleToList elemTypes)

                Mono.MRecord fields ->
                    List.any (\t -> anyTypeWithin p (Hash.value t)) (Dict.values fields)

                Mono.MCustom _ _ typeArgs ->
                    List.any (\t -> anyTypeWithin p (Hash.value t)) typeArgs

                Mono.MFunction _ paramTypes returnType ->
                    List.any (\t -> anyTypeWithin p (Hash.value t)) paramTypes || anyTypeWithin p (Hash.value returnType)

                _ ->
                    False
           )


{-| Returns one check, failing with `message`, for each node in which some type,
at any position `MonoTraverse.anyNodeType` reaches and at any depth, satisfies
`bad`.
-}
collectTypeChecks : String -> (Mono.MonoType -> Bool) -> Mono.MonoGraph -> List (() -> Expect.Expectation)
collectTypeChecks message bad (Mono.MonoGraph data) =
    Array.toIndexedList data.nodes
        |> List.filterMap
            (\( specId, maybeNode ) ->
                case maybeNode of
                    Just node ->
                        if MonoTraverse.anyNodeType (anyTypeWithin bad) node then
                            Just (\() -> Expect.fail ("SpecId " ++ String.fromInt specId ++ ": " ++ message))

                        else
                            Nothing

                    Nothing ->
                        Nothing
            )



-- ============================================================================
-- RECORD AND TUPLE LAYOUT COMPLETENESS
-- ============================================================================


{-| Returns the failure messages for one expression if it is a record creation, a
tuple creation or a record update that does not match its type.
-}
checkConstruction : String -> Mono.MonoExpr -> List String
checkConstruction context expr =
    case expr of
        Mono.MonoRecordCreate fieldExprs monoType ->
            case monoType of
                Mono.MRecord fieldTypes ->
                    let
                        created =
                            List.map Tuple.first fieldExprs

                        missing =
                            List.filter (\name -> not (List.member name created)) (Dict.keys fieldTypes)

                        mismatched =
                            List.filterMap
                                (\( name, e ) ->
                                    case Dict.get name fieldTypes of
                                        Nothing ->
                                            Just (context ++ ": record creation has field " ++ name ++ " that its type lacks")

                                        Just t ->
                                            if Mono.eqLayout (Mono.typeOf e) (Hash.value t) then
                                                Nothing

                                            else
                                                Just (context ++ ": record creation field " ++ name ++ " has an expression of another type than the field")
                                )
                                fieldExprs
                    in
                    List.map (\name -> context ++ ": record creation lacks field " ++ name ++ " of its type") missing
                        ++ mismatched

                _ ->
                    [ context ++ ": record creation with a non-record type" ]

        Mono.MonoTupleCreate _ elementExprs monoType ->
            case monoType of
                Mono.MTuple elementTypes ->
                    if List.length (Mono.tupleToList elementTypes) /= List.length (Mono.tupleToList elementExprs) then
                        [ context
                            ++ ": tuple creation has "
                            ++ String.fromInt (List.length (Mono.tupleToList elementExprs))
                            ++ " elements but its type has "
                            ++ String.fromInt (List.length (Mono.tupleToList elementTypes))
                        ]

                    else if not (List.all identity (List.map2 Mono.eqLayout (List.map Mono.typeOf (Mono.tupleToList elementExprs)) (List.map Hash.value (Mono.tupleToList elementTypes)))) then
                        [ context ++ ": tuple creation element types differ from its type's" ]

                    else
                        []

                _ ->
                    [ context ++ ": tuple creation with a non-tuple type" ]

        Mono.MonoRecordUpdate recordExpr _ monoType ->
            if Mono.eqLayout (Mono.typeOf recordExpr) monoType then
                []

            else
                [ context ++ ": record update's type differs from the type of the record it updates" ]

        _ ->
            []


{-| Returns one failing check per node holding a tuple type with other than 2 or
3 elements. `Mono.TupleShape` has no other sizes, so the list is always empty while
tuples are held in one.
-}
collectTupleArityChecks : Mono.MonoGraph -> List (() -> Expect.Expectation)
collectTupleArityChecks =
    collectTypeChecks "tuple type with other than 2 or 3 elements"
        (\t ->
            case t of
                Mono.MTuple elems ->
                    List.length (Mono.tupleToList elems) < 2 || List.length (Mono.tupleToList elems) > 3

                _ ->
                    False
        )



-- ============================================================================
-- RECORD ACCESS CONSISTENCY
-- ============================================================================


{-| Returns the failure messages for one expression if it is a record access or update
that does not match the type of its record expression.
-}
checkRecordAccess : String -> Mono.MonoExpr -> List String
checkRecordAccess context expr =
    case expr of
        Mono.MonoRecordAccess recordExpr fieldName accessType ->
            case Mono.typeOf recordExpr of
                Mono.MRecord fields ->
                    case Dict.get fieldName fields of
                        Just fieldType ->
                            if Mono.eqLayout (Hash.value fieldType) accessType then
                                []

                            else
                                [ context ++ ": Record access ." ++ fieldName ++ " has a type other than the field's" ]

                        Nothing ->
                            [ context ++ ": Record access ." ++ fieldName ++ " not found in record type" ]

                _ ->
                    [ context ++ ": Record access ." ++ fieldName ++ " on non-record type" ]

        Mono.MonoRecordUpdate recordExpr updates _ ->
            case Mono.typeOf recordExpr of
                Mono.MRecord fields ->
                    List.filterMap
                        (\( fName, _ ) ->
                            if Dict.member fName fields then
                                Nothing

                            else
                                Just (context ++ ": Record update has invalid field name " ++ fName)
                        )
                        updates

                _ ->
                    [ context ++ ": Record update on non-record type" ]

        _ ->
            []



-- ============================================================================
-- CONSTRUCTOR TAG ORDER
-- ============================================================================


{-| Returns a failing check for each constructor in the graph's `ctorShapes`
whose tag differs from the one `CtorTag.effective` gives its position in its
type's constructor list, and for each entry whose key is not a custom type.
-}
collectCtorLayoutChecks : Mono.MonoGraph -> List (() -> Expect.Expectation)
collectCtorLayoutChecks (Mono.MonoGraph data) =
    Mono.layoutMapFoldl
        (\customType ctors acc ->
            case customType of
                Mono.MCustom home typeName _ ->
                    List.indexedMap
                        (\idx shape ->
                            let
                                expected =
                                    CtorTag.effective home shape.name (indexFromInt idx)
                            in
                            if shape.tag /= expected then
                                Just
                                    (\() ->
                                        Expect.fail
                                            ("Constructor "
                                                ++ shape.name
                                                ++ " of "
                                                ++ typeName
                                                ++ " at position "
                                                ++ String.fromInt idx
                                                ++ " has tag "
                                                ++ String.fromInt shape.tag
                                                ++ ", expected "
                                                ++ String.fromInt expected
                                            )
                                    )

                            else
                                Nothing
                        )
                        ctors
                        |> List.filterMap identity
                        |> (\checks -> checks ++ acc)

                _ ->
                    (\() -> Expect.fail "ctorShapes has an entry whose key is not a custom type") :: acc
        )
        []
        data.ctorShapes


{-| Returns the zero-based index `n`, taking a negative `n` as 0.
-}
indexFromInt : Int -> Index.ZeroBased
indexFromInt n =
    if n <= 0 then
        Index.first

    else
        Index.next (indexFromInt (n - 1))
