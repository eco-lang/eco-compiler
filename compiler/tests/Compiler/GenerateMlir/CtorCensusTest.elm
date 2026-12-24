module Compiler.GenerateMlir.CtorCensusTest exposing (suite)

{-| Tests `Compiler.GenerateMlir.CtorCensus`, the table that lets a run count how
often each kind of constructor is built. A wrong class or id would not change what a
program computes, only make the counts misleading.

  - "levels": a type with one constructor of one field has level 1; one constructor of
    two fields, level 2; `Maybe`, level 3; and a constructor of two fields beside one
    of none, level 4.
  - "payload classes": the field of a level 1 constructor is `unboxed` for a Float and
    `boxed` for a String. The field of `Just` is `adm` for a record, `inadm` for an Int,
    and `spare` for a String, since `""` is the word that `Nothing` would take first.
  - "off gives no ids": with the census off, looking up a `Just` of a record gives
    `Nothing`.
  - "on: ids by shape, unknown shape is 0, one row per class": for a program with a `Maybe`
    of a record and a `Maybe Int`, the two `Just`s have different ids, that of the
    record is above 0, and a constructor the table does not have gets 0. The rendered
    table has three rows for a `Just`: these two and the one for bytes decoder fusion,
    which is always there.

Among what is not tested: the `+kv` mark, the tagged labels, types other than `Maybe`
that have its shape, instantiations that share a class, and
`CtorCensus.idForBytesFusionJust`.

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.IR.Mono as Mono
import Dict
import Expect
import Test exposing (Test, describe, test)


{-| Returns the constructor with the given name, tag and field types.
-}
shape : String -> Int -> List Mono.MonoType -> Mono.CtorShape
shape name tag fields =
    { name = name, tag = tag, fieldTypes = fields }


{-| The record type `{ x : Int }`.
-}
rec : Mono.MonoType
rec =
    Mono.mRecord (Dict.fromList [ ( "x", Mono.MInt ) ])


{-| Returns elm/core's `Maybe` of the given type.
-}
maybeOf : Mono.MonoType -> Mono.MonoType
maybeOf t =
    Mono.mCustom ModuleName.maybe "Maybe" [ t ]


{-| Returns the constructors of `Maybe` of the given type, `Just` first.
-}
maybeShapes : Mono.MonoType -> List Mono.CtorShape
maybeShapes t =
    [ shape "Just" 0 [ t ], shape "Nothing" 1 [] ]


{-| The tests of levels, payload classes and ids.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir.CtorCensus"
        [ test "levels" <|
            \_ ->
                [ CtorCensus.levelOf [ shape "W" 0 [ Mono.MInt ] ]
                , CtorCensus.levelOf [ shape "P" 0 [ Mono.MInt, Mono.MInt ] ]
                , CtorCensus.levelOf (maybeShapes rec)
                , CtorCensus.levelOf [ shape "A" 0 [ Mono.MInt, Mono.MInt ], shape "B" 1 [] ]
                ]
                    |> Expect.equal [ 1, 2, 3, 4 ]
        , test "payload classes" <|
            \_ ->
                let
                    cls t s =
                        CtorCensus.payloadClass (\_ -> Nothing) t s (List.head s |> Maybe.withDefault (shape "" 0 []))
                in
                [ CtorCensus.payloadClass (\_ -> Nothing) Mono.MUnit [ shape "W" 0 [ Mono.MFloat ] ] (shape "W" 0 [ Mono.MFloat ])
                , CtorCensus.payloadClass (\_ -> Nothing) Mono.MUnit [ shape "W" 0 [ Mono.MString ] ] (shape "W" 0 [ Mono.MString ])
                , cls (maybeOf rec) (maybeShapes rec)
                , cls (maybeOf Mono.MInt) (maybeShapes Mono.MInt)
                , cls (maybeOf Mono.MString) (maybeShapes Mono.MString)
                ]
                    |> Expect.equal [ "unboxed", "boxed", "adm", "inadm", "spare" ]
        , test "off gives no ids" <|
            \_ ->
                CtorCensus.idForShape (CtorCensus.build False [] Mono.layoutMapEmpty Mono.layoutMapEmpty) "Just" [ rec ]
                    |> Expect.equal Nothing
        , test "on: ids by shape, unknown shape is 0, one row per class" <|
            \_ ->
                let
                    shapes =
                        Mono.layoutMapEmpty
                            |> Mono.layoutMapInsert (maybeOf rec) (maybeShapes rec)
                            |> Mono.layoutMapInsert (maybeOf Mono.MInt) (maybeShapes Mono.MInt)

                    table =
                        CtorCensus.build True [] Mono.layoutMapEmpty shapes

                    idRec =
                        CtorCensus.idForShape table "Just" [ rec ]

                    idInt =
                        CtorCensus.idForShape table "Just" [ Mono.MInt ]
                in
                Expect.all
                    [ \_ -> Expect.notEqual idRec idInt
                    , \_ -> Expect.equal (CtorCensus.idForShape table "Nope" [ rec ]) (Just 0)
                    , \_ -> Expect.equal (Maybe.map (\i -> i > 0) idRec) (Just True)
                    , \_ ->
                        CtorCensus.render table
                            |> String.lines
                            |> List.filter (\l -> String.contains "\tJust\t" l)
                            |> List.length
                            |> Expect.equal 3
                    ]
                    ()
        ]
