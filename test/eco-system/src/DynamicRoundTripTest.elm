module DynamicRoundTripTest exposing (main)

{-| `Dynamic.to` hands back a value at a type the compiler has not checked, so a wrong type id would
give a value misread as another type. These tests check, in the order of the output lines:

  - `to (from x) == Ok x` for primitives, containers, records and custom types.
  - The same for types that the native back end, as configured by default, represents specially,
    such as wrappers around an Int, a String and a Float, and Maybes of a String and of a wrapper.
  - `to` at another type gives a `TypeMismatch` that names both types.
  - A witness of a type the program never constructs still describes its constructors.
  - Witnesses made through one polymorphic definition differ by the type they are used at, and two
    wrappers around an Int keep distinct types.
  - `Dynamic.from` passed as a function value works as a call of it does.

Under JavaScript, where a Dynamic does not know its type, a line checks the answer given there, such
as `Err NotSupported`, or is simply `True`.

-}

-- CHECK: primitives: True
-- CHECK: containers: True
-- CHECK: records and customs: True
-- CHECK: optimised forms: True
-- CHECK: mismatch: True
-- CHECK: witnessed only: True
-- CHECK: specialization: True
-- CHECK: value use: True

import Array
import Dict
import Dynamic exposing (Dynamic, TypeDesc(..), Witness)
import Json.Encode as E
import Set
import System
import Task


{-| A custom type whose constructors carry a Float, nothing and a record.
-}
type Shape
    = Circle Float
    | Square
    | Box { w : Int, h : Int }


{-| A recursive custom type.
-}
type Tree
    = Leaf
    | Node Tree Int Tree


{-| A wrapper around an Int.
-}
type UserId
    = UserId Int


{-| A wrapper around a String.
-}
type Name
    = Name String


{-| A wrapper around a Float.
-}
type Temp
    = Temp Float


{-| A wrapper around an Int, with the same content as `B`.
-}
type A
    = A Int


{-| A wrapper around an Int, with the same content as `A`.
-}
type B
    = B Int


{-| A type that is witnessed but never constructed.
-}
type Unbuilt
    = Unbuilt1 Int
    | Unbuilt2 String Bool
    | Unbuilt3


{-| A custom type that mixes bare constructors with one that carries an Int.
-}
type Colour
    = Red
    | Green
    | Blue Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns whether `to (from x)` is `Ok x`, or `Err NotSupported` under JavaScript.
-}
roundTrip : a -> Bool
roundTrip x =
    if Dynamic.isSupported then
        Dynamic.to (Dynamic.from x) == Ok x

    else
        Dynamic.to (Dynamic.from x) == (Err Dynamic.NotSupported |> Result.map (\_ -> x))


{-| An Int asked for as a String.
-}
mismatch : Result Dynamic.Error String
mismatch =
    Dynamic.to (Dynamic.from 1)


{-| The witness of the type that is never constructed.
-}
unbuilt : Witness Unbuilt
unbuilt =
    Dynamic.witness


{-| The polymorphic definition that `intWitness` and `stringWitness` share.
-}
anyWitness : Witness a
anyWitness =
    Dynamic.witness


{-| `anyWitness` used at Int.
-}
intWitness : Witness Int
intWitness =
    anyWitness


{-| `anyWitness` used at String.
-}
stringWitness : Witness String
stringWitness =
    anyWitness


{-| The witness of `A`.
-}
witnessA : Witness A
witnessA =
    Dynamic.witness


{-| The witness of `B`.
-}
witnessB : Witness B
witnessB =
    Dynamic.witness


