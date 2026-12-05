module ListWalkShapesTest exposing (main)

{-| Hand-written two-list walks (`x :: xs` / `y :: ys` in one tail-recursive loop, as a dot product) over every
pair of list shapes, which plans/native-vs-js-gaps.md N2 compiles to fused cursor reads: cons cells, a chunk
(`List.take` and `List.reverse` build chunks), a `List.drop` view with a non-zero offset, chains crossing 509,
510, 511 and 1021 elements (`List.concat`), cells followed by a chunk, and a short last chunk; Int, Float, Char
and String elements; and `dropWhile`, whose loop returns the rest of the list (an escape slot). Each walk's
result is checked by a closed form. Recorded from Elm on node.

-}

-- CHECK: dots: [338350,338350,338350,338350,338350,338350]
-- CHECK: lengths: [509,510,511,1021,1030]
-- CHECK: crossing: [44087035,44347135,44608256,355298811,364772955]
-- CHECK: floats: 170
-- CHECK: chars: 1616
-- CHECK: strings: 15
-- CHECK: dropWhile: (105,[6,7,8])


dot : List Int -> List Int -> Int -> Int
dot xs ys acc =
    case xs of
        x :: xr ->
            case ys of
                y :: yr ->
                    dot xr yr (acc + x * y)

                [] ->
                    acc

        [] ->
            acc


dotF : List Float -> List Float -> Float -> Float
dotF xs ys acc =
    case xs of
        x :: xr ->
            case ys of
                y :: yr ->
                    dotF xr yr (acc + x * y)

                [] ->
                    acc

        [] ->
            acc


codes : List Char -> Int -> Int
codes cs acc =
    case cs of
        c :: rest ->
            codes rest (acc + Char.toCode c)

        [] ->
            acc


lens : List String -> Int -> Int
lens ss acc =
    case ss of
        s :: rest ->
            lens rest (acc + String.length s)

        [] ->
            acc


dropWhile : (a -> Bool) -> List a -> List a
dropWhile p xs =
    case xs of
        x :: rest ->
            if p x then
                dropWhile p rest

            else
                xs

        [] ->
            xs


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    cells =
                        List.range 1 100

                    chunk =
                        List.take 100 (List.range 1 200)

                    reversed =
                        List.reverse (List.reverse cells)

                    dropped =
                        List.drop 5 (List.range -4 100)

                    mixed =
                        List.range 1 10 ++ List.reverse (List.reverse (List.range 11 100))

                    shapes =
                        [ cells, chunk, reversed, dropped, mixed, List.concat [ List.range 1 50, List.reverse (List.reverse (List.range 51 100)) ] ]

                    _ =
                        Debug.log "dots" (List.map (\s -> dot s cells 0) shapes)

                    chains n =
                        List.concat [ List.range 1 (n - 7), List.reverse (List.reverse (List.range (n - 6) n)) ]

                    sizes =
                        [ 509, 510, 511, 1021, 1030 ]

                    _ =
                        Debug.log "lengths" (List.map (\n -> List.length (chains n)) sizes)

                    _ =
                        Debug.log "crossing" (List.map (\n -> dot (chains n) (List.reverse (List.reverse (List.range 1 n))) 0) sizes)

                    _ =
                        Debug.log "floats" (dotF (List.take 3 [ 1.5, 2.5, 3.5, 9 ]) (List.reverse [ 30, 20, 10 ]) 0)

                    _ =
                        Debug.log "chars" (codes (List.reverse (List.reverse (String.toList "helloworldhello"))) 0 + codes [ 'a', 'b' ] 0 - 195)

                    _ =
                        Debug.log "strings" (lens (List.take 5 [ "a", "bb", "ccc", "dddd", "eeeee", "f" ]) 0)

                    _ =
                        Debug.log "dropWhile" ( List.sum (dropWhile (\x -> x < 6) (List.take 15 (List.range 1 20))) - 0, List.take 3 (dropWhile (\x -> x < 6) (List.reverse (List.reverse (List.range 1 8)))) )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
