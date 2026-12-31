module Compiler.GenerateMlir.SlicesTest exposing (suite)

{-| The key of a cached unit holds the layout of a custom type through the type's digest,
`Compiler.GenerateMlir.Slices.typeDigest`. A digest that misses a layout that code generation reads
lets old code be reused, and the program is then wrong. A digest with a layout that code generation
does not read makes units be generated again for nothing. These tests check which types' layouts the
digest of a type holds.

The fixture is a type `T` with the constructors `A Int` and `B`, in a context that has nothing but its
layout. Each entry of `changes` is a context that differs in one of the five tables a layout is made
of, for `T` alone.

What the tests establish, each for all five changes:

  - "the digest of T changes".
  - "the digest of a function type changes": with `T` as an argument, as the result, and as the result
    of a function that is an argument. Code generation takes function types apart, and reads the layout
    of a part that may be mentioned nowhere else.
  - "the digest of a type that contains T stays": a list, a tuple, a record and a custom type with `T`
    inside, and a function type that takes such a list. Code that opens the container mentions `T` too.

One more test is that `List A` and `List B` differ, and so do a record's field names: a digest without
layouts still holds the whole type.

The key of the whole type descriptor pool, `Slices.poolKey`, must change with everything that a
descriptor is made from, or a program would print and compare values by old descriptors. "the key of
the type descriptor pool" checks that it does with the stamp, the types asked for and each of the five
tables, in which `T` has its entry although no type asked for is `T`.

"an Int is written exactly" looks at the bytes, since the tests run as JavaScript, which has no Int above 2^53 to tell from
its neighbours. Below 2^53 in size an Int is its float, and from there on infinity and then its digits.

"the numbered names that a body shares with its caller" checks `Slices.sharedNames`. A function and a body that bytes fusion looks
into are hashed apart, each with its own numbers for names like `mono_cse$1`, so this alone says whether a name of the body
is one of the caller's.

Among what is not tested: that code generation reads no other layout, which `test.loopCheck` 256
checks on real programs (`test/scripts/check-loop.sh`).

-}

import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.TablesRun as TablesRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Dict
import Expect exposing (Expectation)
import Set
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir.Slices.typeDigest"
        [ describe "the digest of T changes" [ forEachChange Expect.notEqual "T" typeT ]
        , describe "the digest of a function type changes"
            [ forEachChange Expect.notEqual "Int -> T" (function [ Mono.MInt ] typeT)
            , forEachChange Expect.notEqual "T -> Int" (function [ typeT ] Mono.MInt)
            , forEachChange Expect.notEqual "(Int -> T) -> Int" (function [ function [ Mono.MInt ] typeT ] Mono.MInt)
            ]
        , describe "the digest of a type that contains T stays"
            [ forEachChange Expect.equal "List T" (Mono.mList typeT)
            , forEachChange Expect.equal "( T, Int )" (Mono.mTuple (Mono.T2 typeT Mono.MInt))
            , forEachChange Expect.equal "{ t : T }" (Mono.mRecord (Dict.singleton "t" typeT))
            , forEachChange Expect.equal "Box T" (custom "Box" [ typeT ])
            , forEachChange Expect.equal "List T -> Int" (function [ Mono.mList typeT ] Mono.MInt)
            ]
        , test "types of different structure have different digests" <|
            \_ ->
                [ Mono.mList (custom "A" [])
                , Mono.mList (custom "B" [])
                , Mono.mRecord (Dict.singleton "a" (custom "A" []))
                , Mono.mRecord (Dict.singleton "b" (custom "A" []))
                , custom "Box" [ custom "A" [] ]
                , custom "Box" [ custom "B" [] ]
                ]
                    |> List.map (digestIn unchanged)
                    |> Set.fromList
                    |> Set.size
                    |> Expect.equal 6
        , test "the key of the type descriptor pool" <|
            \_ ->
                let
                    keyIn : Ctx.Context -> String
                    keyIn ctx =
                        Slices.poolKey "a stamp" ctx Slices.emptyMemo (Set.fromList [ ( 1, 2 ), ( 3, 4 ) ])

                    others : List String
                    others =
                        [ Slices.poolKey "another stamp" unchanged Slices.emptyMemo (Set.fromList [ ( 1, 2 ), ( 3, 4 ) ])
                        , Slices.poolKey "a stamp" unchanged Slices.emptyMemo (Set.fromList [ ( 1, 2 ), ( 3, 5 ) ])
                        , Slices.poolKey "a stamp" unchanged Slices.emptyMemo (Set.fromList [ ( 1, 2 ) ])
                        , Slices.poolKey "a stamp" unchanged Slices.emptyMemo Set.empty
                        ]
                in
                (keyIn unchanged :: others ++ List.map (Tuple.second >> keyIn) changes)
                    |> Set.fromList
                    |> Set.size
                    |> Expect.equal 10
        , describe "an Int is written exactly"
            [ writes 0 "0000000000000000"
            , writes 9007199254740991 "ffffffffffff3f43"
            , writes -9007199254740991 "ffffffffffff3fc3"
            , writes 9007199254740992 ("000000000000f07f" ++ "10000000" ++ "39303037313939323534373430393932")
            , writes -9007199254740992 ("000000000000f07f" ++ "11000000" ++ "2d39303037313939323534373430393932")
            ]
        , test "the numbered names that a body shares with its caller" <|
            \_ ->
                let
                    key : List String -> List ( String, List String ) -> String
                    key own bodies =
                        hexOf (BE.encode (BE.sequence (Slices.sharedNames own bodies)))
                in
                Expect.all
                    [ \() -> key [ "mono_cse$1" ] [ ( "f", [ "mono_cse$5" ] ) ] |> Expect.notEqual (key [ "mono_cse$1" ] [ ( "f", [ "mono_cse$1" ] ) ])
                    , \() -> key [] [ ( "f", [ "mono_cse$1" ] ), ( "g", [ "mono_cse$1" ] ) ] |> Expect.notEqual (key [] [ ( "f", [ "mono_cse$1" ] ), ( "g", [ "mono_cse$2" ] ) ])
                    , \() -> key [ "mono_cse$1" ] [ ( "f", [ "mono_cse$5" ] ) ] |> Expect.equal (key [ "mono_cse$7" ] [ ( "f", [ "mono_cse$2" ] ) ])
                    , \() -> key [ "mono_cse$1" ] [ ( "f", [] ) ] |> Expect.equal ""
                    ]
                    ()
        ]


