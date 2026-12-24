module TypeKeys exposing
    ( Ty, hashOf, rehash
    , topOfCode, drawCodes, longKey, distinctCount
    , internBenchWith, benchInternCached, benchInternRehash
    , benchDictLongKey, triangle
    )

{-| Times dictionaries and hash-consing with large keys. Hashing or comparing such a key can mean
reading a lot of data.

The keys are type trees (`Ty`), such as a compiler for a typed language handles, and Strings that
spell such a tree out. They are generated from a _code_, a number whose six digits in base `r` pick
the parts of one tree. For a given `r`, the same code gives the same tree, so drawing codes from a
smaller range gives more repeated trees.

`benchDictLongKey` keys a `Dict` by the Strings.

_Hash-consing_, or interning, keeps one canonical copy of each distinct tree in a table and replaces
an equal tree by that copy. `benchInternCached` and `benchInternRehash` do the same interning and
differ in where a node's hash comes from. The first reads it from the node, where it was stored when
the node was built. The second computes it by walking the whole subtree at each lookup.

A workload takes a size and returns whether its check passed.

-}

import Array exposing (Array)
import Dict exposing (Dict)
import Set



-- TYPES


{-| A type, as a tree: a leaf, or a list, pair, function or record made of other types.

`topOfCode` makes them. The hash of one is known without walking the tree (`hashOf`), and equal
types have equal hashes.

-}
type Ty
    = TLeaf Int
    | TList Int Ty
    | TTuple Int Ty Ty
    | TFun Int (List Ty) Ty
    | TRec Int (List ( String, Ty ))


{-| The number that hashes are reduced by: `mix` gives a result from 0 up to but not including it.
-}
hashBase : Int
hashBase =
    67108864


{-| Returns the hash `h` with `x` mixed in.
-}
mix : Int -> Int -> Int
mix h x =
    modBy hashBase (h * 33 + modBy hashBase x + 7)


{-| Returns a hash of every character of `s`.
-}
stringHash : String -> Int
stringHash s =
    String.foldl (\c h -> mix h (Char.toCode c)) 5381 s


{-| Returns the hash of a type without walking its parts.
-}
hashOf : Ty -> Int
hashOf t =
    case t of
        TLeaf k ->
            k + 1

        TList h _ ->
            h

        TTuple h _ _ ->
            h

        TFun h _ _ ->
            h

        TRec h _ ->
            h


{-| Returns the same hash as `hashOf`, but computes it by walking the whole tree.
-}
rehash : Ty -> Int
rehash t =
    case t of
        TLeaf k ->
            k + 1

        TList _ e ->
            mix 11 (rehash e)

        TTuple _ a b ->
            mix (mix 12 (rehash a)) (rehash b)

        TFun _ args res ->
            mix (List.foldl (\a h -> mix h (rehash a)) 13 args) (rehash res)

        TRec _ fields ->
            List.foldl (\( n, ft ) h -> mix (mix h (stringHash n)) (rehash ft)) 14 fields


{-| Builds a list type with its hash.
-}
mkList : Ty -> Ty
mkList e =
    TList (mix 11 (hashOf e)) e


{-| Builds a pair type with its hash.
-}
mkTuple : Ty -> Ty -> Ty
mkTuple a b =
    TTuple (mix (mix 12 (hashOf a)) (hashOf b)) a b


{-| Builds a function type with its hash.
-}
mkFun : List Ty -> Ty -> Ty
mkFun args res =
    TFun (mix (List.foldl (\a h -> mix h (hashOf a)) 13 args) (hashOf res)) args res


{-| Builds a record type with its hash, which covers the field names too.
-}
mkRec : List ( String, Ty ) -> Ty
mkRec fields =
    TRec (List.foldl (\( n, ft ) h -> mix (mix h (stringHash n)) (hashOf ft)) 14 fields) fields



-- GENERATOR


