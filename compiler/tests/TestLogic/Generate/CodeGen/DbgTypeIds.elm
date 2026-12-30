module TestLogic.Generate.CodeGen.DbgTypeIds exposing (expectDbgTypeIds)

{-| A type ID that points outside the module's type table is an index outside
an array, and nothing in the types of `Mlir.Mlir` prevents the code generator
from emitting one. This module checks the generated MLIR for such IDs on
`eco.dbg` ops.

The _type table_ is the `eco.type_table` op in the module's top-level body. Its
`types` attribute is an array of type descriptors, and a _type ID_ is a
position in that array, counting from 0. An `eco.dbg` op may carry an
`arg_type_ids` attribute, an array of type IDs. With `names.stable` on, the
table also carries `type_keys`, one stable key per entry of `types`, and a type
ID written outside the table is a key, which names the entry at the key's
position in `type_keys` (`Invariants.typeTableIndexOf`, as the backend's
`EcoDensifyTypeIds` reads it).

`expectDbgTypeIds` compiles a source module to MLIR with
`TestLogic.TestPipeline.runToMlirTable`, with `names.typeDescs` off so
that the program has a type table (the descriptor form is checked by
`TestLogic.Generate.CodeGen.TypeDescs`). It fails when the pipeline returns an
error. It fails when `type_keys` is present but holds an entry that is not an
integer, is not as long as `types`, is not ascending, or holds a value below
2^32, whether or not the module has an `eco.dbg` op. Otherwise it fails when an
`eco.dbg` op in the module, at any depth, carries an array `arg_type_ids` and:

  - `arg_type_ids` is not empty and the module has no type table, or the
    first top-level `eco.type_table` has no array `types` attribute;
  - an entry of `arg_type_ids` is not an integer;
  - with `type_keys`, an entry is not one of its keys;
  - an entry (or the position of its key) is negative, or not less than the
    length of `types` (so every entry is out of range when `types` is empty).

Only the first top-level `eco.type_table` is consulted. An `eco.dbg` op with no
`arg_type_ids`, one that is not an array, or an empty one, cites no type and is
not reported.

Among what is not tested: whether a type ID names the type of the value being
logged, anything about the type table beyond its `type_keys` and the length of
its `types` array, and anything about ops other than `eco.dbg` and
`eco.type_table`. A program whose MLIR has no `eco.dbg` op carrying
`arg_type_ids` passes, unless its `type_keys` is malformed.

@docs expectDbgTypeIds

-}

import Compiler.IR.Source as Src
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirAttr(..), MlirModule, MlirOp)
import TestLogic.Generate.CodeGen.Invariants
    exposing
        ( Violation
        , findOpsNamed
        , getArrayAttr
        , typeTableIndexOf
        , violationsToExpectation
        )
import TestLogic.TestPipeline exposing (runToMlirTable)


{-| Compiles `srcModule` to MLIR and passes when no `eco.dbg` op in it breaks
the rules the module docstring lists and any `type_keys` is well formed. When
`runToMlirTable` returns an error, fails with `Compilation failed:` and that
error.
-}
expectDbgTypeIds : Src.Module -> Expectation
expectDbgTypeIds srcModule =
    case runToMlirTable srcModule of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule } ->
            violationsToExpectation (checkDbgTypeIds mlirModule)


{-| Returns the violations of every `eco.dbg` op in the module, at any depth,
measured against the first top-level `eco.type_table`: the length of its
`types` array, or `Nothing` when the module has no type table or the table has
no array `types` attribute. When `type_keys` is malformed, returns one violation
of the `eco.type_table` instead, and checks no `eco.dbg` op.
-}
checkDbgTypeIds : MlirModule -> List Violation
checkDbgTypeIds mlirModule =
    let
        typeCount =
            List.filter (\op -> op.name == "eco.type_table") mlirModule.body
                |> List.head
                |> Maybe.andThen (getArrayAttr "types")
                |> Maybe.map List.length

        dbgOps =
            findOpsNamed "eco.dbg" mlirModule
    in
    case typeTableIndexOf mlirModule of
        Err msg ->
            [ { opId = "", opName = "eco.type_table", message = msg } ]

        Ok indexOf ->
            List.concatMap (checkDbgOp typeCount indexOf) dbgOps


{-| Returns the violations of one `eco.dbg` op, given `typeCount`, the number of
types in the type table, or `Nothing` when there is no usable table. An op
without an array `arg_type_ids`, or with an empty one, gives none. With no
table, a non-empty `arg_type_ids` gives one violation; otherwise each entry
that is not an integer, or that `indexOf` gives no position in the table, gives
one.
-}
checkDbgOp : Maybe Int -> (Int -> Maybe Int) -> MlirOp -> List Violation
checkDbgOp typeCount indexOf op =
    case ( getArrayAttr "arg_type_ids" op, typeCount ) of
        ( Nothing, _ ) ->
            []

        ( Just [], _ ) ->
            []

        ( Just _, Nothing ) ->
            [ { opId = op.id
              , opName = op.name
              , message = "eco.dbg has arg_type_ids but the module has no eco.type_table with a types array"
              }
            ]

        ( Just typeIds, Just count ) ->
            List.indexedMap (checkTypeId op indexOf (count - 1)) typeIds
                |> List.filterMap identity


{-| Returns a violation of `op` when `attr`, the entry at position `index` of
its `arg_type_ids`, is not an integer, or names (through `indexOf`, which maps a
type key to its position) no position from 0 to `maxTypeId` inclusive.
-}
checkTypeId : MlirOp -> (Int -> Maybe Int) -> Int -> Int -> MlirAttr -> Maybe Violation
checkTypeId op indexOf maxTypeId index attr =
    case attr of
        IntAttr _ written ->
            let
                typeId =
                    indexOf written |> Maybe.withDefault -1
            in
            if typeId < 0 || typeId > maxTypeId then
                Just
                    { opId = op.id
                    , opName = op.name
                    , message =
                        "eco.dbg arg_type_ids["
                            ++ String.fromInt index
                            ++ "]="
                            ++ String.fromInt written
                            ++ " out of range [0,"
                            ++ String.fromInt maxTypeId
                            ++ "]"
                    }

            else
                Nothing

        _ ->
            Just
                { opId = op.id
                , opName = op.name
                , message = "eco.dbg arg_type_ids[" ++ String.fromInt index ++ "] is not an integer"
                }
