module KvOps exposing (benchChurn, benchCustom, benchInt, benchIntern, benchMapFold, benchString, benchTuple, benchUpdate)

{-| Workloads of eco/system's `Kv`, the unordered hash trie, each mirroring a `seqdict-*` one with the
same keys and sizes, so the two figures read against each other (a `Kv` keeps no insertion order, so
it skips the order array's work):

  - `benchInt`, `benchString`, `benchTuple`, `benchCustom` (kv-int, kv-string, kv-tuple, kv-custom):
    `SeqDictKeys`' work, insert `n` keys, look up `n` (half of them present) and fold the values.
    Checked against the generator, with no table: the value sum and the hit count.
  - `benchChurn` (kv-churn): `seqdict-churn`'s sliding window of 1,024 live keys. Checked by the hit
    count in closed form and the final size and value sum.
  - `benchUpdate` (kv-update): `Kv.update` counts of `n` pseudo-random keys from a range of `n / 16`.
    Checked against counts kept in an `Array Int`.
  - `benchIntern` (kv-intern): `seqdict-intern`'s hash-consing of type trees, with a `Kv Ty Ty`.
  - `benchMapFold` (kv-map-fold): ten passes of `Kv.map` and `Kv.foldUnordered` over a `Kv Int Int` of `n`
    entries, built once; these walk the trie's branches with `JsArray.map` and `JsArray.foldl`
    (plans/eco-span-03-jsarray.md, PB). Checked by closed form.

-}

import Array
import Kv exposing (Kv)
import TypeKeys exposing (Ty)


keyAt : Int -> Int -> Int
keyAt n i =
    modBy n (i * 7919 + 13)


valueOf : Int -> Int
valueOf k =
    modBy 9973 (k * 31)


lookupAt : Int -> Int -> Int
lookupAt n i =
    if modBy 2 i == 0 then
        keyAt n i

    else
        n + i


run : (Int -> k) -> Int -> ( Int, Int )
run toKey n =
    let
        d =
            List.foldl (\i acc -> Kv.insert (toKey (keyAt n i)) (valueOf (keyAt n i)) acc) Kv.empty (List.range 0 (n - 1))

        hits =
            List.foldl
                (\i acc ->
                    case Kv.get (toKey (lookupAt n i)) d of
                        Just _ ->
                            acc + 1

                        Nothing ->
                            acc
                )
                0
                (List.range 0 (n - 1))
    in
    ( Kv.foldUnordered (\_ v s -> s + v) 0 d, hits )


expected : Int -> ( Int, Int )
expected n =
    let
        keys =
            if modBy 7919 n /= 0 then
                List.range 0 (n - 1)

            else
                dedupe (List.sort (List.map (keyAt n) (List.range 0 (n - 1))))
    in
    ( List.foldl (\k s -> s + valueOf k) 0 keys, (n + 1) // 2 )


dedupe : List Int -> List Int
dedupe sorted =
    case sorted of
        a :: b :: rest ->
            if a == b then
                dedupe (b :: rest)

            else
                a :: dedupe (b :: rest)

        _ ->
            sorted


type Key
    = Cell Int Int
    | Label String


customKey : Int -> Key
customKey k =
    if modBy 2 k == 0 then
        Cell (k // 1000) (modBy 1000 k)

    else
        Label (String.fromInt k)


benchInt : Int -> Bool
benchInt n =
    run identity n == expected n


benchString : Int -> Bool
benchString n =
    run String.fromInt n == expected n


benchTuple : Int -> Bool
benchTuple n =
    run (\k -> ( k // 1000, modBy 1000 k )) n == expected n


benchCustom : Int -> Bool
benchCustom n =
    run customKey n == expected n



-- CHURN


window : Int
window =
    1024


benchChurn : Int -> Bool
benchChurn n =
    let
        step i ( d, hits ) =
            let
                inserted =
                    Kv.insert i i d

                trimmed =
                    if i >= window then
                        Kv.remove (i - window) inserted

                    else
                        inserted

                hit =
                    case Kv.get (i - window // 2) trimmed of
                        Just _ ->
                            1

                        Nothing ->
                            0
            in
            ( trimmed, hits + hit )

        ( final, totalHits ) =
            List.foldl step ( Kv.empty, 0 ) (List.range 0 (n - 1))

        live =
            List.range (max 0 (n - window)) (n - 1)
    in
    (totalHits == max 0 (n - window // 2))
        && (Kv.size final == List.length live)
        && (Kv.foldUnordered (\_ v s -> s + v) 0 final == List.sum live)



-- UPDATE


next : Int -> Int
next r =
    modBy 2147483647 (r * 48271)


benchUpdate : Int -> Bool
benchUpdate n =
    let
        range =
            max 1 (n // 16)

        keys =
            List.foldl (\_ ( r, acc ) -> ( next r, modBy range r :: acc )) ( 12345, [] ) (List.range 1 n)
                |> Tuple.second

        counts =
            List.foldl
                (\k acc ->
                    Kv.update k
                        (\m ->
                            case m of
                                Just c ->
                                    Just (c + 1)

                                Nothing ->
                                    Just 1
                        )
                        acc
                )
                Kv.empty
                keys

        model =
            List.foldl (\k arr -> Array.set k (Maybe.withDefault 0 (Array.get k arr) + 1) arr) (Array.repeat range 0) keys
    in
    Kv.foldUnordered (\k c ok -> ok && Array.get k model == Just c) True counts
        && (Kv.size counts == List.length (List.filter (\c -> c > 0) (Array.toList model)))



-- INTERN


probe : Ty -> Kv Ty Ty -> ( Ty, Bool, Kv Ty Ty )
probe node d =
    case Kv.get node d of
        Just canon ->
            ( canon, False, d )

        Nothing ->
            ( node, True, Kv.insert node node d )


benchIntern : Int -> Bool
benchIntern n =
    TypeKeys.internBenchWith probe Kv.empty n


{-| kv-map-fold: a `Kv Int Int` mapping `i` to `i` for `i` below `n`, then ten passes, each adding the
pass number to every value with `Kv.map` and summing with `Kv.foldUnordered`. The sums are
`0 + 1 + ... + (n - 1) + p * n`.
-}
benchMapFold : Int -> Bool
benchMapFold n =
    let
        d =
            List.foldl (\i acc -> Kv.insert i i acc) Kv.empty (List.range 0 (n - 1))

        tri =
            List.foldl (+) 0 (List.range 0 (n - 1))

        passOk p =
            Kv.foldUnordered (\_ v s -> s + v) 0 (Kv.map (\_ v -> v + p) d) == tri + p * n
    in
    List.all passOk (List.range 1 10)

