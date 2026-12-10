module MutualLetRecIntAfterSiblingCaptureTest exposing (main)

{-| Mutually recursive `let`-bound functions that capture an unboxed Int after a sibling closure
compute the right result.

In `upTo`, `go` captures the Int `lo`, then its sibling `step`, then the Int `hi`. `upTo 2 5` counts `n` from `0` and stops at `hi`, so it returns `[0,1,2,3,4]`.

`takeBetween` is elm-explorations/test's `Fuzz.listOfLengthBetween` (PR #38) with its random
choices replaced by a list of `Bool`s: `go` captures the Int `lo`, its sibling `addItem`, the Int
`hi`, the closure `end` and the Float `threshold`. It adds items `0, 10, 20, ...` while the length
is below `lo`, stops at `hi`, and in between adds one more while the next choice is `True` and the
length is below `threshold`.


## eco

`generateLetGroup` puts a group member's sibling captures after the others in its `$cap`
evaluator, but `AbiCloning` recorded the capture types in the order written. An unboxed `i64`
capture after a sibling then made `eco.papExtend`'s `_capture_abi` disagree with the evaluator, and
lowering failed with `CGEN_CLOSURE_005`.

-}

-- CHECK: upTo: [0,1,2,3,4]
-- CHECK: takeBetween 2 5 [True,True,True]: [0,10,20,30,40]
-- CHECK: takeBetween 2 5 [True,False]: [0,10,20]
-- CHECK: takeBetween 1 9 [True,True,True,True,True,True]: [0,10,20,30,40,50]


import Html exposing (text)


{-| Returns the Ints from `0` up to, but not including, `hi`; `lo` only decides which branch steps.
-}
upTo : Int -> Int -> List Int
upTo lo hi =
    let
        step n acc =
            go (n + 1) (n :: acc)

        go n acc =
            if n < lo then
                step n acc

            else if n >= hi then
                List.reverse acc

            else
                step n acc
    in
    go 0 []


{-| Returns `0, 10, 20, ...` of a length between `lo` and `hi`, as decided by `choices`.
-}
takeBetween : Int -> Int -> List Bool -> List Int
takeBetween lo hi choices =
    let
        threshold : Float
        threshold =
            toFloat lo + toFloat hi / 2

        addItem : Int -> List Bool -> List Int -> List Int
        addItem length cs acc =
            go (length + 1) cs ((length * 10) :: acc)

        end : List Int -> List Int
        end acc =
            List.reverse acc

        go : Int -> List Bool -> List Int -> List Int
        go length cs acc =
            if length < lo then
                addItem length cs acc

            else if length == hi then
                end acc

            else
                case cs of
                    more :: rest ->
                        if more && toFloat length < threshold then
                            addItem length rest acc

                        else
                            end acc

                    [] ->
                        end acc
    in
    go 0 choices []


main =
    let
        _ =
            Debug.log "upTo" (upTo 2 5)

        _ =
            Debug.log "takeBetween 2 5 [True,True,True]" (takeBetween 2 5 [ True, True, True ])

        _ =
            Debug.log "takeBetween 2 5 [True,False]" (takeBetween 2 5 [ True, False ])

        _ =
            Debug.log "takeBetween 1 9 [True,True,True,True,True,True]" (takeBetween 1 9 [ True, True, True, True, True, True ])
    in
    text "done"
