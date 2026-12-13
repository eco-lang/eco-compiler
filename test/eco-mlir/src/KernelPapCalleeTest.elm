module KernelPapCalleeTest exposing (main)

{-| A partial application of a kernel wrapper given to a template is called directly as a `CallbackPap`
(plans/eco-span-06-eta-expand.md D1.4): the callee is the wrapper's forwarding specialization, the bound
arguments projected from the pap closure once and passed first, and the forwarder's kernel call is
saturated inside it.

  - `List.map (String.append prefix)`: the bound argument a variable;
  - `List.filter (String.contains "b")`: the bound argument a literal.

With `inline.etaKernels` (D7, off by default, `Compiler.PreMono.TypedKernelValuesTest` covers it) these
would be lambdas instead.

-}

-- CHECK: appended: ["xa","xb"]
-- CHECK: containing: ["ab","b"]
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.list.map"({{[^)]*}}) <{callee = @String_append_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.filter"({{[^)]*}}) <{callee = @String_contains_$_{{[0-9]+}}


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
