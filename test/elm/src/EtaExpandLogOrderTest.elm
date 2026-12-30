module EtaExpandLogOrderTest exposing (main)

{-| Giving a definition the parameters its type has but its text lacks (eta-expansion,
`Compiler.PreMono.EtaExpand`) can move work from the making of a function value to each call of it.
These programs check that this does not move or repeat what `Debug.log` shows: the `CHECK-NEXT`
lines fix the order of the whole output, which is meant to be the same with the `etaExpand` setting
on and off.

`counted` logs while it computes its function value, so the pass must leave it alone. It has to be
evaluated once, as Elm evaluates it: `init` is logged once although `counted` is called three times.
The compiler makes a function-typed definition a closure, but first moves a body that computes
its value into a separate value that is evaluated once and that the closure calls
(`Compiler.MonoOpt.GlobalOptimize`).

`chained` is a definition the pass does expand.

-}
import Html exposing (text)



-- CHECK: init: 0
-- CHECK-NEXT: a: 1
-- CHECK-NEXT: b: 2
-- CHECK-NEXT: c: 3
-- CHECK-NEXT: chained: [11,12,13]


{-| A state action: a function from a state to the new state and a result. The alias hides an arrow,
so a definition of type `St a` can be written without a parameter.
-}
type alias St a =
    Int -> ( Int, a )


{-| Returns the action that runs `ma` and then the action `f` gives for its result.
-}
andThen : (a -> St b) -> St a -> St b
andThen f ma s0 =
    let
        ( s1, a ) =
            ma s0
    in
    f a s1


{-| Returns the action that gives `x` and leaves the state as it is.
-}
pure : a -> St a
pure x s =
    ( s, x )


{-| Gives the state as its result and adds 1 to it.
-}
tick : St Int
tick s =
    ( s + 1, s )


{-| The action `tick`, computed by a body that logs. The pass expands only a body that is cheap to
repeat, and the call of `Debug.log` in this `let` is not cheap.
-}
counted : St Int
counted =
    let
        _ =
            Debug.log "init" 0
    in
    tick


{-| The action that gives the state plus 10. It gives `andThen` two of its three arguments, and its
callback has one parameter where the type has two arrows. The only work before the missing
parameter is building that partial application, so the pass expands it.
-}
chained : St Int
chained =
    tick |> andThen (\a -> pure (a + 10))


{-| Returns the result of `chained` from the state `n`, which is `n + 10`.
-}
runChained : Int -> Int
runChained n =
    Tuple.second (chained n)


main =
    let
        _ =
            Debug.log "a" (Tuple.second (counted 1))

        _ =
            Debug.log "b" (Tuple.second (counted 2))

        _ =
            Debug.log "c" (Tuple.second (counted 3))

        _ =
            Debug.log "chained" (List.map runChained [ 1, 2, 3 ])
    in
    text "done"
