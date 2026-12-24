module DebugLogPartialInTwoFunctionsTest exposing (main)

{-| Two partial applications of `Debug.log`, in two functions of the same type, each log with
their own label.

`viaApply` passes `Debug.log "first"` to `apply`, which calls it on `viaApply`'s argument.
`viaLet` binds `Debug.log "second"` in a `let` and calls it on its argument with `"!"`
appended. Each logs its label and returns the value it was given, so `viaApply "a"` logs
`first: "a"` and returns `"a"`.


## eco

`Compiler.PreMono.TypedDebugValues` turns each partial application into a lambda, and must give each
lambda a source lambda id of its own, since the monomorphizer tells lambdas apart by it. The `let`
in `viaLet` matters: its lambda is translated again at its `String` instance, and must not be
recorded there as the definition of `viaLet` (`rootLamOf`).

The wrong behaviour to guard against is that the two lambdas share an id and the one in `viaApply`
is taken for the global `viaLet`, so that the call in `apply` becomes a direct call of `viaLet`
(`Translate.devirtDirectTarget`). `viaApply "a"` then logs `second: "a!"` and returns `"a!"`.

-}

-- CHECK: first: "a"
-- CHECK: viaApply: "a"
-- CHECK: second: "b!"
-- CHECK: viaLet: "b!"
-- CHECK-NOT: second: "a

import Html exposing (text)


{-| Calls `f` on `s`. The call through a parameter is the one that could be given a wrong target.
-}
apply : (String -> String) -> String -> String
apply f s =
    f s


{-| Logs `s` under `first`, by way of `apply`, and returns it.
-}
viaApply : String -> String
viaApply s =
    apply (Debug.log "first") s


{-| Logs `s` with `"!"` appended under `second`, and returns that.
-}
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
