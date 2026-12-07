module DynamicInspectTest exposing (main)

{-| eco/system's `Dynamic` taken apart (plans/dynamic.md): `inspect`, `field`, `ctorName` and `elements` at
every kind of value, including optimised representations (an erased wrapper in a record, a nullable
Maybe, a tagged union); `inspect` of a Json Value, of a Dynamic inside a Dynamic and of a function is
`SOpaque`; `toString` prints as `Debug.toString` does; `describe` and `name` at every kind of type.

Each line prints True on both backends: under JavaScript the stubs' answers are checked instead.

-}

-- CHECK: inspect primitives: True
-- CHECK: inspect containers: True
-- CHECK: inspect records and customs: True
-- CHECK: inspect optimised forms: True
-- CHECK: opaque: True
-- CHECK: field ctorName elements: True
-- CHECK: toString: True
-- CHECK: describe: True
-- CHECK: name: True

import Array
import Dict
import Dynamic exposing (Shape(..))
import Dynamic.Type exposing (TypeDesc(..))
import Json.Encode as E
import Set
import System
import Task


type Shape
    = Circle Float
    | Square
    | Box { w : Int, h : Int }


type Temp
    = Temp Float


type Colour
    = Red
    | Green
    | Blue Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| The Ints a list of Dynamics holds, natively. -}
ints : List Dynamic.Dynamic -> List Int
ints ds =
    List.filterMap (Dynamic.to >> Result.toMaybe) ds


native : Bool -> Bool -> Bool
native nativeCheck jsCheck =
    if Dynamic.isSupported then
        nativeCheck

    else
        jsCheck


