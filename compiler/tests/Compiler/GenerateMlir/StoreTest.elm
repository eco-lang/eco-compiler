module Compiler.GenerateMlir.StoreTest exposing (suite)

{-| Tests the file formats of the MLIR fragment cache
(plans/incremental-front-end-04-mlir-fragment-cache.md C4): the entry of
`Compiler.GenerateMlir.Store` and the key record
`Compiler.GenerateMlir.UnitRecord`. The store on disk is tested by
`test/scripts/check-unit-cache.sh`.

What the tests establish:

  - "entry: round trip": a payload comes back under its kind, stamp and key.
  - "entry: another name": it does not under another key or stamp, so an entry
    file moved to another's name is not taken for it.
  - "entry: cut short" and "entry: one byte changed": no prefix of the file and no
    file with one byte changed gives a payload, whichever byte it is.
  - "pack: round trip": the records of a packed payload come back under their keys.
  - "record: round trip": every field and every form of type comes back; the
    lambda set of a function comes back as top and a type variable as the first.
  - "record: same bytes": two records whose types differ in lambda sets and
    variable numbers only have the same bytes.
  - "record: cut short": no prefix of a record's bytes decodes.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Store as Store
import Compiler.GenerateMlir.UnitRecord as UnitRecord exposing (UnitRecord)
import Compiler.IR.Mono as Mono
import Dict
import Eco.Hash
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.GenerateMlir.Store"
        [ test "entry: round trip" <|
            \_ ->
                Store.decodeEntry Store.UnitEntry stamp key entry
                    |> Maybe.map bytesOf
                    |> Expect.equal (Just (bytesOf payload))
        , test "entry: another name" <|
            \_ ->
                [ Store.decodeEntry Store.UnitEntry stamp stamp entry
                , Store.decodeEntry Store.UnitEntry key key entry
                ]
                    |> List.filterMap identity
                    |> List.length
                    |> Expect.equal 0
        , test "entry: cut short" <|
            \_ ->
                List.range 0 (Bytes.width entry - 1)
                    |> List.filterMap (\n -> Store.decodeEntry Store.UnitEntry stamp key (take n entry))
                    |> List.length
                    |> Expect.equal 0
        , test "entry: one byte changed" <|
            \_ ->
                List.range 0 (Bytes.width entry - 1)
                    |> List.filter (\n -> Store.decodeEntry Store.UnitEntry stamp key (flipAt n entry) /= Nothing)
                    |> Expect.equal []
        , test "pack: round trip" <|
            \_ ->
                Store.encodePack [ ( "a", payload ), ( "b", BE.encode (BE.sequence []) ), ( "é", stringBytes "x" ) ]
                    |> Store.decodePack
                    |> Maybe.map (Dict.map (\_ b -> bytesOf b))
                    |> Expect.equal (Just (Dict.fromList [ ( "a", bytesOf payload ), ( "b", [] ), ( "é", bytesOf (stringBytes "x") ) ]))
        , test "record: round trip" <|
            \_ ->
                UnitRecord.decode (UnitRecord.encode (record (nthVar 7) Mono.topLegacy))
                    |> Expect.equal (Just (record TypeIds.firstMVarId Mono.topLegacy))
        , test "record: same bytes" <|
            \_ ->
                bytesOf (UnitRecord.encode (record (nthVar 7) (Mono.LSet [])))
                    |> Expect.equal (bytesOf (UnitRecord.encode (record (nthVar 9) Mono.topLegacy)))
        , test "record: cut short" <|
            \_ ->
                let
                    bytes =
                        UnitRecord.encode (record TypeIds.firstMVarId Mono.topLegacy)
                in
                List.range 0 (Bytes.width bytes - 1)
                    |> List.filterMap (\n -> UnitRecord.decode (take n bytes))
                    |> List.length
                    |> Expect.equal 0
        ]


stamp : String
stamp =
    Eco.Hash.bytes128 (stringBytes "stamp")


key : String
key =
    Eco.Hash.bytes128 (stringBytes "key")


payload : Bytes
payload =
    stringBytes "the payload"


entry : Bytes
entry =
    Store.encodeEntry Store.UnitEntry stamp key payload


{-| A record with every form of type that reaches code generation (a number
variable does not, MONO\_002, and has the layout of `Int`), its type variables numbered `var` and its
function type's lambda set `lambdas`.
-}
record : TypeIds.MVarId -> Mono.LambdaSetAnno -> UnitRecord
record var lambdas =
    let
        maybeInt =
            Mono.mCustom (ModuleName.Canonical ( "elm", "core" ) "Maybe") "Maybe" [ Mono.MInt ]
    in
    { unit = "author/project:Module#1"
    , fragment = Eco.Hash.bytes128 payload
    , specs = 3
    , ops = 5
    , symbols = [ "Module_a_$_0", "Module_é_$_1" ]
    , lambdas = [ "Module_a_$_0_lam" ]
    , decls = [ ( "Elm_Kernel_List_cons", key ) ]
    , managers = [ "Platform.Task" ]
    , types =
        [ Mono.mFunction lambdas [ Mono.MFloat, maybeInt ] (Mono.mList Mono.MString)
        , Mono.mTuple (Mono.T2 maybeInt Mono.MChar)
        , Mono.mTuple (Mono.T3 Mono.MBool Mono.MUnit (Mono.MVar var Mono.CEcoValue))
        , Mono.mRecord (Dict.fromList [ ( "x", Mono.MVar var Mono.CEcoValue ), ( "y", maybeInt ) ])
        , Mono.mRecord Dict.empty
        , Mono.MInt
        ]
    }


{-| The type variable `n` places after the first of a supply.
-}
nthVar : Int -> TypeIds.MVarId
nthVar n =
    if n <= 0 then
        TypeIds.firstMVarId

    else
        Id.succ (nthVar (n - 1))


stringBytes : String -> Bytes
stringBytes s =
    BE.encode (BE.string s)


take : Int -> Bytes -> Bytes
take n bytes =
    BD.decode (BD.bytes n) bytes |> Maybe.withDefault (BE.encode (BE.sequence []))


{-| `bytes` with the lowest bit of its byte `n` changed.
-}
flipAt : Int -> Bytes -> Bytes
flipAt n bytes =
    bytesOf bytes
        |> List.indexedMap
            (\i b ->
                BE.unsignedInt8
                    (if i /= n then
                        b

                     else if modBy 2 b == 0 then
                        b + 1

                     else
                        b - 1
                    )
            )
        |> BE.sequence
        |> BE.encode


bytesOf : Bytes -> List Int
bytesOf bytes =
    BD.decode
        (BD.loop ( Bytes.width bytes, [] )
            (\( n, acc ) ->
                if n <= 0 then
                    BD.succeed (BD.Done (List.reverse acc))

                else
                    BD.map (\b -> BD.Loop ( n - 1, b :: acc )) BD.unsignedInt8
            )
        )
        bytes
        |> Maybe.withDefault []