{-| Returns the `i`-th of 40 small function types, which take two leaves and give a leaf. The types
for `i` from 0 to 39 are distinct.
-}
pool1 : Int -> Ty
pool1 i =
    mkFun [ TLeaf (modBy 4 i), TLeaf (modBy 4 (i // 4)) ] (TLeaf (modBy 4 (i // 16)))


{-| Returns the `i`-th of 400 pair types, each made of a small function type and a list of one.
The types for `i` from 0 to 399 are distinct.
-}
pool2 : Int -> Ty
pool2 i =
    mkTuple (pool1 (modBy 40 i)) (mkList (pool1 (i // 40)))


{-| Returns the type that `code` stands for: a function of four pair types that gives a record of
two fields. The six base-`r` digits of `code` pick the six pair types in it.

For an `r` of at most 400, different codes from 0 up to but not including `r ^ 6` give different
types. In JavaScript the codes must also be below `2 ^ 31`, because `//` truncates to 32 bits there.

-}
topOfCode : Int -> Int -> Ty
topOfCode r code =
    let
        digit k =
            pool2 (modBy r (code // (r ^ k)))
    in
    mkFun [ digit 0, digit 1, digit 2, digit 3 ]
        (mkRec [ ( "result", digit 4 ), ( "state", mkList (digit 5) ) ])


{-| Returns the pseudo-random number that follows `seed`. Both are from 1 to 2147483646.
-}
next : Int -> Int
next seed =
    modBy 2147483647 (seed * 16807)


{-| Returns `n` pseudo-random codes of six base-`r` digits each. The same arguments give the same
codes, and a code can occur more than once.
-}
drawCodes : Int -> Int -> List Int
drawCodes r n =
    let
        digits k seed acc =
            if k <= 0 then
                ( acc, seed )

            else
                let
                    s =
                        next seed
                in
                digits (k - 1) s (acc * r + modBy r s)

        go i seed acc =
            if i <= 0 then
                List.reverse acc

            else
                let
                    ( code, s ) =
                        digits 6 seed 0
                in
                go (i - 1) s (code :: acc)
    in
    go n 1 []


{-| Returns the number of different codes in the list.
-}
distinctCount : List Int -> Int
distinctCount codes =
    Set.size (Set.fromList codes)



-- LONG STRING KEYS


{-| Returns the pieces of text that spell a type out, followed by `acc`.
-}
fragments : Ty -> List String -> List String
fragments t acc =
    case t of
        TLeaf k ->
            (case k of
                0 ->
                    "I"

                1 ->
                    "F"

                2 ->
                    "S"

                _ ->
                    "B"
            )
                :: acc

        TList _ e ->
            "L(" :: fragments e (")" :: acc)

        TTuple _ a b ->
            "T(" :: fragments a ("," :: fragments b (")" :: acc))

        TFun _ args res ->
            "F(" :: List.foldr (\a rest -> fragments a ("," :: rest)) (")>" :: fragments res acc) args

        TRec _ fields ->
            "R{" :: List.foldr (\( n, ft ) rest -> n :: ":" :: fragments ft ("," :: rest)) ("}" :: acc) fields


{-| Returns a String of the form `l|<number>|<type>|#<tag>`, where the number is `code` modulo 97
and the type is that of `topOfCode r code`, spelt out.

It has about 190 characters. Two keys for the same code differ only in the tag at the end.

-}
longKey : Int -> Int -> Int -> String
longKey r code tag =
    String.concat ("l|" :: String.fromInt (modBy 97 code) :: "|" :: fragments (topOfCode r code) [ "|#", String.fromInt tag ])


{-| Builds a `Dict` of `n` entries keyed by Strings of about 190 characters, then does `n` lookups,
of which every second one misses. The String for a missing key differs from one that is present only
in the number at its end. The keys are built again for the lookups.

It checks the size, the number of hits and the sum of the values.

-}
benchDictLongKey : Int -> Bool
benchDictLongKey n =
    let
        codes =
            Array.fromList (drawCodes 20 n)

        codeAt j =
            Maybe.withDefault 0 (Array.get j codes)

        d =
            List.foldl (\j acc -> Dict.insert (longKey 20 (codeAt j) j) j acc) Dict.empty (List.range 0 (n - 1))

        -- An even j looks up key j. An odd j looks up that String with tag j + n, which is absent.
        hits =
            List.foldl
                (\j acc ->
                    let
                        tag =
                            if modBy 2 j == 0 then
                                j

                            else
                                j + n
                    in
                    case Dict.get (longKey 20 (codeAt j) tag) d of
                        Just _ ->
                            acc + 1

                        Nothing ->
                            acc
                )
                0
                (List.range 0 (n - 1))
    in
    (Dict.size d == n)
        && (hits == (n + 1) // 2)
        && (Dict.foldl (\_ v s -> s + v) 0 d == triangle n)



{-| Returns `0 + 1 + ... + (n - 1)`, for an `n` of at least 0.

The even factor is halved before the multiplication, because `//` truncates its result to 32 bits
in JavaScript.

-}
triangle : Int -> Int
triangle n =
    if modBy 2 n == 0 then
        (n // 2) * (n - 1)

    else
        n * ((n - 1) // 2)



-- HASH-CONSING


{-| A table of canonical nodes. `buckets` maps a hash to the nodes that have it, and `size` counts
the nodes in the table.
-}
type alias InternTable =
    { buckets : Dict Int (List Ty)
    , size : Int
    }


{-| A table with no nodes.
-}
emptyTable : InternTable
emptyTable =
    { buckets = Dict.empty, size = 0 }


{-| Looks for a node equal to `node` under the hash that `h` gives. Returns that node, or `node`
itself after adding it to the table.

The `Bool` says whether `node` was added. A table must be used with the same `h` throughout.

-}
probe : (Ty -> Int) -> Ty -> InternTable -> ( Ty, Bool, InternTable )
probe h node table =
    let
        k =
            h node

        bucket =
            Maybe.withDefault [] (Dict.get k table.buckets)
    in
    case List.filter (\x -> x == node) bucket of
        found :: _ ->
            ( found, False, table )

        [] ->
            ( node, True, { buckets = Dict.insert k (node :: bucket) table.buckets, size = table.size + 1 } )


{-| Returns `t` rebuilt from the canonical copies of its parts, and the table with those parts in
it. `t` itself is not interned, and neither are leaves.

`probeFn` works as `internBenchWith` describes.

-}
consChildren : (Ty -> tbl -> ( Ty, Bool, tbl )) -> Ty -> tbl -> ( Ty, tbl )
consChildren probeFn t table =
    case t of
        TLeaf _ ->
            ( t, table )

        TList _ e ->
            let
                ( e1, t1 ) =
                    cons probeFn e table
            in
            ( mkList e1, t1 )

        TTuple _ a b ->
            let
                ( a1, t1 ) =
                    cons probeFn a table

                ( b1, t2 ) =
                    cons probeFn b t1
            in
            ( mkTuple a1 b1, t2 )

        TFun _ args res ->
            let
                ( revArgs, t1 ) =
                    List.foldl (\a ( acc, tb ) -> cons probeFn a tb |> Tuple.mapFirst (\c -> c :: acc)) ( [], table ) args

                ( res1, t2 ) =
                    cons probeFn res t1
            in
            ( mkFun (List.reverse revArgs) res1, t2 )

        TRec _ fields ->
            let
                ( revFields, t1 ) =
                    List.foldl (\( n, ft ) ( acc, tb ) -> cons probeFn ft tb |> Tuple.mapFirst (\c -> ( n, c ) :: acc)) ( [], table ) fields
            in
            ( mkRec (List.reverse revFields), t1 )


{-| Returns the canonical copy of `t`, and the table with `t` and its parts in it. Leaves are
returned as they are and are not put in the table.

`probeFn` works as `internBenchWith` describes.

-}
cons : (Ty -> tbl -> ( Ty, Bool, tbl )) -> Ty -> tbl -> ( Ty, tbl )
cons probeFn t table =
    case consChildren probeFn t table of
        ( (TLeaf _) as leaf, t1 ) ->
            ( leaf, t1 )

        ( node, t1 ) ->
            let
                ( canon, _, t2 ) =
                    probeFn node t1
            in
            ( canon, t2 )


{-| Interns `n` generated types, parts first, in a table that starts as `empty`, and checks the
result.

`probeFn` takes a node and a table. It must return the canonical copy of the node, whether the node
was new to the table, and the table with the node in it.

The check compares the number of generated types that were new with the number of distinct codes
they came from. It also compares the canonical copy of every 64th generated type with the type
itself.

-}
internBenchWith : (Ty -> tbl -> ( Ty, Bool, tbl )) -> tbl -> Int -> Bool
internBenchWith probeFn empty n =
    let
        codes =
            drawCodes 6 n

        step code ( i, ( newTops, ok ), table ) =
            let
                fresh =
                    topOfCode 6 code

                ( node, table1 ) =
                    consChildren probeFn fresh table

                ( canon, isNew, table2 ) =
                    probeFn node table1

                sampleOk =
                    modBy 64 i /= 0 || canon == fresh
            in
            ( i + 1
            , ( if isNew then
                    newTops + 1

                else
                    newTops
              , ok && sampleOk
              )
            , table2
            )

        ( _, ( tops, allOk ), _ ) =
            List.foldl step ( 0, ( 0, True ), empty ) codes
    in
    allOk && tops == distinctCount codes


{-| Interns `n` generated types in a table keyed by the hashes stored in the nodes, and checks the
result as `internBenchWith` does.
-}
benchInternCached : Int -> Bool
benchInternCached n =
    internBenchWith (probe hashOf) emptyTable n


{-| Does the work of `benchInternCached`, but computes a node's hash from its whole subtree each
time the node is looked up.
-}
benchInternRehash : Int -> Bool
benchInternRehash n =
    internBenchWith (probe rehash) emptyTable n
