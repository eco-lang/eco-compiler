module Compiler.MonoOpt.TaggedUnionsTest exposing (suite)

{-| Tests of `Compiler.MonoOpt.TaggedUnions`, which chooses the custom types whose
constructor is held in spare bits of the value's word. A one-field constructor is
_bare_, needing no heap object, when its field's words leave those bits free. Were a
constructor whose field uses them called bare, two different values could get the same
word.

The tests read the choice as the labels `censusLabels` gives the constructors. The
fixture is a table of constructor shapes, with no kernel-visible types and no meets.
In it `Rec` is the record `{ n : Int }`.

  - `type T = A String | B Int | C | D Int Int`: `A` is `bare`, `B`
    `alloc-unboxed`, `C` `nullary` and `D` `alloc-fields`.
  - `type U = U1 Color | U2 Rec`, where `Color` has a constructor without fields:
    `U1` is `alloc-constant-type` and `U2` `bare`.
  - `type V = V1 T | V2 Rec`: `V1` holds a tagged type, so it is `alloc-nested`,
    and `V2` is `bare`.
  - `type W = W1 Int | W2 Int` has no bare constructor, and is
    `excluded-no-bare`. So is `type Tree = Leaf | Node Tree`, whose only field is of
    the type itself.
  - `type P = P1 String | P2 Rec` is the payload of the nullable type
    `type Opt = None | Some P`, and has two `bare` constructors, as it would have without `Opt`.
  - A type of 768 constructors is tagged, and one of 769 is `excluded-too-many-ctors`. The
    numbers above belong to the null words of nullable types.
  - The first constructor of `Dict`, a kernel-owned type, is
    `excluded-kernel-owned`.
  - The table `CtorCensus.render` writes has one row for the constructor `A`, and
    its last column, `tagged`, holds `bare`.

Among what is not tested: types excluded because of a meet or because kernel code sees
into them; `Maybe`; and `taggedForms`, which gives the choice to code generation.

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.TaggedUnions as TaggedUnions
import Dict
import Expect
import Test exposing (Test, describe, test)


{-| The module `Main` of an application, home of the fixture's own types.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "Main"


{-| Returns the custom type `name` of `home`, without type arguments.
-}
custom : String -> Mono.MonoType
custom name =
    Mono.mCustom home name []


{-| The record type `{ n : Int }`, a field type that allows a bare constructor.
-}
rec : Mono.MonoType
rec =
    Mono.mRecord (Dict.fromList [ ( "n", Mono.MInt ) ])


{-| Returns the shape of a constructor from its name, tag and field types.
-}
ctor : String -> Int -> List Mono.MonoType -> Mono.CtorShape
ctor name tag fields =
    { name = name, tag = tag, fieldTypes = fields }


{-| The type `Dict Int Int` of elm/core, which is kernel-owned.
-}
dict : Mono.MonoType
dict =
    Mono.mCustom ModuleName.dict "Dict" [ Mono.MInt, Mono.MInt ]


{-| The constructors of the fixture's types. Those given for `Dict` have simplified fields.
-}
shapes : Mono.LayoutMap (List Mono.CtorShape)
shapes =
    [ ( custom "T", [ ctor "A" 0 [ Mono.MString ], ctor "B" 1 [ Mono.MInt ], ctor "C" 2 [], ctor "D" 3 [ Mono.MInt, Mono.MInt ] ] )
    , ( custom "Color", [ ctor "Red" 0 [], ctor "Rgb" 1 [ Mono.MInt, Mono.MInt ] ] )
    , ( custom "U", [ ctor "U1" 0 [ custom "Color" ], ctor "U2" 1 [ rec ] ] )
    , ( custom "V", [ ctor "V1" 0 [ custom "T" ], ctor "V2" 1 [ rec ] ] )
    , ( custom "W", [ ctor "W1" 0 [ Mono.MInt ], ctor "W2" 1 [ Mono.MInt ] ] )
    , ( custom "Tree", [ ctor "Leaf" 0 [], ctor "Node" 1 [ custom "Tree" ] ] )
    , ( custom "P", [ ctor "P1" 0 [ Mono.MString ], ctor "P2" 1 [ rec ] ] )
    , ( custom "Opt", [ ctor "None" 0 [], ctor "Some" 1 [ custom "P" ] ] )
    , ( custom "Most", manyCtors 768 )
    , ( custom "TooMany", manyCtors 769 )
    , ( dict, [ ctor "RBNode_elm_builtin" 0 [ Mono.MInt, Mono.MInt ], ctor "RBEmpty_elm_builtin" 1 [] ] )
    ]
        |> List.foldl (\( k, s ) acc -> Mono.layoutMapInsert k s acc) Mono.layoutMapEmpty


{-| Returns `n` constructors, of which the first, `Held`, has a field that allows it to be bare
and the others have none.
-}
manyCtors : Int -> List Mono.CtorShape
manyCtors n =
    ctor "Held" 0 [ rec ] :: List.map (\i -> ctor ("N" ++ String.fromInt i) i []) (List.range 1 (n - 1))


{-| The nullable types of the fixture: `Opt`, whose `None` is a null word.
-}
nullable : Mono.LayoutMap Mono.NullableInfo
nullable =
    Mono.layoutMapInsert (custom "Opt") { nullCtor = "None", valueCtor = "Some", nullWord = { nullCons = False, index = Mono.nullWordMaxIndex }, nullFirst = True } Mono.layoutMapEmpty


{-| The census labels of the types in `shapes`, from the choice made on them.
-}
labels : Mono.LayoutMap (List ( String, String ))
labels =
    TaggedUnions.censusLabels shapes (TaggedUnions.choose KernelVisible.empty [] nullable shapes)


{-| Returns the constructors of the fixture type `name` with their labels.
-}
labelsOf : String -> Maybe (List ( String, String ))
labelsOf name =
    Mono.layoutMapGet (custom name) labels


{-| The tests that the module docstring lists.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.TaggedUnions"
        [ test "the four constructor forms" <|
            \_ ->
                labelsOf "T"
                    |> Expect.equal (Just [ ( "A", "bare" ), ( "B", "alloc-unboxed" ), ( "C", "nullary" ), ( "D", "alloc-fields" ) ])
        , test "a field type with a nullary constructor cannot be bare" <|
            \_ -> labelsOf "U" |> Expect.equal (Just [ ( "U1", "alloc-constant-type" ), ( "U2", "bare" ) ])
        , test "a field of a tagged type is nested" <|
            \_ -> labelsOf "V" |> Expect.equal (Just [ ( "V1", "alloc-nested" ), ( "V2", "bare" ) ])
        , test "a type with no bare constructor is dropped, and so is a self-recursive one" <|
            \_ ->
                [ labelsOf "W", labelsOf "Tree" ]
                    |> Expect.equal
                        [ Just [ ( "W1", "excluded-no-bare" ), ( "W2", "excluded-no-bare" ) ]
                        , Just [ ( "Leaf", "excluded-no-bare" ), ( "Node", "excluded-no-bare" ) ]
                        ]
        , test "a nullable type's payload is tagged like any other type" <|
            \_ -> labelsOf "P" |> Expect.equal (Just [ ( "P1", "bare" ), ( "P2", "bare" ) ])
        , test "a tagged type leaves the numbers of the null words free" <|
            \_ ->
                [ labelsOf "Most", labelsOf "TooMany" ]
                    |> List.map (Maybe.andThen List.head)
                    |> Expect.equal [ Just ( "Held", "bare" ), Just ( "Held", "excluded-too-many-ctors" ) ]
        , test "a kernel-owned type is excluded" <|
            \_ ->
                Mono.layoutMapGet dict labels
                    |> Maybe.andThen List.head
                    |> Expect.equal (Just ( "RBNode_elm_builtin", "excluded-kernel-owned" ))
        , test "the census writes the label in its tagged column" <|
            \_ ->
                CtorCensus.render (CtorCensus.build True [] labels shapes)
                    |> String.lines
                    |> List.filter (String.contains "\tA\t")
                    |> List.map (String.split "\t" >> List.reverse >> List.head)
                    |> Expect.equal [ Just "bare" ]
        ]
