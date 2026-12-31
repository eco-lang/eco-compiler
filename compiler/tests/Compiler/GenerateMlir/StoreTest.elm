module Compiler.GenerateMlir.StoreTest exposing (suite)

{-| A build that took a damaged cache file for a good one could emit wrong code. These tests check
the file formats of the MLIR fragment cache in memory: the entry and the pack of
`Compiler.GenerateMlir.Store`, and the bytes of the records of `Compiler.GenerateMlir.UnitRecord`. The store on
disk is checked by `test/scripts/check-unit-cache.py`.

The fixture is one entry of the kind `UnitEntry` with a short payload, and `record`.

What the tests establish:

  - "entry: round trip": a payload comes back under its kind, stamp and key.
  - "entry: another name": it does not come back under another key or another stamp, so an entry
    file moved to another's name is not taken for it.
  - "entry: cut short": no proper prefix of the file gives a payload.
  - "entry: one byte changed": the file gives no payload when the lowest bit of one byte is changed,
    whichever byte it is.
  - "pack: round trip": three packed payloads, one of them empty and one under a key that is not
    ASCII, come back under their keys.
  - "record: round trip": the record comes back with its type variables replaced by the first of a
    supply, and otherwise as it was.
  - "record: same bytes": two records that differ only in the lambda set of a function type and in
    the number of a type variable have the same bytes.
  - "record: cut short": no proper prefix of a record's bytes decodes.
  - "pool record: round trip" and "pool record: cut short": the same two for the record of the type
    descriptor pool.

Among what is not tested: an entry of the kind `StateEntry` or one read as another kind, and a pack
that is cut short or damaged.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Store as Store
import Compiler.GenerateMlir.UnitRecord as UnitRecord exposing (PoolRecord, UnitRecord)
import Compiler.IR.Mono as Mono
import Dict
import Eco.Hash
import Expect
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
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
                    |> Maybe.map contents
                    |> Expect.equal (Just (contents (record TypeIds.boxedMVarId Mono.topLegacy)))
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
        , test "pool record: round trip" <|
            \_ ->
                UnitRecord.decodePool (UnitRecord.encodePool pool)
                    |> Expect.equal (Just pool)
        , test "pool record: cut short" <|
            \_ ->
                let
                    bytes =
                        UnitRecord.encodePool pool
                in
                List.range 0 (Bytes.width bytes - 1)
                    |> List.filterMap (\n -> UnitRecord.decodePool (take n bytes))
                    |> List.length
                    |> Expect.equal 0
        ]


{-| The record of a pool with two units.
-}
pool : PoolRecord
pool =
    { parts = [ { bucket = 0, key = key, fragment = stamp }, { bucket = 31, key = stamp, fragment = key } ]
    , types = 12
    , collisions = 1
    }


{-| Returns the record's parts in a form that `==` compares: on JavaScript it takes any two `Bytes`
for equal, and the types are held as such.
-}
contents : UnitRecord -> ( UnitRecord, List ( Int, Int ), Maybe (List Mono.MonoType) )
contents r =
    ( { r | types = UnitRecord.noTypes }, UnitRecord.typeKeys r.types, UnitRecord.readTypes r.types )


{-| The stamp `entry` is written under: 32 hexadecimal digits, as the format requires.
-}
stamp : String
stamp =
    Eco.Hash.bytes128 (stringBytes "stamp")


{-| The key `entry` is written under, different from `stamp`.
-}
key : String
key =
    Eco.Hash.bytes128 (stringBytes "key")


{-| The payload of `entry`.
-}
payload : Bytes
payload =
    stringBytes "the payload"


{-| The bytes of an entry file that holds `payload`.
-}
entry : Bytes
entry =
    Store.encodeEntry Store.UnitEntry stamp key payload


{-| Builds a record with a value in every field. Its types cover the forms of `MonoType` except a
number variable, which should not reach code generation. Its type variables are numbered `var`, and
its function type has the lambda set `lambdas`.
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
            |> List.indexedMap (\i t -> ( ( i, 2 ^ 52 - 1 - i ), t ))
            |> UnitRecord.typesOf
    }


{-| Returns the type variable `n` places after the first of a supply.
-}
nthVar : Int -> TypeIds.MVarId
nthVar n =
    if n <= 0 then
        TypeIds.firstMVarId

    else
        Id.succ (nthVar (n - 1))


{-| Returns the UTF-8 bytes of `s`.
-}
stringBytes : String -> Bytes
stringBytes s =
    BE.encode (BE.string s)


{-| Returns the first `n` bytes of `bytes`, or no bytes when there are fewer.
-}
take : Int -> Bytes -> Bytes
take n bytes =
    BD.decode (BD.bytes n) bytes |> Maybe.withDefault (BE.encode (BE.sequence []))


{-| Returns `bytes` with the lowest bit of its byte `n`, counted from 0, changed.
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


{-| Returns the bytes as a list of numbers, which `Expect.equal` can compare and print.
-}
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
