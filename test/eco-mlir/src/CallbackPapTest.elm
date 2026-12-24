module CallbackPapTest exposing (main)

{-| Partial applications, and lambdas that capture a `Char`, give the right results when passed as
callbacks to `List`, `Array` and `String` functions.


## eco

A _template_ is an op such as `eco.list.map`, whose `callee` attribute names the function it calls
for each element. For a partial application the callee is the function applied, and the arguments
already supplied are read out of the closure and passed first. The CHECK-MLIR lines assert the
callee for each of these:

  - `List.map (add3 1)` and `List.foldl (scaled 10)`: functions of this module.
  - `List.filter (String.startsWith "1")` and `Array.map (modBy 3)`: core functions that wrap a
    kernel function.
  - `String.filter ((/=) sep)`: a partial application that holds a `Char`.
  - `List.map (\c -> c == sep)`: a lambda that captures a `Char`. Its callee is the `$cap` form,
    which takes the captures as parameters.
  - `List.map (tag "x")` over 50,000 Ints: a partial application that holds a String. Each call
    allocates its result, so the held String must stay valid if a collection runs during the map.
    The list is long so that collections are likely during it.

The compiler setting `inline.etaKernels`, off by default, is meant to turn the partial applications
of `String.startsWith` and `modBy` into lambdas instead.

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


{-| Adds its arguments and 3. `add3 1` is the callback.
-}
add3 : Int -> Int -> Int
add3 a b =
    a + b + 3


{-| Adds `k * x` to `acc`. `scaled 10` is the step function of a fold.
-}
scaled : Int -> Int -> Int -> Int
scaled k x acc =
    acc + k * x


{-| Writes `n` after `s`, allocating a new String.
-}
tag : String -> Int -> String
tag s n =
    s ++ String.fromInt n


{-| Removes `sep` from `s`, with a partial application that holds the `Char`.
-}
filterOut : Char -> String -> String
filterOut sep s =
    String.filter ((/=) sep) s


{-| Tells for each character whether it is `sep`, with a lambda that captures the `Char`.
-}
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
