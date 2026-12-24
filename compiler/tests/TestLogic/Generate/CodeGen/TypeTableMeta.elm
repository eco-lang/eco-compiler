module TestLogic.Generate.CodeGen.TypeTableMeta exposing (expectTypeTableMeta)

{-| The runtime prints a value by what the program says about the value's type, so
a wrong name, type argument or field order there can give wrong output from a
program that otherwise runs. This module checks the parts of the type table that
say those things.

The _type table_ is the `eco.type_table` op, whose attributes
`Compiler.GenerateMlir.TypeTable` lays out. A _type id_ is a position in its
`types`. Its `type_meta` holds a type's metadata: a name, flags, and a list of
_items_ whose meaning depends on the kind of type.

`expectTypeTableMeta` compiles a source module with
`TestLogic.TestPipeline.runToMlirTable`, with `names.typeDescs` off so that the
program has a type table (the descriptor form is checked by
`TestLogic.Generate.CodeGen.TypeDescs`), and checks the first top-level
`eco.type_table`:

  - `type_meta` has one entry per entry of `types`, each at least
    `[name_index, builtin, flags]`, the name index -1 or a position in `strings`;
  - a record's items list its slots in field-name order: a permutation of its
    slots, whose names are in ascending order;
  - a custom type (Custom, Wrapper, Nullable or Tagged) has a name, and its
    items are type ids of the table;
  - any other type has neither a name nor items;
  - a record's fields are in heap layout order: no field stored unboxed (an
    Int, Float or Char, or an erased wrapper of one) comes after a boxed one, as
    `Types.computeRecordLayout` lays out the record's erased field types.

A module with no type table passes, and so does one whose table has no types.

Among what is not tested: the values of `builtin` and `flags`; whether a name or a
type argument is the right one; and the order of the fields within the unboxed
group and within the boxed one.

@docs expectTypeTableMeta

-}

import Array exposing (Array)
import Compiler.IR.Source as Src
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirAttr(..), MlirModule, MlirOp)
import TestLogic.Generate.CodeGen.Invariants exposing (Violation, getArrayAttr, violationsToExpectation)
import TestLogic.TestPipeline exposing (runToMlirTable)


{-| Returns an expectation that `srcModule` compiles and that its type table's
metadata and record layouts pass the checks the module docstring lists. It fails with
the compile error, or with every violation found.
-}
expectTypeTableMeta : Src.Module -> Expectation
expectTypeTableMeta srcModule =
    case runToMlirTable srcModule of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule } ->
            violationsToExpectation (checkTypeTableMeta mlirModule)


{-| Returns the violations in the module's first top-level `eco.type_table`, and none
when it has no such op.
-}
checkTypeTableMeta : MlirModule -> List Violation
checkTypeTableMeta mlirModule =
    case List.filter (\op -> op.name == "eco.type_table") mlirModule.body |> List.head of
        Nothing ->
            []

        Just op ->
            checkTable op


{-| Returns the integers of an array attribute, leaving out its other elements. An
attribute of another kind gives none.
-}
ints : MlirAttr -> List Int
ints attr =
    case attr of
        ArrayAttr _ items ->
            List.filterMap
                (\a ->
                    case a of
                        IntAttr _ i ->
                            Just i

                        _ ->
                            Nothing
                )
                items

        _ ->
            []


{-| Returns the strings of `attrs` at their own positions, so that a name index still
fits. An attribute that is not a string becomes an empty one.
-}
strs : List MlirAttr -> Array String
strs attrs =
    List.map
        (\a ->
            case a of
                StringAttr s ->
                    s

                _ ->
                    ""
        )
        attrs
        |> Array.fromList


{-| Returns a violation at `op`, with the given message.
-}
violation : MlirOp -> String -> Violation
violation op message =
    { opId = op.id, opName = op.name, message = message }


