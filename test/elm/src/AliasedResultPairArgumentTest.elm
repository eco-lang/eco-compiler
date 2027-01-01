module AliasedResultPairArgumentTest exposing (main)

{-| Functions that take a pair apart and have an alias of a function type, `Reader a`, as the result in their
annotation, though they are written with the argument of the alias too. Each is passed as a value to `run`, whose
parameter has the alias in its type. `run` calls the function for each pair with a counter that starts at 3, and
returns the last result.


## eco

The body of such a function was given the type `Reader a` instead of `a` (`peelFunctionType` in
compiler/src/Compiler/LocalOpt/Typed/Expression.elm). The compiler stopped with one value in two forms, `Maybe String`
and `Int -> Maybe String`, and for the function that calls itself, `( Int, Int ) -> Int -> Int` and
`( Int, Int ) -> Int -> Int -> Int` (MONO\_052, TOPT\_004).

-}

-- CHECK: maybe: Just "c"
-- CHECK: shape: Box 1 2
-- CHECK: tail: 6
-- CHECK: char: 'c'

import Html


type alias Reader a =
    Int -> a


type Shape
    = Dot
    | Line String
    | Box Int Int


run : (( a, a ) -> Reader a) -> List ( a, a ) -> a -> Int -> a
run f items z n =
    case items of
        [] ->
            z

        x :: rest ->
            run f rest (f x n) (n + 1)


pickMaybe : ( Maybe String, Maybe String ) -> Reader (Maybe String)
pickMaybe ( a, b ) k =
    if k > 3 then
        a

    else
        b


pickShape : ( Shape, Shape ) -> Reader Shape
pickShape ( a, b ) k =
    if k > 3 then
        a

    else
        b


count : ( Int, Int ) -> Reader Int
count ( a, b ) k =
    if k <= 0 then
        a

    else
        count ( b, a + 1 ) (k - 1)


pickAt : Int -> ( Char, Char ) -> Reader Char
pickAt i ( a, b ) k =
    if k > i then
        a

    else
        b


main : Html.Html msg
main =
    let
        _ =
            Debug.log "maybe" (run pickMaybe [ ( Just "a", Nothing ), ( Just "c", Nothing ) ] Nothing 3)

        _ =
            Debug.log "shape" (run pickShape [ ( Dot, Line "l" ), ( Box 1 2, Dot ) ] Dot 3)

        _ =
            Debug.log "tail" (run count [ ( 1, 2 ), ( 4, 5 ) ] 0 3)

        _ =
            Debug.log "char" (run (pickAt 3) [ ( 'a', 'b' ), ( 'c', 'd' ) ] 'z' 3)
    in
    Html.text ""
