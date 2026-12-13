module P5Handlers exposing (main)

{-| RA pattern P5: 1000 records `{ handler : Int -> Int, v : Int }` built once, every handler applied
each round; eight handler lambdas (POLL 8). Calls: ITER x 1000.
-}

import Html exposing (text)


type alias Item =
    { handler : Int -> Int, v : Int }


mk : Int -> Item
mk i =
    { v = i
    , handler =
        case modBy 8 i of
            0 ->
                \x -> x + i

            1 ->
                \x -> x - i

            2 ->
                \x -> x * 2

            3 ->
                \x -> x * 3

            4 ->
                \x -> x + 7

            5 ->
                \x -> x - 7

            6 ->
                \x -> x * 5

            _ ->
                \x -> x + i * 2
    }


run : List Item -> Int -> Int
run items acc =
    case items of
        [] ->
            acc

        it :: rest ->
            run rest (modBy 1000000007 (acc + it.handler it.v))


loop : List Item -> Int -> Int -> Int
loop items r acc =
    if r >= ITER then
        acc

    else
        loop items (r + 1) (run items acc)


main =
    let
        _ =
            Debug.log "result" (loop (List.map mk (List.range 1 1000)) 0 0)
    in
    text "done"