report : () -> ()
report () =
    let
        _ =
            Debug.log "inspect primitives"
                (native
                    (List.all identity
                        [ Dynamic.inspect (Dynamic.from 42) == SInt 42
                        , Dynamic.inspect (Dynamic.from 2.5) == SFloat 2.5
                        , Dynamic.inspect (Dynamic.from 'c') == SChar 'c'
                        , Dynamic.inspect (Dynamic.from "s") == SString "s"
                        , Dynamic.inspect (Dynamic.from True) == SBool True
                        , Dynamic.inspect (Dynamic.from ()) == SUnit
                        ]
                    )
                    (Dynamic.inspect (Dynamic.from 42) == SOpaque)
                )

        _ =
            Debug.log "inspect containers"
                (native
                    (List.all identity
                        [ case Dynamic.inspect (Dynamic.from [ 1, 2, 3 ]) of
                            SList xs ->
                                ints xs == [ 1, 2, 3 ]

                            _ ->
                                False
                        , case Dynamic.inspect (Dynamic.from (Array.fromList (List.range 1 40))) of
                            SArray xs ->
                                ints (Array.toList xs) == List.range 1 40

                            _ ->
                                False
                        , case Dynamic.inspect (Dynamic.from ( 1, 2 )) of
                            STuple xs ->
                                ints xs == [ 1, 2 ]

                            _ ->
                                False
                        , case Dynamic.inspect (Dynamic.from (Dict.fromList [ ( 2, 20 ), ( 1, 10 ) ])) of
                            SDict kvs ->
                                List.map (\( k, v ) -> ints [ k, v ]) kvs == [ [ 1, 10 ], [ 2, 20 ] ]

                            _ ->
                                False
                        , case Dynamic.inspect (Dynamic.from (Set.fromList [ 3, 1, 2 ])) of
                            SSet xs ->
                                ints xs == [ 1, 2, 3 ]

                            _ ->
                                False
                        ]
                    )
                    True
                )

        _ =
            Debug.log "inspect records and customs"
                (native
                    (List.all identity
                        [ case Dynamic.inspect (Dynamic.from { b = 2, a = 1 }) of
                            SRecord fs ->
                                List.map Tuple.first fs == [ "a", "b" ] && ints (List.map Tuple.second fs) == [ 1, 2 ]

                            _ ->
                                False
                        , case Dynamic.inspect (Dynamic.from (Box { w = 3, h = 4 })) of
                            SCustom "Box" [ r ] ->
                                Dynamic.field "w" r |> Maybe.andThen (Dynamic.to >> Result.toMaybe) |> (==) (Just 3)

                            _ ->
                                False
                        , Dynamic.inspect (Dynamic.from Square) == SCustom "Square" []
                        , case Dynamic.inspect (Dynamic.from (Just 5)) of
                            SCustom "Just" [ x ] ->
                                ints [ x ] == [ 5 ]

                            _ ->
                                False
                        , Dynamic.inspect (Dynamic.from nothingInt) == SCustom "Nothing" []
                        , case Dynamic.inspect (Dynamic.from errString) of
                            SCustom "Err" [ x ] ->
                                Dynamic.to x == Ok "e"

                            _ ->
                                False
                        ]
                    )
                    True
                )

        _ =
            Debug.log "inspect optimised forms"
                (native
                    (List.all identity
                        [ case Dynamic.inspect (Dynamic.from { t = Temp 1.5, s = "x" }) of
                            SRecord [ ( "s", _ ), ( "t", t ) ] ->
                                case Dynamic.inspect t of
                                    SCustom "Temp" [ f ] ->
                                        Dynamic.to f == Ok 1.5

                                    _ ->
                                        False

                            _ ->
                                False
                        , case Dynamic.inspect (Dynamic.from (Just "a")) of
                            SCustom "Just" [ x ] ->
                                Dynamic.to x == Ok "a"

                            _ ->
                                False
                        , Dynamic.inspect (Dynamic.from nothingString) == SCustom "Nothing" []
                        , List.map (Dynamic.from >> Dynamic.ctorName) [ Red, Green, Blue 1 ] == [ Just "Red", Just "Green", Just "Blue" ]
                        ]
                    )
                    True
                )

        _ =
            Debug.log "opaque"
                (List.all identity
                    [ Dynamic.inspect (Dynamic.from (E.int 1)) == SOpaque
                    , Dynamic.inspect (Dynamic.from (Dynamic.from 1)) == SOpaque
                    , Dynamic.inspect (Dynamic.from (\x -> x + 1)) == SOpaque
                    ]
                )

        _ =
            Debug.log "field ctorName elements"
                (native
                    (List.all identity
                        [ Dynamic.field "missing" (Dynamic.from { a = 1 }) == Nothing
                        , Dynamic.field "a" (Dynamic.from 5) == Nothing
                        , Dynamic.ctorName (Dynamic.from (Circle 1)) == Just "Circle"
                        , Dynamic.ctorName (Dynamic.from 1) == Nothing
                        , Maybe.map ints (Dynamic.elements (Dynamic.from [ 4, 5 ])) == Just [ 4, 5 ]
                        , Dynamic.elements (Dynamic.from "s") == Nothing
                        ]
                    )
                    (Dynamic.field "a" (Dynamic.from { a = 1 }) == Nothing && Dynamic.elements (Dynamic.from [ 1 ]) == Nothing)
                )

        _ =
            Debug.log "toString"
                (native
                    (List.all identity
                        [ Dynamic.toString (Dynamic.from { t = Temp 1.5, s = "x" }) == Debug.toString { t = Temp 1.5, s = "x" }
                        , Dynamic.toString (Dynamic.from (Dict.fromList [ ( 1, Box { w = 1, h = 2 } ) ])) == Debug.toString (Dict.fromList [ ( 1, Box { w = 1, h = 2 } ) ])
                        , Dynamic.toString (Dynamic.from [ Just 'c' ]) == "[Just 'c']"
                        ]
                    )
                    True
                )

        _ =
            Debug.log "describe"
                (native
                    (List.all identity
                        [ Dynamic.Type.describe (Dynamic.typeOf (Dynamic.from [ 1 ])) |> isListOf TInt
                        , case Dynamic.Type.describe (Dynamic.typeOf (Dynamic.from { b = "s", a = 1 })) of
                            TRecord fs ->
                                List.map (\f -> ( f.name, Dynamic.Type.describe f.type_ )) fs == [ ( "a", TInt ), ( "b", TString ) ]

                            _ ->
                                False
                        , case Dynamic.Type.describe (Dynamic.typeOf (Dynamic.from (Dict.fromList [ ( "k", 1.5 ) ]))) of
                            TDict k v ->
                                Dynamic.Type.describe k == TString && Dynamic.Type.describe v == TFloat

                            _ ->
                                False
                        , case Dynamic.Type.describe (Dynamic.typeOf (Dynamic.from (\x -> x + 1))) of
                            TFunction [ a ] r ->
                                Dynamic.Type.describe a == TInt && Dynamic.Type.describe r == TInt

                            _ ->
                                False
                        , case Dynamic.Type.describe (Dynamic.typeOf (Dynamic.from (E.int 1))) of
                            TOpaque _ ->
                                True

                            _ ->
                                False
                        , Dynamic.Type.describe (Dynamic.typeOf (Dynamic.from [])) |> isListOfVar
                        ]
                    )
                    (case Dynamic.Type.describe (Dynamic.typeOf (Dynamic.from 1)) of
                        TOpaque o ->
                            o.name == "<unknown>"

                        _ ->
                            False
                    )
                )

        _ =
            Debug.log "name"
                (native
                    (List.all identity
                        [ Dynamic.Type.name (Dynamic.typeOf (Dynamic.from (Dict.fromList [ ( "k", [ Square ] ) ]))) == "Dict.Dict String (List DynamicInspectTest.Shape)"
                        , Dynamic.Type.name (Dynamic.typeOf (Dynamic.from ( 1, "s" ))) == "( Int, String )"
                        , Dynamic.Type.name (Dynamic.typeOf (Dynamic.from { b = 'c', a = 1.5 })) == "{ a : Float, b : Char }"
                        , Dynamic.Type.name (Dynamic.typeOf (Dynamic.from (Just [ 1 ]))) == "Maybe.Maybe (List Int)"
                        ]
                    )
                    True
                )
    in
    ()


isListOf : TypeDesc -> TypeDesc -> Bool
isListOf elem t =
    case t of
        TList e ->
            Dynamic.Type.describe e == elem

        _ ->
            False


isListOfVar : TypeDesc -> Bool
isListOfVar t =
    case t of
        TList e ->
            Dynamic.Type.describe e == TVar

        _ ->
            False


nothingInt : Maybe Int
nothingInt =
    Nothing


nothingString : Maybe String
nothingString =
    Nothing


errString : Result String Int
errString =
    Err "e"
