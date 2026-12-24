module TestHash exposing (hash, sameHash)

{-| Tests of eco's value hash need the hash of a value, which eco/system's `Hash` does not expose.
This module, for tests only, gets it from a `SeqSet`, which hashes its elements with `FNV.hash`. In
native code that hash can be computed inline where the type of the element is known.
-}

import SeqSet


{-| Returns the hash of `x`, or -1 if it cannot be found.

It is read from the text `Debug.toString` gives for a `SeqSet` holding only `x`. That text shows the
set's internal structure, where the entry of `x` is `Entry <hash> <order> <element> True`; the -1 is
for the case that the structure changes. The text contains the whole value, so keep `x` small. For
two equal values of any size use `sameHash`.

-}
hash : a -> Int
hash x =
    case String.split "Entry " (Debug.toString (SeqSet.insert x SeqSet.empty)) of
        _ :: rest :: _ ->
            String.toList rest
                |> takeDigits
                |> String.fromList
                |> String.toInt
                |> Maybe.withDefault -1

        _ ->
            -1


{-| Whether the equal values `a` and `b` hash alike: a `SeqSet` holding `a` finds `b` only then (it
compares hashes before `==`). Prints nothing, so any size is fine.
-}
sameHash : a -> a -> Bool
sameHash a b =
    SeqSet.member b (SeqSet.insert a SeqSet.empty)


{-| Returns the digits at the start of `chars`, up to the first character that is not one.
-}
takeDigits : List Char -> List Char
takeDigits chars =
    case chars of
        c :: more ->
            if Char.isDigit c then
                c :: takeDigits more

            else
                []

        [] ->
            []
