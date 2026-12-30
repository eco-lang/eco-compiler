module EraseWrapperPolyTest exposing (main)

{-| Wrappers with type parameters give the right values at each type they are used at here, whether
or not the compiler holds them as their bare field. An erasure chosen for one type and applied at
another would read a value in the wrong form.

`Box a` is used at `Int`, `String` and a record, and in `countBoxes`, which is called with an empty
list so that nothing fixes its type variable. `Quantity number units` is used at `Float` and at
`Int`, with a different unit type for each; `units` is a phantom parameter, one that no field has.

-}

-- CHECK: ints: [1,2]
-- CHECK: strs: ["a"]
-- CHECK: recs: [3]
-- CHECK: empty: 0
-- CHECK: dist: 3.5
-- CHECK: count: 7
-- CHECK: q: Quantity 1.5
-- CHECK: unboxList: [Quantity 1.5,Quantity 2]

import Html exposing (text)


{-| A wrapper of a value of any type.
-}
type Box a
    = Box a


{-| Returns the value in a `Box`.
-}
unbox : Box a -> a
unbox (Box a) =
    a


{-| Returns the number of boxes. Called with `[]`, its `a` stays open.
-}
countBoxes : List (Box a) -> Int
countBoxes boxes =
    List.length boxes


{-| A number labelled with a unit type that no field mentions.
-}
type Quantity number units
    = Quantity number


{-| The unit of the `Float` quantities.
-}
type Meters
    = Meters


{-| The unit of the `Int` quantities.
-}
type Items
    = Items


{-| Returns the sum of two quantities of one unit.
-}
add : Quantity number units -> Quantity number units -> Quantity number units
add (Quantity a) (Quantity b) =
    Quantity (a + b)


{-| Returns a length. It is the constructor itself, used as a function value.
-}
meters : Float -> Quantity Float Meters
meters =
    Quantity


{-| Returns a count. It is the constructor itself, used as a function value.
-}
items : Int -> Quantity Int Items
items =
    Quantity


main =
    let
        _ =
            Debug.log "ints" (List.map unbox [ Box 1, Box 2 ])

        _ =
            Debug.log "strs" (List.map unbox [ Box "a" ])

        _ =
            Debug.log "recs" (List.map (unbox >> .n) [ Box { n = 3 } ])

        _ =
            Debug.log "empty" (countBoxes [])

        (Quantity d) =
            add (meters 1.5) (meters 2)

        _ =
            Debug.log "dist" d

        (Quantity c) =
            add (items 3) (items 4)

        _ =
            Debug.log "count" c

        _ =
            Debug.log "q" (meters 1.5)

        _ =
            Debug.log "unboxList" [ meters 1.5, meters 2 ]
    in
    text "done"
