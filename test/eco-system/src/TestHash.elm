module TestHash exposing (hash, sameHash)

{-| eco's value hash of a value, for tests: eco/system's `Hash` does not expose it
(plans/hashed-self-hashing-constructors.md Phase 6), so it is read from the one entry of a `SeqSet`
holding the value, which `SeqSet` hashes with the same kernel (`FNV.hash`, inline at a known type as
`Hash.hash` was). `Debug.toString` of a `SeqSet` shows its internal structure, whose entry is
`Entry <hash> <order> <element> True`. Tests only; -1 if the structure ever changes. It prints the value, so keep it to small ones; for two
equal values of any size use `sameHash`.

-}

import SeqSet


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
