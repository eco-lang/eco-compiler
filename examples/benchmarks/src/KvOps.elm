module KvOps exposing (benchChurn, benchCustom, benchInt, benchIntern, benchMapFold, benchString, benchTuple, benchUpdate)

{-| Times eco/system's `Kv`, a dictionary that keeps its entries in no particular order. `SeqDict`
also finds a key by its hash, but keeps its entries in insertion order. Most workloads here do the
work of one on `SeqDict`, so at equal sizes the two times show about what keeping the order costs.

  - `benchInt`, `benchString`, `benchTuple` and `benchCustom` (kv-int, kv-string, kv-tuple,
    kv-custom) do the inserts, lookups and fold of the workloads of the same names in `SeqDictKeys`,
    with the same keys. Those also check an order, which a `Kv` does not have.
  - `benchChurn` (kv-churn) does the inserts, removals and lookups of `SeqDictOps.benchChurn`.
  - `benchUpdate` (kv-update) counts keys as `SeqDictOps.benchUpdate` does, but draws another
    sequence of keys.
  - `benchIntern` (kv-intern) does the work of `SeqLargeKeys.benchIntern`.
  - `benchMapFold` (kv-map-fold) times `Kv.map` and `Kv.foldUnordered`.

A workload takes a size and returns whether its check passed.

-}

import Array
import Kv exposing (Kv)
import TypeKeys exposing (Ty)


{-| Returns the number behind the `i`-th key inserted.

7919 is prime, so for `i` from 0 to `n - 1` the results are the numbers from 0 to `n - 1`, each
once, unless `n` is a multiple of 7919. In that case there are only `n / 7919` different results.

-}
keyAt : Int -> Int -> Int
keyAt n i =
    modBy n (i * 7919 + 13)


{-| Returns the value stored under the key for `k`. Different keys can have the same value.
-}
valueOf : Int -> Int
valueOf k =
    modBy 9973 (k * 31)


{-| Returns the number behind the `i`-th key looked up. For an even `i` it is one that was inserted,
and for an odd `i` it is above `n`, so the lookup misses.
-}
lookupAt : Int -> Int -> Int
lookupAt n i =
    if modBy 2 i == 0 then
        keyAt n i

    else
        n + i


{-| Inserts `n` keys made by `toKey`, looks up `n` keys, of which every other one is present, and
returns the sum of the values and the number of lookups that hit.
-}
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


{-| Returns what `run` must return, computed without a `Kv`.

The numbers inserted are those from 0 to `n - 1`, unless `n` is a multiple of 7919. In that case
they are generated, sorted and stripped of duplicates. The hits are the lookups with an even `i`.

-}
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


{-| Returns a sorted list with each number kept once.
-}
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


{-| A key that is not comparable, so that `Dict` could not take it.

`Cell` stands for an even number, split into thousands and the rest.

`Label` stands for an odd number, written in decimal.

-}
type Key
    = Cell Int Int
    | Label String


{-| Returns the key that stands for `k`. Different numbers from 0 up give different keys.
-}
customKey : Int -> Key
customKey k =
    if modBy 2 k == 0 then
        Cell (k // 1000) (modBy 1000 k)

    else
        Label (String.fromInt k)


{-| Does the work of `run` with `Int` keys, and checks its result against `expected`.
-}
benchInt : Int -> Bool
benchInt n =
    run identity n == expected n


{-| Does the work of `run` with keys that are decimal `String`s, and checks its result against
`expected`.
-}
benchString : Int -> Bool
benchString n =
    run String.fromInt n == expected n


{-| Does the work of `run` with `( Int, Int )` keys, and checks its result against `expected`.
-}
benchTuple : Int -> Bool
benchTuple n =
    run (\k -> ( k // 1000, modBy 1000 k )) n == expected n


{-| Does the work of `run` with `Key` keys, and checks its result against `expected`.
-}
benchCustom : Int -> Bool
benchCustom n =
    run customKey n == expected n



-- CHURN


{-| The number of keys `benchChurn` keeps in its `Kv` once it has inserted that many.
-}
window : Int
window =
    1024


{-| Inserts the keys from 0 to `n - 1` in order, and returns whether the check passed. Each insert
is followed by the removal of the key `window` places back, if there is one, and by a lookup of the
key half a `window` back, which misses while there is none.

The check compares the number of lookups that hit, the final size and the final sum of the values
with the expected figures.

-}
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


{-| Returns the pseudo-random number that follows `r`. For an `r` from 1 to 2147483646 the result is
in that range too.
-}
next : Int -> Int
next r =
    modBy 2147483647 (r * 48271)


{-| Counts how often each of `n` pseudo-random keys occurs, with one `Kv.update` per key, and
returns whether the check passed. The keys are drawn from `n // 16` numbers, or from one where that
is 0.

The check compares each count and the number of keys with counts kept in an `Array`.

-}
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


{-| Looks `node` up in a table that maps each node to its canonical copy. Returns that copy, or
`node` itself after adding it to the table. The `Bool` says whether `node` was added.
-}
probe : Ty -> Kv Ty Ty -> ( Ty, Bool, Kv Ty Ty )
probe node d =
    case Kv.get node d of
        Just canon ->
            ( canon, False, d )

        Nothing ->
            ( node, True, Kv.insert node node d )


{-| Interns `n` generated types in a `Kv`, that is, keeps one canonical copy of each distinct type
tree. The keys are the trees themselves. The result is checked as `TypeKeys.internBenchWith`
describes.
-}
benchIntern : Int -> Bool
benchIntern n =
    TypeKeys.internBenchWith probe Kv.empty n


{-| Builds a `Kv` that maps each number below `n` to itself, then makes ten passes over it. Pass `p`
adds `p` to every value with `Kv.map` and sums the result with `Kv.foldUnordered`. The sum must be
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

