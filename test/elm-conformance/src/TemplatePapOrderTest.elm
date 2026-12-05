module TemplatePapOrderTest exposing (main)

{-| A partial application passed to a List template evaluates its bound arguments once, when the partial
application is made, before any element is processed (plans/eco-span-06-eta-expand.md D1.4: the template
projects them out of the closure; D7: a kernel's partial application let-binds them). Recorded from Elm on
node.

-}

-- CHECK: bound: 5
-- CHECK: result: [6,7,8]
-- CHECK: kernelBound: "ab"
-- CHECK: kernelResult: [True,False]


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
