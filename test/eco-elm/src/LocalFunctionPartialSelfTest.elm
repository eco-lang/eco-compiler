module LocalFunctionPartialSelfTest exposing (main)

{-| A local function can be passed, partially applied, to itself.

In `stages` the third argument of the outer `pass` is `pass` given three arguments, and that of
the innermost one is `finish k`. So `next` stands for two different functions. If the compiler
records only `finish k` for it, it calls `finish` directly where the value is a partial
application of `pass`, and the result is wrong.

The CHECK line expects `((9 + 1) * 2 + 3) + 41`, which is 64.

-}

-- CHECK: result: 64

import Html exposing (text)


{-| A computation that runs in labelled stages. The function in a `Stage` gives the rest of it.
-}
type Staged
    = Stage String (() -> Staged)
    | Finished Int


{-| Runs the stages one after another and returns the final number.
-}
run : Staged -> Int
run staged =
    case staged of
        Stage _ work ->
            run (work ())

        Finished n ->
            n


{-| Returns a last stage that finishes with `k + n`.
-}
finish : Int -> Int -> Staged
finish k n =
    Stage "finish" (\() -> Finished (k + n))


{-| Builds three stages that add 1, double and add 3 to `s0`, and a last one that adds `k`.
-}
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
