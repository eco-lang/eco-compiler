module CallbackPapTest exposing (main)

{-| Partial applications and Char captures given to templates are called directly
(plans/eco-span-06-eta-expand.md D1.4-D1.5): the template projects the bound arguments out of the pap
closure once and passes them before each element, as it does a `$cap` lambda's captures.

  - `List.map (add3 1)`, `List.foldl (scaled 10)`: paps of user globals, spec-body templates;
  - `List.filter (String.startsWith "1")`, `Array.map (modBy 3)`: paps of kernel wrappers, named as
    `CallbackPap`s of the wrapper's forwarding specialization (with `inline.etaKernels`, off by default, D7
    would make them lambdas instead);
  - `String.filter ((/=) sep)`: a pap holding a `Char` (D1.5);
  - `List.map (\c -> c == sep)`: a lambda capturing a `Char`;
  - `List.map (tag "x")` over 50,000 Ints: a pap holding a String, called while its results allocate, so
    minor collections move the bound argument between calls.

The results are checked too.

-}

-- CHECK: add3: [5,6,7]
-- CHECK: startsWith: ["1","10"]
-- CHECK: modBy: [1,2,0,1]
-- CHECK: scaled: 60
-- CHECK: filterChar: "abc"
-- CHECK: eqChar: [False,True,False]
-- CHECK: tagged: (50000,"x50000")
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.list.map"({{[^)]*}}) <{callee = @CallbackPapTest_add3_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @CallbackPapTest_scaled_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.filter"({{[^)]*}}) <{callee = @String_startsWith_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.array.map"({{[^)]*}}) <{callee = @Basics_modBy_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.string.filter"({{[^)]*}}) <{callee = @Basics_neq_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.map"({{[^)]*}}) <{callee = @CallbackPapTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}$cap
-- CHECK-MLIR: "eco.list.map"({{[^)]*}}) <{callee = @CallbackPapTest_tag_$_{{[0-9]+}}


import Array


add3 : Int -> Int -> Int
add3 a b =
    a + b + 3


scaled : Int -> Int -> Int -> Int
scaled k x acc =
    acc + k * x


tag : String -> Int -> String
tag s n =
    s ++ String.fromInt n


filterOut : Char -> String -> String
filterOut sep s =
    String.filter ((/=) sep) s


markSep : Char -> List Char -> List Bool
markSep sep cs =
    List.map (\c -> c == sep) cs


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "add3" (List.map (add3 1) [ 1, 2, 3 ])

                    _ =
                        Debug.log "startsWith" (List.filter (String.startsWith "1") [ "1", "2", "10" ])

                    _ =
                        Debug.log "modBy" (Array.toList (Array.map (modBy 3) (Array.fromList [ 1, 2, 3, 4 ])))

                    _ =
                        Debug.log "scaled" (List.foldl (scaled 10) 0 [ 1, 2, 3 ])

                    _ =
                        Debug.log "filterChar" (filterOut ',' "a,b,c")

                    _ =
                        Debug.log "eqChar" (markSep 'b' [ 'a', 'b', 'c' ])

                    tagged =
                        List.map (tag "x") (List.range 1 50000)

                    _ =
                        Debug.log "tagged" ( List.length tagged, Maybe.withDefault "" (List.head (List.reverse tagged)) )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
