module ListBuilderAroundFailedDecodeTest exposing (main)

{-| A function that builds a list by calling itself keeps the elements so far on a stack
(plans/spooky-relation-cures.md step 16). Here each element is the result of a decode, and a
decoder that reads past the end leaves by an exception. Its decoder has built lists of its own by
then, with the same function form. The elements of the outer list must stay as they are.
-}

-- CHECK: each: [Just [1,4,3,2,1],Nothing,Nothing,Just [2,12,10,8,6,4,2],Nothing]
-- CHECK: each as a value: [Nothing,Just [1,4,3,2,1],Nothing]
-- CHECK: both: [(3,Just [3,2,1],Nothing),(2,Just [3,2],Just [3,2,1]),(4,Nothing,Nothing)]
-- CHECK: many failures: 2000

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html


bytes : Int -> Bytes
bytes n =
    E.encode (E.sequence (List.map E.unsignedInt8 (countdown n)))


countdown : Int -> List Int
countdown n =
    if n <= 0 then
        []

    else
        n :: countdown (n - 1)


{-| Reads a number, builds a list of that length, and then reads one more number, which fails if
there is none.
-}
decoder : D.Decoder (List Int)
decoder =
    D.unsignedInt8
        |> D.andThen
            (\n ->
                let
                    first =
                        countdown (n + List.length (countdown n))
                in
                D.unsignedInt8 |> D.map (\m -> m :: List.map (\x -> x * m) first)
            )


each : List Int -> List (Maybe (List Int))
each ns =
    case ns of
        [] ->
            []

        n :: rest ->
            D.decode decoder (bytes n) :: each rest


{-| Reads as many numbers as it is told, into a list.
-}
many : Int -> D.Decoder (List Int)
many n =
    if n <= 0 then
        D.succeed []

    else
        D.map2 (::) D.unsignedInt8 (many (n - 1))


both : List Int -> List ( Int, Maybe (List Int), Maybe (List Int) )
both ns =
    case ns of
        [] ->
            []

        n :: rest ->
            ( n, D.decode (many n) (bytes 3), D.decode (many (n + 1)) (bytes 3) ) :: both rest


apply : (a -> b) -> a -> b
apply f x =
    f x


main : Html.Html msg
main =
    let
        _ =
            Debug.log "each" (each [ 2, 1, 0, 3, 1 ])

        _ =
            Debug.log "each as a value" (apply each [ 1, 2, 1 ])

        _ =
            Debug.log "both" (both [ 3, 2, 4 ])

        _ =
            Debug.log "many failures" (List.length (List.filter ((==) Nothing) (each (countdown 2000 |> List.map (modBy 2)))))
    in
    Html.text "ok"
