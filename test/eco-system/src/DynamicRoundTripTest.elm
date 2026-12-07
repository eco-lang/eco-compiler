module DynamicRoundTripTest exposing (main)

{-| eco/system's `Dynamic` (plans/dynamic.md): `to (from x)` gives `x` back at every kind of type,
including types the compiler stores in an optimised form (erased wrappers, a nullable Maybe, a tagged
union); `to` at another type gives `TypeMismatch` naming both types; a witness of a type the program
never constructs still describes its constructors; and witnesses and Dynamics of different types,
including two wrappers that both erase to Int, keep distinct type ids.

Each line prints True on both backends: natively the checks are the real ones, under JavaScript
(`Dynamic.isSupported` False) they check the stubs' answers (`Err NotSupported`).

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
import Dynamic exposing (Dynamic)
import Dynamic.Type exposing (TypeDesc(..), Witness)
import Json.Encode as E
import Set
import System
import Task


type Shape
    = Circle Float
    | Square
    | Box { w : Int, h : Int }


type Tree
    = Leaf
    | Node Tree Int Tree


type UserId
    = UserId Int


type Name
    = Name String


type Temp
    = Temp Float


type A
    = A Int


type B
    = B Int


{-| Never constructed: only witnessed. -}
type Unbuilt
    = Unbuilt1 Int
    | Unbuilt2 String Bool
    | Unbuilt3


type Colour
    = Red
    | Green
    | Blue Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| `to (from x)` is `Ok x` natively, `Err NotSupported` under JavaScript.
-}
roundTrip : a -> Bool
roundTrip x =
    if Dynamic.isSupported then
        Dynamic.to (Dynamic.from x) == Ok x

    else
        Dynamic.to (Dynamic.from x) == (Err Dynamic.NotSupported |> Result.map (\_ -> x))


mismatch : Result Dynamic.Error String
mismatch =
    Dynamic.to (Dynamic.from 1)


unbuilt : Witness Unbuilt
unbuilt =
    Dynamic.Type.witness


anyWitness : Witness a
anyWitness =
    Dynamic.Type.witness


intWitness : Witness Int
intWitness =
    anyWitness


stringWitness : Witness String
stringWitness =
    anyWitness


witnessA : Witness A
witnessA =
    Dynamic.Type.witness


witnessB : Witness B
witnessB =
    Dynamic.Type.witness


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
                            Dynamic.Type.name r.expected == "String" && Dynamic.Type.name r.actual == "Int"

                        _ ->
                            False

                 else
                    mismatch == Err Dynamic.NotSupported
                )

        _ =
            Debug.log "witnessed only"
                (if Dynamic.isSupported then
                    case Dynamic.Type.describe (Dynamic.Type.typeOf unbuilt) of
                        TCustom c ->
                            (c.name == "DynamicRoundTripTest.Unbuilt")
                                && (List.map .name c.ctors == [ "Unbuilt1", "Unbuilt2", "Unbuilt3" ])
                                && (List.map (.args >> List.map Dynamic.Type.describe) c.ctors == [ [ TInt ], [ TString, TBool ], [] ])

                        _ ->
                            False

                 else
                    Dynamic.Type.name (Dynamic.Type.typeOf unbuilt) == "<unknown>"
                )

        _ =
            Debug.log "specialization"
                (if Dynamic.isSupported then
                    (Dynamic.Type.typeOf intWitness /= Dynamic.Type.typeOf stringWitness)
                        && (Dynamic.Type.describe (Dynamic.Type.typeOf intWitness) == TInt)
                        && (Dynamic.Type.describe (Dynamic.Type.typeOf stringWitness) == TString)
                        && (Dynamic.Type.typeOf witnessA /= Dynamic.Type.typeOf witnessB)
                        && (Dynamic.typeOf (Dynamic.from (A 1)) == Dynamic.Type.typeOf witnessA)
                        && (Dynamic.typeOf (Dynamic.from (B 1)) == Dynamic.Type.typeOf witnessB)
                        && (Dynamic.from (A 1) /= Dynamic.from (B 1))

                 else
                    True
                )

        -- `Dynamic.from` used as a function value is specialized like a call (plans/dynamic.md step 4).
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


nothingInt : Maybe Int
nothingInt =
    Nothing


okInt : Result String Int
okInt =
    Ok 1


{-| The Ints among some Dynamics. -}
intsOf : List Dynamic -> List Int
intsOf ds =
    List.filterMap (Dynamic.to >> Result.toMaybe) ds


toInt : Dynamic -> Result Dynamic.Error Int
toInt d =
    Dynamic.to d
