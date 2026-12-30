module Show exposing (compareShown)

{-| Prints and compares a list of `Shown`. The runtime does both by the type's descriptor.
-}

import Types exposing (Shown)


compareShown : Int -> List Shown -> List Shown -> String
compareShown n xs ys =
    if n > 0 then
        compareShown (n - 1) ys xs

    else if xs == ys then
        Debug.toString xs

    else
        "different"
