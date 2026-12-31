module LocalFunctionMappedInsideAnotherAndMappedTest exposing (main)

{-| `h` maps the local function `g` over a list and does not use the result, and `h` is itself mapped and called at another type.
The call returns 6.

## eco

As `LocalFunctionMappedInsideAnotherTest`: the function given to the `List.map` in the second copy of `h` was taken for that copy
of `h`, and the optimized program stopped with a segmentation fault (LSS\_038).

-}

-- CHECK: r: 6

import Html


cnt : List b -> Int
cnt l =
    List.length l


keep : (() -> Maybe b) -> Int
keep k =
    case k () of
        Just _ ->
            1

        Nothing ->
            0


t : List a -> Int
t ls =
    let
        f _ =
            Nothing

        g x =
            x
    in
    cnt (g ls)
        + (let
            h y =
                let
                    unused =
                        List.map g ls
                in
                y
           in
           cnt (h ls) + cnt (List.map h ls) + keep f
          )


main : Html.Html msg
main =
    let
        _ =
            Debug.log "r" (t [ 1, 2 ])
    in
    Html.text ""