{-| A test that `Slices.int` writes `n` as the bytes `hex`.
-}
writes : Int -> String -> Test
writes n hex =
    test (String.fromInt n) <| \_ -> hexOf (BE.encode (Slices.int n)) |> Expect.equal hex


{-| Returns the bytes as hex digits.
-}
hexOf : Bytes.Bytes -> String
hexOf bytes =
    let
        digit : Int -> String
        digit n =
            String.slice n (n + 1) "0123456789abcdef"

        step : ( Int, String ) -> BD.Decoder (BD.Step ( Int, String ) String)
        step ( left, acc ) =
            if left <= 0 then
                BD.succeed (BD.Done acc)

            else
                BD.map (\b -> BD.Loop ( left - 1, acc ++ digit (b // 16) ++ digit (modBy 16 b) )) BD.unsignedInt8
    in
    BD.decode (BD.loop ( Bytes.width bytes, "" ) step) bytes |> Maybe.withDefault "?"


{-| A test for each of `changes` that `expect` holds between the digest of `t` before the change and
after it.
-}
forEachChange : (String -> String -> Expectation) -> String -> Mono.MonoType -> Test
forEachChange expect name t =
    describe name
        (List.map
            (\( change, ctx ) -> test change <| \_ -> digestIn ctx t |> expect (digestIn unchanged t))
            changes
        )


{-| Returns the digest of a type, starting with an empty memo.
-}
digestIn : Ctx.Context -> Mono.MonoType -> String
digestIn ctx t =
    Slices.typeDigest ctx t Slices.emptyMemo |> Tuple.first


typeT : Mono.MonoType
typeT =
    custom "T" []


custom : String -> List Mono.MonoType -> Mono.MonoType
custom name args =
    Mono.mCustom (ModuleName.Canonical Pkg.dummyName "Test") name args


function : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
function args result =
    Mono.mFunction (Mono.LTop 0) args result


{-| The constructors of `T`, the first with a field of the type given.
-}
shapesOfT : Mono.MonoType -> List Mono.CtorShape
shapesOfT field =
    [ { name = "A", tag = 0, fieldTypes = [ field ] }, { name = "B", tag = 1, fieldTypes = [] } ]


contextWith : List Mono.CtorShape -> Mono.ReprInfo -> Ctx.Context
contextWith shapes repr =
    Ctx.initContext (TablesRun.ofRegistry Registry.emptyRegistry) (forT shapes)
        |> Ctx.withReprInfo repr


{-| A table of a layout with an entry for `T` only.
-}
forT : a -> Mono.LayoutMap a
forT entry =
    Mono.layoutMapInsert typeT entry Mono.layoutMapEmpty


unchanged : Ctx.Context
unchanged =
    contextWith (shapesOfT Mono.MInt) Mono.emptyReprInfo


{-| A context for each table of a layout, which differs from `unchanged` in that table.
-}
changes : List ( String, Ctx.Context )
changes =
    let
        repr : Mono.ReprInfo
        repr =
            Mono.emptyReprInfo

        with : Mono.ReprInfo -> Ctx.Context
        with =
            contextWith (shapesOfT Mono.MInt)
    in
    [ ( "the constructors", contextWith (shapesOfT Mono.MString) repr )
    , ( "the constructors before erasure", with { repr | printShapes = forT (shapesOfT Mono.MString) } )
    , ( "erased", with { repr | erasedKeys = forT () } )
    , ( "nullable", with { repr | nullable = forT { nullCtor = "B", valueCtor = "A", nullWord = Mono.emptyNullWord, nullFirst = False } } )
    , ( "tagged", with { repr | tagged = forT [ ( "A", Mono.TagBoxed ), ( "B", Mono.TagNullary ) ] } )
    ]
