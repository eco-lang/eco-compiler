module Lib exposing (Shape(..), apply, applyKernel, choose, classy, counted, identityLike, onlyKey, plus, size, trimDirect)

{-| Definitions for `test/scripts/check-read-set.py`, which checks that the compiler records what
the translation of a specialization reads. A specialization is filed under a key, and the facts it
reads beside that key (a declaration, a signature, the body of a function) are its _read set_. A
fact missing from the record would let a stale translation be reused. The script applies the
edits of `test/read-set/edits.json` one at a time, each made to change one kind of fact, and
compares the read sets. A text that an edit replaces here or in `Main` must occur exactly once in
its file, comments included.

Most definitions here are made to read one kind of fact, and the others to be the thing that is
read. The program is only compiled, never run. This module may name kernels because the script
passes `--kernel-package eco/readset`. `String.trim` of elm/core is an alias of
`Elm.Kernel.String.trim`, and the script changes the kernel's arity through it.

-}

import Elm.Kernel.String




{-| The type whose declaration `size` reads. An edit changes the field of `Line`.
-}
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


{-| Names a kernel in its body, and so reads the kernel's arity.
-}
trimDirect : String -> String
trimDirect x =
    Elm.Kernel.String.trim x


{-| Returns one of two functions. An edit of its body changes its signature, which `counted` reads.
-}
choose : (Int -> Int) -> Int -> Int
choose f =
    if f 1 == 2 then
        f

    else
        onlyKey


{-| Takes two parameters. An edit makes it take one and return a function, which changes the arity
that `counted` reads.
-}
plus : Int -> Int -> Int
plus a b =
    a + b


{-| Returns its argument. An edit changes only its annotation, which `counted` reads.
-}
identityLike : Int -> Int
identityLike x =
    x


{-| Reads the signature of `choose`, the interface of `plus` and the annotation
of `identityLike`.
-}
counted : Int -> Int
counted n =
    List.sum (List.map (choose identityLike) (List.map (plus n) [ n, 1 ]))


{-| Doubles its argument. An edit changes its body alone.
-}
onlyKey : Int -> Int
onlyKey n =
    n * 2
