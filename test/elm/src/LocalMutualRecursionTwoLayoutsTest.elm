module LocalMutualRecursionTwoLayoutsTest exposing (main)

{-| Local functions that call each other, without type annotations, used at two types that are
stored differently.

The compiler makes a copy of the group for each type. It once copied each function by itself, and
the copy of one function for the second type called the copy of the other for the first: a wrong
value with no error, or a crash.

`countUp` and `bump` take any record with a field `z`. They are used on a record of two fields and
on a record of one, in both orders, in `main` and inside a function. `walk` and `rebuild` take any
pair, and `one`, `two` and `three_` form a group of three. `evens` and `odds` take any element; they
alone have annotations. `sameShape` uses its group at one type only.

`LocalMutualRecursionTypesTest` has groups with annotations whose members call each other at another
type. `test/eco-elm/src/LocalMutualRecursionWrongFunctionTest.elm` is a fault that is still open, with
a function passed on in place of a value.

The expected values are recorded from Elm on node.

-}

-- CHECK: sameShape: (80,8)
-- CHECK: wide first: (80,8)
-- CHECK: narrow first: (8,80)
-- CHECK: in a function: (80,8)
-- CHECK: three: (13,"abcabcabcabc")
-- CHECK: lists: ([7,7,7],["s","s","s"],[1.5,1.5,1.5])
-- CHECK: pairs: ((1,"x"),(1.5,'c'))

import Html exposing (text)


{-| The group at one record type: both uses have the fields `a` and `z`.
-}
sameShape : Int -> ( Int, Int )
sameShape n =
    let
        countUp k r =
            if k <= 0 then
                r.z

            else
                bump (k - 1) r

        bump k r =
            countUp k { r | z = r.z + 1 }
    in
    ( countUp n { a = 10, z = 77 }, countUp n { a = 1, z = 5 } )


{-| The group at two record types, inside a function with an argument.
-}
twoShapes : Int -> ( Int, Int )
twoShapes n =
    let
        countUp k r =
            if k <= 0 then
                r.z

            else
                bump (k - 1) r

        bump k r =
            countUp k { r | z = r.z + 1 }
    in
    ( countUp n { a = 10, z = 77 }, countUp n { z = 5 } )


{-| A group of three: at `Int` it adds, at `String` it appends.
-}
three : Int -> ( Int, String )
three n =
    let
        one k step acc =
            if k <= 0 then
                acc

            else
                two (k - 1) step acc

        two k step acc =
            three_ k step (step acc)

        three_ k step acc =
            one k step acc
    in
    ( one n (\x -> x + 3) 1, one n (\s -> s ++ "abc") "" )


{-| Lists of an element, built by two functions in turn, at `Int`, `String` and `Float`. The two
have type annotations: without them Elm 0.19.1 gives this group one type only.
-}
lists : Int -> ( List Int, List String, List Float )
lists n =
    let
        evens : Int -> a -> List a
        evens k x =
            if k <= 0 then
                []

            else
                x :: odds (k - 1) x

        odds : Int -> a -> List a
        odds k x =
            if k <= 0 then
                []

            else
                x :: evens (k - 1) x
    in
    ( evens n 7, evens n "s", evens n 1.5 )


main =
    let
        countUp k r =
            if k <= 0 then
                r.z

            else
                bump (k - 1) r

        bump k r =
            countUp k { r | z = r.z + 1 }

        countUp2 k r =
            if k <= 0 then
                r.z

            else
                bump2 (k - 1) r

        bump2 k r =
            countUp2 k { r | z = r.z + 1 }

        walk k p =
            if k <= 0 then
                p

            else
                rebuild (k - 1) p

        rebuild k p =
            walk k ( Tuple.first p, Tuple.second p )

        _ =
            Debug.log "sameShape" (sameShape 3)

        _ =
            Debug.log "wide first" ( countUp 3 { a = 10, z = 77 }, countUp 3 { z = 5 } )

        _ =
            Debug.log "narrow first" ( countUp2 3 { z = 5 }, countUp2 3 { a = 10, z = 77 } )

        _ =
            Debug.log "in a function" (twoShapes 3)

        _ =
            Debug.log "three" (three 4)

        _ =
            Debug.log "lists" (lists 3)

        _ =
            Debug.log "pairs" ( walk 3 ( 1, "x" ), walk 3 ( 1.5, 'c' ) )
    in
    text "done"
