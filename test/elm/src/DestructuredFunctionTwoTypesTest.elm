module DestructuredFunctionTwoTypesTest exposing (main)

{-| A function that a `let` takes out of a tuple or record can be used at two types.

In `( get, _ ) = ( .a, 1 )` the type of `get` is general, and only its uses, at `R` and at `S`, say
where the field is. The code differs, so the right side is needed once for each. The compiler once made
it once, for the type of one use or of none, and reading `.a` of the other record gave the wrong field
or a crash.

`fromTuple`, `nested` and `fromRecord` differ in how the function is taken out. In `numbers` the names
are functions and numbers used as `Int` and as `Float`. In `inList` the function is used in two list
literals of different types. In `chain` one destructuring takes its value from another.

The expected values are recorded from Elm on node.

-}

-- CHECK: fromTuple: (1,"x")
-- CHECK: nested: (2,"xx")
-- CHECK: fromRecord: (2,"x")
-- CHECK: numbers: (6,4.5)
-- CHECK: inList: ([3],["s"])
-- CHECK: chain: (2,"xx",[3])

import Html exposing (text)


type alias R =
    { a : Int, b : Int }


type alias S =
    { a : String, c : Float, z : Int }


r : R
r =
    { a = 1, b = 2 }


s : S
s =
    { a = "x", c = 2.5, z = 9 }


fromTuple : R -> S -> ( Int, String )
fromTuple x y =
    let
        ( get, _ ) =
            ( .a, 1 )
    in
    ( get x, get y )


nested : R -> S -> ( Int, String )
nested x y =
    let
        ( ( get, _ ), ( _, p, _ ) ) =
            ( ( .a, 1 ), ( 2, .a, 3 ) )
    in
    ( get x + p x, get y ++ p y )


fromRecord : R -> S -> ( Int, String )
fromRecord x y =
    let
        { get, k } =
            { get = .a, k = 1 }
    in
    ( get x + k, get y )


numbers : Int -> ( Int, Float )
numbers k =
    let
        ( add, n ) =
            ( \x -> x + 1, 2 )
    in
    ( add k + n, add 1.5 + n )


inList : Int -> ( List Int, List String )
inList k =
    let
        same =
            \x -> x
    in
    ( List.map (\g -> g k) [ same ], List.map (\g -> g "s") [ same ] )


chain : R -> S -> ( Int, String, List Int )
chain x y =
    let
        ( pair, wrap ) =
            ( ( .a, .a ), \v -> [ v ] )

        ( first, second ) =
            pair
    in
    ( first x + second x, first y ++ second y, wrap 3 )


main =
    let
        _ =
            Debug.log "fromTuple" (fromTuple r s)

        _ =
            Debug.log "nested" (nested r s)

        _ =
            Debug.log "fromRecord" (fromRecord r s)

        _ =
            Debug.log "numbers" (numbers 3)

        _ =
            Debug.log "inList" (inList 3)

        _ =
            Debug.log "chain" (chain r s)
    in
    text "done"
