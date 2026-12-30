module KnownCtorCaseFoldTest exposing (main)

{-| A `case` on a value built by a constructor earlier in the same function can have its branch
picked at compile time, with the branch reading the constructor's arguments directly. A wrong branch
or argument would change these results:

  - `direct`: a two-field constructor bound by a `let` and matched at once.
  - `helper`: the value is built by one small function and matched by another, so the two meet only
    once both are inlined.
  - `literal`: the constructor's arguments are a literal and a top-level value.
  - `loop`: a tail-recursive loop builds and matches a step value on each iteration.
  - `enum`: a nullary constructor of a type whose other constructors have fields.
  - `kept`: the value is matched and also used after the `case`.
  - `boxed`: a constructor whose one field is a `String`.

## eco

Exercises `Compiler.MonoOpt.KnownCtorCase` (the setting `repr.knownCtorCase`). The CHECK-MLIR-NOT
lines check that the module builds no `KcPair`, `KcRect`, `KcLit` or `KcStep`: the program builds
each of them only where the pass folds the `case`. `KcKeep` must still be built, because `kept` uses
the value after the `case`.

-}

-- CHECK: direct: 34
-- CHECK: helper: 4
-- CHECK: literal: 10
-- CHECK: loop: 500000500000
-- CHECK: enum: "none"
-- CHECK: kept: 9
-- CHECK: boxed: "eco!"
-- CHECK-MLIR-NOT: constructor = "KcPair"
-- CHECK-MLIR-NOT: constructor = "KcRect"
-- CHECK-MLIR-NOT: constructor = "KcLit"
-- CHECK-MLIR-NOT: constructor = "KcStep"
-- CHECK-MLIR: constructor = "KcKeep"

import Html exposing (text)


{-| The type `direct` matches on.
-}
type Pair
    = KcPair Int Int
    | KcSingle Int
    | KcNoPair


{-| The type `mkShape` builds and `width` matches on.
-}
type Shape
    = KcRect Int Int
    | KcCircle Int


{-| The type `literal` matches on.
-}
type Lit
    = KcLit Int Int
    | KcOther


{-| The state `loop` builds on each iteration. `KcDone` is never built.
-}
type Step
    = KcStep Int Int
    | KcDone Int


{-| A type with a nullary constructor beside constructors with fields, for `enum`.
-}
type Opt
    = KcNone
    | KcOne Int
    | KcTwo Int Int


{-| The type of the value that `kept` uses twice.
-}
type Keep
    = KcKeep Int Int
    | KcLost


{-| A type with a boxed field, for `boxed`.
-}
type Label
    = KcBox String
    | KcEmpty


{-| The top-level value among the constructor arguments in `literal`.
-}
offset : Int
offset =
    7


{-| Builds a pair and matches on it at once, returning `a * 10 + b`.
-}
direct : Int -> Int -> Int
direct a b =
    let
        p =
            KcPair a b
    in
    case p of
        KcPair x y ->
            x * 10 + y

        KcSingle x ->
            x

        KcNoPair ->
            0


{-| Builds the value that `width` matches on.
-}
mkShape : Int -> Int -> Shape
mkShape w h =
    KcRect w h


{-| Returns the first field of either constructor.
-}
width : Shape -> Int
width s =
    case s of
        KcRect w _ ->
            w

        KcCircle r ->
            r


{-| Returns `w`, by building a shape in one function and matching on it in another.
-}
helper : Int -> Int -> Int
helper w h =
    width (mkShape w h)


{-| Returns the sum of the two constructor arguments, 3 and `offset`.
-}
literal : () -> Int
literal () =
    let
        l =
            KcLit 3 offset
    in
    case l of
        KcLit a b ->
            a + b

        KcOther ->
            0


{-| Returns `acc` plus the sum of 1 to `n`, passing both through a `KcStep` on each iteration.
-}
loop : Int -> Int -> Int
loop n acc =
    let
        st =
            KcStep n acc
    in
    case st of
        KcStep i a ->
            if i == 0 then
                a

            else
                loop (i - 1) (a + i)

        KcDone a ->
            a


{-| Matches on the nullary constructor, so the result is "none" for any `n`.
-}
enum : Int -> String
enum n =
    let
        o =
            KcNone
    in
    case o of
        KcNone ->
            "none"

        KcOne x ->
            String.fromInt (x + n)

        KcTwo x y ->
            String.fromInt (x + y + n)


{-| Returns the product of the fields, for the second use of the value in `kept`.
-}
size : Keep -> Int
size k =
    case k of
        KcKeep a b ->
            a * b

        KcLost ->
            0


{-| Returns `a + a * b`, using the value in a `case` and again in the call of `size`.
-}
kept : Int -> Int -> Int
kept a b =
    let
        k =
            KcKeep a b
    in
    (case k of
        KcKeep x _ ->
            x

        KcLost ->
            0
    )
        + size k


{-| Returns `s` with "!" after it, read back from a constructor's field.
-}
boxed : String -> String
boxed s =
    let
        l =
            KcBox s
    in
    case l of
        KcBox t ->
            t ++ "!"

        KcEmpty ->
            ""


main =
    let
        _ =
            Debug.log "direct" (direct 3 4)

        _ =
            Debug.log "helper" (helper 4 3)

        _ =
            Debug.log "literal" (literal ())

        _ =
            Debug.log "loop" (loop 1000000 0)

        _ =
            Debug.log "enum" (enum 1)

        _ =
            Debug.log "kept" (kept 3 2)

        _ =
            Debug.log "boxed" (boxed "eco")
    in
    text "done"
