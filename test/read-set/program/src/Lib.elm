module Lib exposing (Shape(..), apply, applyKernel, choose, classy, counted, identityLike, onlyKey, plus, size, trimDirect)

{-| Definitions whose translation reads one kind of fact each beside its filing
key, for test/scripts/check-read-set.py. This module may name kernels
(`--kernel-package eco/readset`); the alias of `Elm.Kernel.String.trim` is
elm/core's `String.trim`.
-}

import Elm.Kernel.String




type Shape a
    = Dot a
    | Line Int


{-| Reads the declaration of `Shape`, and never the type of `Line`'s field.
-}
size : Shape a -> Maybe a
size shape =
    case shape of
        Dot x ->
            Just x

        Line _ ->
            Nothing


{-| The class of the variable in `xs`'s type decides how `List.length` is asked
for.
-}
classy : Int -> Int
classy n =
    let
        xs : List number
        xs =
            []
    in
    List.length xs + n


{-| `h` is called directly when the annotation of the function that `f`'s lambda
set names has as many arrows as the call has arguments. Nothing here names that
function.
-}
apply : (Int -> Int -> Int) -> Int -> Int
apply f n =
    let
        h =
            f n
    in
    h 3


{-| Calls the kernel that `f`'s lambda set names.
-}
applyKernel : (String -> b) -> String -> b
applyKernel f x =
    f x


trimDirect : String -> String
trimDirect x =
    Elm.Kernel.String.trim x


choose : (Int -> Int) -> Int -> Int
choose f =
    if f 1 == 2 then
        f

    else
        onlyKey


plus : Int -> Int -> Int
plus a b =
    a + b


identityLike : Int -> Int
identityLike x =
    x


{-| Reads the signature of `choose`, the interface of `plus` and the annotation
of `identityLike`.
-}
counted : Int -> Int
counted n =
    List.sum (List.map (choose identityLike) (List.map (plus n) [ n, 1 ]))


onlyKey : Int -> Int
onlyKey n =
    n * 2
