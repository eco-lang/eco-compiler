module KernelPapCalleeTest exposing (main)

{-| `String.append` and `String.contains`, each given one argument, work as callbacks of `List.map`
and `List.filter`.

The argument already supplied is a variable in `List.map (String.append prefix)` and a literal in
`List.filter (String.contains "b")`.


## eco

Both are core functions that wrap a kernel function. The compiler can call such a partial
application directly for each element, passing the supplied argument first. The output would be the
same without this, so the CHECK-MLIR lines assert that the list ops name `String.append` and
`String.contains` as their `callee`.

The compiler setting `inline.etaKernels`, off by default, turns these partial applications into
lambdas instead. `compiler/tests/Compiler/PreMono/TypedKernelValuesTest.elm` covers it.

-}

-- CHECK: appended: ["xa","xb"]
-- CHECK: containing: ["ab","b"]
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.list.map"({{[^)]*}}) <{callee = @String_append_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.filter"({{[^)]*}}) <{callee = @String_contains_$_{{[0-9]+}}


{-| Puts `prefix` before each word, with a partial application that holds it.
-}
prefixAll : String -> List String -> List String
prefixAll prefix words =
    List.map (String.append prefix) words


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "appended" (prefixAll "x" [ "a", "b" ])

                    _ =
                        Debug.log "containing" (List.filter (String.contains "b") [ "ab", "c", "b" ])
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
