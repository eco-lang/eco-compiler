module DebugLogPartialInTwoFunctionsTest exposing (main)

{-| Two partial applications of `Debug.log`, in two functions of the same type, each log with
their own label.

`viaApply` passes `Debug.log "first"` to `apply`, which calls it on `viaApply`'s argument.
`viaLet` binds `Debug.log "second"` in a `let` and calls it on its argument with `"!"`
appended. Each logs its label and returns the value it was given, so `viaApply "a"` logs
`first: "a"` and returns `"a"`.


## eco

`TypedDebugValues.mint` dropped the id state it advanced, so every lambda the pass built got
the same `SrcLambdaId` (PR #49). The `let`-bound lambda in `viaLet` is translated again at its
`String` instance, and that translation records it as `viaLet`'s own lambda (`rootLamOf`, keyed
by the source lambda id). Under the shared id the lambda in `viaApply` became the global
`viaLet` too: its lambda-set member was `viaLet`'s, and `Translate.devirtDirectTarget` rewrote
`apply`'s call through its argument as a direct call of `viaLet`. `viaApply "a"` then logged
`second: "a!"` and returned `"a!"`.

-}

-- CHECK: first: "a"
-- CHECK: viaApply: "a"
-- CHECK: second: "b!"
-- CHECK: viaLet: "b!"
-- CHECK-NOT: second: "a

import Html exposing (text)


apply : (String -> String) -> String -> String
apply f s =
    f s


viaApply : String -> String
viaApply s =
    apply (Debug.log "first") s


viaLet : String -> String
viaLet s =
    let
        f =
            Debug.log "second"
    in
    f (s ++ "!")


main =
    let
        _ =
            Debug.log "viaApply" (viaApply "a")

        _ =
            Debug.log "viaLet" (viaLet "b")
    in
    text ""
