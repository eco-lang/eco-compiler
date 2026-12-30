module TemplatePapOrderTest exposing (main)

{-| A partial application passed to `List.map` evaluates its bound argument once, when the partial
application is made, before any element is processed. eco compiles `List.map` to a loop that calls
the function directly, and evaluating the bound argument inside that loop would break the rule.

The bound arguments here log when they are evaluated: one is given to an Elm function and one to
`String.startsWith`, a kernel function. The expected lines are what Elm gives on node. They check
the two results and that each argument is logged, but not how often or in which order.

-}

-- CHECK: bound: 5
-- CHECK: result: [6,7,8]
-- CHECK: kernelBound: "ab"
-- CHECK: kernelResult: [True,False]


{-| Returns the sum. It is partially applied to a bound argument that logs.
-}
add : Int -> Int -> Int
add a b =
    a + b


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "result" (List.map (add (Debug.log "bound" 5)) [ 1, 2, 3 ])

                    _ =
                        Debug.log "kernelResult" (List.map (String.startsWith (Debug.log "kernelBound" "ab")) [ "abc", "b" ])
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
