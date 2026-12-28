module SubmatchFormsTest exposing (main)

{-| The submatches of `Regex.find` and `Regex.replace` are `Maybe String`s that the kernel builds. The compiler holds `Just s`
as `s` itself, so the kernel must do so too. A group that matched an empty string is left out, since Elm gives `Nothing` for
it and eco `Just ""` (test/elm-bugs/src/RegexIssue5EmptyCaptureGroupTest.elm).
-}

-- CHECK: subs: [[Just "a",Nothing],[Nothing,Just "b"],[Just "a",Just "b"]]
-- CHECK: read: [["<a>","-"],["-","<b>"],["<a>","<b>"]]
-- CHECK: equal: [True,False,False]
-- CHECK: filtered: ["a","b","a","b"]
-- CHECK: replaced: "[a|-][-|b][a|b]"
-- CHECK: loop: ["<a>","-","-"]

import Html exposing (text)
import Regex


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


regex : String -> Regex.Regex
regex s =
    Regex.fromString s |> Maybe.withDefault Regex.never


subs : List (List (Maybe String))
subs =
    List.map .submatches (Regex.find (regex "_(a)?(b)?") "_a_b_ab")


main =
    let
        _ =
            Debug.log "subs" subs

        _ =
            Debug.log "read" (List.map (List.map show) subs)

        _ =
            Debug.log "equal" (List.map (\x -> x == [ Just "a", Nothing ]) subs)

        _ =
            Debug.log "filtered" (List.concatMap (List.filterMap identity) subs)

        _ =
            Debug.log "replaced"
                (Regex.replace (regex "_(a)?(b)?")
                    (\m -> "[" ++ String.join "|" (List.map (Maybe.withDefault "-") m.submatches) ++ "]")
                    "_a_b_ab"
                )

        _ =
            Debug.log "loop"
                (List.concatMap (\m -> List.map (loop 0) m.submatches) (Regex.find (regex "_(a)(b)?") "_a")
                    ++ List.map (loop 2) (List.take 1 (List.concat subs))
                )
    in
    text "done"
