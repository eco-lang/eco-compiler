module TailCallMaybeRepresentationTest exposing (main)

{-| A `Maybe String` that is passed in a tail call, or put in a record with `{ r | x = .. }`, arrives
unchanged.

Eco can store a `Maybe String` as the bare string, with a special word for `Nothing`. All code that
sees one value must agree on that. Here the value is a `let` with a type of its own, `Maybe a`, and
only its use as an argument or a field ties it to `Maybe String`. If the compiler overlooks that tie,
the two places can use different forms, and `Nothing` arrives as `Just ""`.

Whether a type gets the short form is decided for the whole program, so another use of `Maybe String`
could hide the fault. Do not add any here. `TailCallWrapperRepresentationTest` does the same with a
type of one constructor.

The expected values are recorded from Elm on node.

-}

-- CHECK: loop: ("Just a","Nothing","Nothing")
-- CHECK: loopRecord: ("Just a","Nothing","Nothing")
-- CHECK: update: ("Just a","Nothing")

import Html exposing (text)


show : Maybe String -> String
show m =
    case m of
        Just s ->
            "Just " ++ s

        Nothing ->
            "Nothing"


loop : Int -> Maybe String -> String
loop n m =
    if n <= 0 then
        show m

    else
        let
            r =
                Nothing
        in
        loop (n - 1) r


loopRecord : Int -> { m : Maybe String, k : Int } -> String
loopRecord n p =
    if n <= 0 then
        show p.m

    else
        let
            r =
                { m = Nothing, k = n }
        in
        loopRecord (n - 1) r


type alias Rec =
    { b : Maybe String, n : Int }


update : Rec -> String
update rec =
    if rec.n <= 0 then
        show rec.b

    else
        let
            r =
                Nothing
        in
        update { rec | b = r, n = rec.n - 1 }


main =
    let
        _ =
            Debug.log "loop" ( loop 0 (Just "a"), loop 0 Nothing, loop 2 (Just "a") )

        _ =
            Debug.log "loopRecord" ( loopRecord 0 { m = Just "a", k = 0 }, loopRecord 0 { m = Nothing, k = 0 }, loopRecord 2 { m = Just "a", k = 0 } )

        _ =
            Debug.log "update" ( update { b = Just "a", n = 0 }, update { b = Just "a", n = 2 } )
    in
    text "done"
