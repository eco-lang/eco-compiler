module LazyThunkTest exposing (main)

{-| `Html.Lazy` passes an Int, Float or Char to the view function without boxing it. The view would
show the same result if it were boxed, so the output alone cannot tell.

The compiler turns a call of `lazyN` with all its arguments into a call of the kernel `lazyThunk` on
one closure, which captures the view function and the arguments, each in its own representation, and
takes only a `()`.

The program calls `lazy` at an Int, a Float, a Char and a Bool; `lazy3` at an Int, a Float and a
Char together; `lazy8` at eight Ints; `lazy` with a top-level view function and with a closure that
captures a local; and `lazy` as a function value (`List.map2 Lazy.lazy`). Each view logs what it was
given. The checks are that nothing is boxed, that `lazyThunk` is called, and that no call of the
`lazy` or the `lazy8` kernel is left.

-}

-- BOXES: 0
-- CHECK-DAG: int: 7
-- CHECK-DAG: float: 2.5
-- CHECK-DAG: char: 'x'
-- CHECK-DAG: bool: True
-- CHECK-DAG: mixed: (1,1.5,'c')
-- CHECK-DAG: eight: [1,2,3,4,5,6,7,8]
-- CHECK-DAG: top: 42
-- CHECK-DAG: captured: 105
-- CHECK-DAG: value: 10
-- CHECK-DAG: value: 20
-- CHECK: built: 11
-- CHECK-MLIR: Elm_Kernel_VirtualDom_lazyThunk
-- CHECK-MLIR-NOT: Elm_Kernel_VirtualDom_lazy(
-- CHECK-MLIR-NOT: Elm_Kernel_VirtualDom_lazy8(

import Html exposing (Html)
import Html.Lazy as Lazy


{-| Logs `value` under `label` and returns a text node showing `label`.
-}
logged : String -> a -> Html msg
logged label value =
    let
        _ =
            Debug.log label value
    in
    Html.text label


{-| A top-level view function of one Int.
-}
topView : Int -> Html msg
topView n =
    logged "top" n


main =
    let
        offset =
            List.length [ (), (), (), (), () ] + 100

        nodes =
            [ Lazy.lazy (\n -> logged "int" n) 7
            , Lazy.lazy (\f -> logged "float" f) 2.5
            , Lazy.lazy (\c -> logged "char" c) 'x'
            , Lazy.lazy (\b -> logged "bool" b) True
            , Lazy.lazy3 (\i f c -> logged "mixed" ( i, f, c )) 1 1.5 'c'
            , Lazy.lazy8 (\a b c d e f g h -> logged "eight" [ a, b, c, d, e, f, g, h ]) 1 2 3 4 5 6 7 8
            , Lazy.lazy topView 42
            , Lazy.lazy (\n -> logged "captured" (n + offset)) 0
            , Html.text "spacer"
            ]
                ++ List.map2 Lazy.lazy [ \n -> logged "value" n, \n -> logged "value" n ] [ 10, 20 ]

        _ =
            Debug.log "built" (List.length nodes)
    in
    Html.div [] nodes
