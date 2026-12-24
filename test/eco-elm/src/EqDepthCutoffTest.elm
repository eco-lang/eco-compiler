module EqDepthCutoffTest exposing (main)

{-| `==` compares deeply nested values exactly, however deep the difference
lies, and compares long lists correctly.

`nest n leaf` builds `n` `Wrap` constructors around `Leaf leaf`, so two values
built with different leaves differ only at the bottom. The test compares such
pairs nested 3, 90 and 120 levels deep, and each comparison must be `False`. The
nesting depths are chosen to lie on either side of 100, because elm/core's
JavaScript equality recurses only about 100 levels before deferring the rest of
a comparison, and the answer must not change at that point.

It also compares `List.range 1 5000` with `List.range 1 4999`, which must be
`False`, and with itself rebuilt, which must be `True`.

## eco

Exercises `eqHelp` in elm-kernel/src/core/Utils.cpp. It too stops recursing past a depth of 100: it
sets the pair aside as if equal, and `equal` then compares each such pair from depth 0. Without that
second step `aboveLimit` would be `True`, and `==` could disagree with `compare` on deep values that
are comparable. A compiled `==` (the `eco.value.eq` op) falls back to the same kernel function, so
it is covered too.

A `Wrap` costs one level of depth, since its field is boxed, while the `Int` in a `Leaf` is stored
raw and compared in place. So 90 and 120 lie on either side of the bound. The length of a list does
not add to the depth, and the long lists check that a list far longer than the bound is still
compared to its end.

-}

-- CHECK: shallow: False
-- CHECK: belowLimit: False
-- CHECK: aboveLimit: False
-- CHECK: longList: False
-- CHECK: longListEq: True

import Html exposing (text)


{-| A chain of `Wrap`s that ends in a `Leaf`.
-}
type Nest
    = Leaf Int
    | Wrap Nest


{-| Returns `Leaf leaf` inside `n` `Wrap`s.
-}
nest : Int -> Int -> Nest
nest n leaf =
    if n <= 0 then
        Leaf leaf

    else
        Wrap (nest (n - 1) leaf)


main : Html.Html msg
main =
    let
        _ =
            Debug.log "shallow" (nest 3 1 == nest 3 2)

        _ =
            Debug.log "belowLimit" (nest 90 1 == nest 90 2)

        -- Deeper than 100 levels: the difference must still be found.
        _ =
            Debug.log "aboveLimit" (nest 120 1 == nest 120 2)

        _ =
            Debug.log "longList" (List.range 1 5000 == List.range 1 4999)

        _ =
            Debug.log "longListEq" (List.range 1 5000 == List.range 1 5000)
    in
    text "done"
