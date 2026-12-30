module PercentDecodeFormsTest exposing (main)

{-| `Url.percentDecode` returns a `Maybe String` that the kernel builds. The compiler holds `Just s` as `s` itself, so the
kernel must do so too, and `Just ""` must not be taken for `Nothing`.
-}

-- CHECK: decoded: [Just "a b",Just "",Nothing,Nothing]
-- CHECK: read: ["<a b>","<>","-","-"]
-- CHECK: empty: [False,True,False,False]
-- CHECK: loop: ["<a b>","<>","-","-","-","-","-","-"]

import Html exposing (text)
import Url


show : Maybe String -> String
show m =
    case m of
        Just s ->
            "<" ++ s ++ ">"

        Nothing ->
            "-"


{-| Passes on `Nothing` that is bound with a type variable, `Maybe a`, where a `Maybe String` is read.
-}
loop : Int -> Maybe String -> String
loop n m =
    if n <= 0 then
        show m

    else
        let
            none =
                Nothing
        in
        loop (n - 1) none


decoded : List (Maybe String)
decoded =
    List.map Url.percentDecode [ "a%20b", "", "%", "%ff" ]


main =
    let
        _ =
            Debug.log "decoded" decoded

        _ =
            Debug.log "read" (List.map show decoded)

        _ =
            Debug.log "empty" (List.map (\m -> m == Just "") decoded)

        _ =
            Debug.log "loop" (List.map (loop 0) decoded ++ List.map (loop 2) decoded)
    in
    text "done"