{-| Logs the results that the output checks expect to be `True`.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "primitives"
                (List.all identity
                    [ roundTrip 42, roundTrip 2.5, roundTrip 'c', roundTrip True, roundTrip "s", roundTrip "", roundTrip () ]
                )

        _ =
            Debug.log "containers"
                (List.all identity
                    [ roundTrip [ 1, 2, 3 ]
                    , roundTrip (Array.fromList [ 1.5, 2.5 ])
                    , roundTrip ( 1, "a" )
                    , roundTrip ( 1, 2.5, 'c' )
                    , roundTrip (Dict.fromList [ ( 1, "a" ), ( 2, "b" ) ])
                    , roundTrip (Set.fromList [ 3, 1, 2 ])
                    , roundTrip (Just 5)
                    , roundTrip nothingInt
                    , roundTrip okInt
                    , roundTrip (E.object [ ( "k", E.int 1 ) ])
                    ]
                )

        _ =
            Debug.log "records and customs"
                (List.all identity
                    [ roundTrip { w = 1, h = 2 }
                    , roundTrip { name = "n", score = 1.5, tags = [ "x" ] }
                    , roundTrip (Circle 1.5)
                    , roundTrip Square
                    , roundTrip (Box { w = 3, h = 4 })
                    , roundTrip (Node (Node Leaf 1 Leaf) 2 Leaf)
                    , roundTrip [ Red, Green, Blue 3 ]
                    ]
                )

        _ =
            Debug.log "optimised forms"
                (List.all identity
                    [ roundTrip (UserId 7)
                    , roundTrip (Name "n")
                    , roundTrip (Temp 1.5)
                    , roundTrip (Just (UserId 3))
                    , roundTrip { id = UserId 9, temp = Temp 2.5 }
                    , roundTrip [ Just "a", Nothing ]
                    , roundTrip (Just (Just 1))
                    ]
                )

        _ =
            Debug.log "mismatch"
                (if Dynamic.isSupported then
                    case mismatch of
                        Err (Dynamic.TypeMismatch r) ->
                            Dynamic.typeName r.expected == "String" && Dynamic.typeName r.actual == "Int"

                        _ ->
                            False

                 else
                    mismatch == Err Dynamic.NotSupported
                )

        _ =
            Debug.log "witnessed only"
                (if Dynamic.isSupported then
                    case Dynamic.describe (Dynamic.witnessType unbuilt) of
                        TCustom c ->
                            (c.name == "DynamicRoundTripTest.Unbuilt")
                                && (List.map .name c.ctors == [ "Unbuilt1", "Unbuilt2", "Unbuilt3" ])
                                && (List.map (.args >> List.map Dynamic.describe) c.ctors == [ [ TInt ], [ TString, TBool ], [] ])

                        _ ->
                            False

                 else
                    Dynamic.typeName (Dynamic.witnessType unbuilt) == "<unknown>"
                )

        _ =
            Debug.log "specialization"
                (if Dynamic.isSupported then
                    (Dynamic.witnessType intWitness /= Dynamic.witnessType stringWitness)
                        && (Dynamic.describe (Dynamic.witnessType intWitness) == TInt)
                        && (Dynamic.describe (Dynamic.witnessType stringWitness) == TString)
                        && (Dynamic.witnessType witnessA /= Dynamic.witnessType witnessB)
                        && (Dynamic.typeOf (Dynamic.from (A 1)) == Dynamic.witnessType witnessA)
                        && (Dynamic.typeOf (Dynamic.from (B 1)) == Dynamic.witnessType witnessB)
                        && (Dynamic.from (A 1) /= Dynamic.from (B 1))

                 else
                    True
                )

        _ =
            Debug.log "value use"
                (if Dynamic.isSupported then
                    (List.filterMap (Dynamic.to >> Result.toMaybe) (List.map Dynamic.from [ 1, 2, 3 ]) == [ 1, 2, 3 ])
                        && (List.map Dynamic.from [ "a" ] == [ Dynamic.from "a" ])
                        && (intsOf (List.map Dynamic.from [ "x" ]) == [])

                 else
                    List.map (Dynamic.from >> toInt) [ 1 ] == [ Err Dynamic.NotSupported ]
                )
    in
    ()


{-| `Nothing` at a type fixed by the annotation.
-}
nothingInt : Maybe Int
nothingInt =
    Nothing


{-| An `Ok` whose `Err` type is fixed by the annotation.
-}
okInt : Result String Int
okInt =
    Ok 1


{-| Returns the Ints among some Dynamics. Under JavaScript there are none.
-}
intsOf : List Dynamic -> List Int
intsOf ds =
    List.filterMap (Dynamic.to >> Result.toMaybe) ds


{-| Returns the value `d` holds, asked for as an Int.
-}
toInt : Dynamic -> Result Dynamic.Error Int
toInt d =
    Dynamic.to d
