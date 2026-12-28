module RecordUpdateLetNothingTest exposing (main)

{-| A `Nothing` named by a `let` and put in a record with `{ r | m = v }` stays `Nothing`.

By its definition `v` is a `Maybe a`. Only the field it is put in makes it a `Maybe String`. Eco can
store a `Maybe String` as the bare string, with a special word for `Nothing`, so each use of `v` has to
carry the type it has there. `TailCallMaybeRepresentationTest` tests the same in a loop.

Where the compiler saw the use of `v` as a `Maybe a`, it left the short form out for the whole program
and built a `Just` in memory. The output was right, so the `CHECK-MLIR-NOT` line checks that no `Just`
is built.

Whether a type gets the short form is decided for the whole program, so another use of `Maybe String`
could hide the fault. Do not add any here.

The expected values are recorded from Elm on node.

-}

-- CHECK: update: "Nothing"
-- CHECK-MLIR-NOT: constructor = "Just"

import Html exposing (text)


show : Maybe String -> String
show m =
    case m of
        Just s ->
            "Just " ++ s

        Nothing ->
            "Nothing"


update : { n : Int, m : Maybe String } -> String
update r =
    let
        v =
            Nothing
    in
    show { r | m = v }.m


main =
    let
        _ =
            Debug.log "update" (update { n = 1, m = Just "q" })
    in
    text "done"
