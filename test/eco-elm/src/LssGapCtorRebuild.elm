module LssGapCtorRebuild exposing (main)

{-| Function values stored in custom type constructors survive being rebuilt, wrapped by a
polymorphic function, or passed through an identity function.

`PS x` has a constructor `Cerr2 Int (Int -> x)` carrying a function. The four values summed in
`main` are:

  - `rebuilt`: `mapPS` matches `Cerr2 r t` and returns `Cerr2 r t` unchanged, so `runPS` gives
    10 + (1 + 2) = 13
  - `direct`: `runPS` applied to a `Cerr2` built in place, 4 + 1 * 2 = 6
  - `wrapped`: the polymorphic `wrapAny` puts the function `bump` in a `Box`, and `unBox` applies
    it to 5, giving 6
  - `viaId`: a `Cerr2` passed through the polymorphic `idf`, 3 + (1 + 4) = 8

The total printed is 33.

## eco

The program is a small case for lambda-set specialization, which tracks the functions that can
reach each call. Here they pass through constructor fields and type variables.

Building with `ECO_REPORT_LSS=1 ECO_REPORT_LSS_ARROW=1` prints, in the lines that start with
`pos|`, what the compiler knows about the function types in the types of compiled definitions. The
test does not check them.

-}

-- CHECK: ctorRebuild: 33

import Html exposing (text)


{-| A result that is an Int, or an Int with a function that is still to be applied.
-}
type PS x
    = Ok2 Int
    | Cerr2 Int (Int -> x)


{-| A container for one value of any type.
-}
type Box a
    = Box a


{-| Applies `f` to an `Ok2` payload and rebuilds a `Cerr2` from its own
pattern variables.
-}
mapPS : (Int -> Int) -> PS x -> PS x
mapPS f ps =
    case ps of
        Ok2 n ->
            Ok2 (f n)

        Cerr2 r t ->
            Cerr2 r t


{-| Returns the Int of an `Ok2`, or the Int of a `Cerr2` plus its function's result for 1.
-}
runPS : PS Int -> Int
runPS ps =
    case ps of
        Ok2 n ->
            n

        Cerr2 r t ->
            r + t 1


{-| Wraps a value of any type in a `Box`.
-}
wrapAny : a -> Box a
wrapAny v =
    Box v


{-| Applies the function in a `Box` to 5.
-}
unBox : Box (Int -> Int) -> Int
unBox (Box g) =
    g 5


{-| Returns its argument.
-}
idf : a -> a
idf v =
    v


{-| Adds 1.
-}
bump : Int -> Int
bump n =
    n + 1


main =
    let
        rebuilt =
            runPS (mapPS bump (Cerr2 10 (\i -> i + 2)))

        direct =
            runPS (Cerr2 4 (\i -> i * 2))

        wrapped =
            unBox (wrapAny bump)

        viaId =
            runPS (idf (Cerr2 3 (\i -> i + 4)))

        _ =
            Debug.log "ctorRebuild" (rebuilt + direct + wrapped + viaId)
    in
    text "h"