{-| Returns the violations in one `eco.type_table` op. When `type_meta` and `types`
differ in length, that is the only one, since an entry could not then be paired with its
type.
-}
checkTable : MlirOp -> List Violation
checkTable op =
    let
        types =
            getArrayAttr "types" op |> Maybe.withDefault [] |> List.map ints |> Array.fromList

        fields =
            getArrayAttr "fields" op |> Maybe.withDefault [] |> List.map ints |> Array.fromList

        ctors =
            getArrayAttr "ctors" op |> Maybe.withDefault [] |> List.map ints |> Array.fromList

        strings =
            getArrayAttr "strings" op |> Maybe.withDefault [] |> strs

        meta =
            getArrayAttr "type_meta" op |> Maybe.withDefault [] |> List.map ints |> Array.fromList

        typeCount =
            Array.length types

        fieldAt i =
            Array.get i fields |> Maybe.withDefault []

        fieldType i =
            fieldAt i |> List.drop 1 |> List.head |> Maybe.withDefault -1

        fieldName i =
            fieldAt i |> List.head |> Maybe.andThen (\n -> Array.get n strings) |> Maybe.withDefault ""

        -- Whether a field of type `t` is stored unboxed: an Int, Float or Char, or an erased
        -- wrapper of one. It looks through at most 10 wrappers.
        unboxable depth t =
            case Array.get t types of
                Just (_ :: 0 :: pk :: _) ->
                    pk == 0 || pk == 1 || pk == 2

                Just (_ :: 7 :: firstCtor :: _) ->
                    depth < 10
                        && (case Array.get firstCtor ctors of
                                Just (_ :: _ :: firstField :: 1 :: _) ->
                                    unboxable (depth + 1) (fieldType firstField)

                                _ ->
                                    False
                           )

                _ ->
                    False

        checkEntry i entry =
            let
                m =
                    Array.get i meta |> Maybe.withDefault []

                nameIdx =
                    List.head m |> Maybe.withDefault -2

                items =
                    List.drop 3 m

                where_ =
                    "type " ++ String.fromInt i ++ ": "
            in
            if List.length m < 3 then
                [ violation op (where_ ++ "type_meta entry shorter than [name_index, builtin, flags]") ]

            else if nameIdx /= -1 && (nameIdx < 0 || nameIdx >= Array.length strings) then
                [ violation op (where_ ++ "type_meta name index out of range") ]

            else
                case entry of
                    _ :: 3 :: firstField :: count :: _ ->
                        let
                            names =
                                List.map (\s -> fieldName (firstField + s)) items

                            layoutKinds =
                                List.map (\k -> unboxable 0 (fieldType (firstField + k))) (List.range 0 (count - 1))

                            unboxedAfterBoxed =
                                List.foldl
                                    (\u ( seenBoxed, bad ) ->
                                        ( seenBoxed || not u, bad || (seenBoxed && u) )
                                    )
                                    ( False, False )
                                    layoutKinds
                                    |> Tuple.second
                        in
                        (if List.sort items /= List.range 0 (count - 1) then
                            [ violation op (where_ ++ "a record's name order is not a permutation of its slots") ]

                         else if List.sort names /= names then
                            [ violation op (where_ ++ "a record's name order is not in ascending name order") ]

                         else
                            []
                        )
                            ++ (if unboxedAfterBoxed then
                                    [ violation op (where_ ++ "a record has an unboxed field after a boxed one, unlike its heap layout") ]

                                else
                                    []
                               )

                    _ :: kind :: _ ->
                        if kind == 4 || kind == 7 || kind == 8 || kind == 9 then
                            (if nameIdx == -1 then
                                [ violation op (where_ ++ "a custom type has no name") ]

                             else
                                []
                            )
                                ++ (if List.any (\x -> x < 0 || x >= typeCount) items then
                                        [ violation op (where_ ++ "a custom type's argument is not a type id") ]

                                    else
                                        []
                                   )

                        else if nameIdx /= -1 || not (List.isEmpty items) then
                            [ violation op (where_ ++ "a structural type has a name or items") ]

                        else
                            []

                    _ ->
                        [ violation op (where_ ++ "malformed types entry") ]
    in
    if Array.isEmpty types then
        []

    else if Array.length meta /= typeCount then
        [ violation op ("type_meta has " ++ String.fromInt (Array.length meta) ++ " entries for " ++ String.fromInt typeCount ++ " types") ]

    else
        List.concat (List.indexedMap checkEntry (Array.toList types))
