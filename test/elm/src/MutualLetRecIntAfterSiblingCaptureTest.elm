module MutualLetRecIntAfterSiblingCaptureTest exposing (main)

{-| Mutually recursive `let`-bound functions that capture an unboxed Int after a sibling closure
compute the right result.

In `upTo`, `go` captures the Int `lo`, then its sibling `step`, then the Int `hi`. `upTo 2 5` counts
`n` from `0` and stops at `hi`, so it returns `[0,1,2,3,4]`.

`takeBetween` is `Fuzz.listOfLengthBetween` of elm-explorations/test with its random choices
replaced by a list of `Bool`s: `go` captures the Int `lo`, its sibling `addItem`, the Int `hi`, the
closure `end` and the Float `threshold`. It adds items `0, 10, 20, ...` while the length is below
`lo`, stops at `hi`, and in between adds one more while the next choice is `True` and the length is
below `threshold`.


## eco

A closure of such a group is laid out with its captured siblings after its other captures, whatever
order the source uses them in. `Compiler.MonoOpt.LetGroup.orderGroupCaptures` puts the capture list
in that order before `Compiler.MonoOpt.AbiCloning` records the capture types. If the types were
recorded in the order written, an Int captured after a sibling would make them disagree with the
closure's evaluator, and lowering would fail.

-}

-- CHECK: upTo: [0,1,2,3,4]
-- CHECK: takeBetween 2 5 [True,True,True]: [0,10,20,30,40]
-- CHECK: takeBetween 2 5 [True,False]: [0,10,20]
-- CHECK: takeBetween 1 9 [True,True,True,True,True,True]: [0,10,20,30,40,50]


import Html exposing (text)


{-| Returns the Ints from `0` up to, but not including, `hi`, when `lo` is not above `hi`. `lo` then
only decides which branch steps.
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
