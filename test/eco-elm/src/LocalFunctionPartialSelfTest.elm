module LocalFunctionPartialSelfTest exposing (main)

{-| A local function passed, partially applied, to itself.

The third argument of the outer `pass` is `pass` given three arguments, and that of the innermost
one is `finish k`. A use of a let-bound function wrote its own member only on the arrows of its
parameters and nothing for the partial application, so `next` read as the one function `finish k`
and the program printed 1099511629906, a pointer added to a number (LSS\_045).

-}

-- CHECK: result: 64

import Html exposing (text)


type Staged
    = Stage String (() -> Staged)
    | Finished Int


run : Staged -> Int
run staged =
    case staged of
        Stage _ work ->
            run (work ())

        Finished n ->
            n


finish : Int -> Int -> Staged
finish k n =
    Stage "finish" (\() -> Finished (k + n))


stages : Int -> Int -> Staged
stages k s0 =
    let
        pass : String -> (Int -> Int) -> (Int -> Staged) -> Int -> Staged
        pass label f next s =
            Stage label (\() -> next (f s))
    in
    pass "a" (\n -> n + 1) (pass "b" (\n -> n * 2) (pass "c" (\n -> n + 3) (finish k))) s0


main =
    let
        _ =
            Debug.log "result" (run (stages 41 9))
    in
    text "done"
