module HashCons exposing (benchBuildHashed, benchHashConsHashed, benchHashConsPlain, benchSpineHashed, benchStructKeysHashed, benchStructKeysPlain, benchTraverseHashed, benchTraversePlain)

{-| Times what eco/system's `Hash.Hashed` saves, and what it costs, against plain values. A `Hashed`
value carries its hash, so using it as a key again seldom has to walk it. The price is in
making the `Hashed` value and in reading it through `Hash.value`.

Three pairs of workloads do the same work on plain and on `Hashed` values:

  - `benchHashConsPlain` (hashcons-plain) and `benchHashConsHashed` (hashcons-hashed) _hash-cons_
    `size` terms, which means keeping one shared copy of each distinct structure. Each node is
    _interned_: looked up in a table, and added if it is not there. A plain node is hashed by
    walking it, within the limits that `Hash` describes. A node with `Hashed` children is hashed
    from the hashes its children carry.
  - `benchStructKeysPlain` (seqdict-structkeys) and `benchStructKeysHashed` (hasheddict-structkeys)
    look up `size` keys that each hold a list of 50 Ints, 20 times over. The `SeqDict` hashes the
    key at each lookup. The `HashedDict` is given keys that were hashed once.
  - `benchTraversePlain` (traverse-plain) and `benchTraverseHashed` (traverse-hashed) sum the leaves
    of one tree `size` times over. In the second, each child is reached through `Hash.value`.

Two more time the making of `Hashed` values. Both depend on the compiler setting `hashedSpine`,
which lets a hash be stored in the constructor it belongs to when that constructor is not written
directly as the argument of `hashed`:

  - `benchBuildHashed` (hashed-build) builds and sums `size` trees with a recursive function that
    applies `hashed` to its own results.
  - `benchSpineHashed` (hashed-spine) makes `size` values by applying `hashed` to a `case`.

-}

import Hash exposing (Hashed, hashed, value)
import HashedDict
import HashedSet exposing (HashedSet)
import SeqDict exposing (SeqDict)


{-| A term with plain children, shaped like a type in a small language.

`PInt` and `PBool` are the leaves.

`PList` holds the type of a list's elements.

`PFun` holds the type of a function's argument, then of its result.

-}
type PTy
    = PInt
    | PBool
    | PList PTy
    | PFun PTy PTy


{-| The same terms as `PTy`, with each child `Hashed`, so that hashing a node seldom has to walk its
children. The constructors correspond to those of `PTy` one for one.
-}
type HTy
    = HInt
    | HBool
    | HList (Hashed HTy)
    | HFun (Hashed HTy) (Hashed HTy)


{-| Returns the copy of `ty` that `table` holds, or `ty` itself, added to the table, when it holds
none. The table maps each term to itself.
-}
internPlain : PTy -> SeqDict PTy PTy -> ( PTy, SeqDict PTy PTy )
internPlain ty table =
    case SeqDict.lookup ty table of
        Just ( stored, _ ) ->
            ( stored, table )

        Nothing ->
            ( ty, SeqDict.insert ty ty table )


{-| Builds the term numbered `i`, interning each node after its children, and returns the table's
copy of it with the new table. The children are terms of smaller numbers.
-}
buildPlain : Int -> SeqDict PTy PTy -> ( PTy, SeqDict PTy PTy )
buildPlain i table =
    case modBy 4 i of
        0 ->
            internPlain PInt table

        1 ->
            internPlain PBool table

        2 ->
            let
                ( e, t1 ) =
                    buildPlain (i // 3) table
            in
            internPlain (PList e) t1

        _ ->
            let
                ( a, t1 ) =
                    buildPlain (i // 2) table

                ( b, t2 ) =
                    buildPlain (i // 5) t1
            in
            internPlain (PFun a b) t2


{-| Builds the same term as `buildPlain`, with `Hashed` children, interning each node after its
children with `HashedSet.intern`.
-}
buildHashed : Int -> HashedSet HTy -> ( Hashed HTy, HashedSet HTy )
buildHashed i table =
    case modBy 4 i of
        0 ->
            HashedSet.intern (hashed HInt) table

        1 ->
            HashedSet.intern (hashed HBool) table

        2 ->
            let
                ( e, t1 ) =
                    buildHashed (i // 3) table
            in
            HashedSet.intern (hashed (HList e)) t1

        _ ->
            let
                ( a, t1 ) =
                    buildHashed (i // 2) table

                ( b, t2 ) =
                    buildHashed (i // 5) t1
            in
            HashedSet.intern (hashed (HFun a b)) t2


{-| Builds the terms numbered 1 to `n` with `buildPlain`, and returns them, the last one first, with
the table they leave.
-}
passPlain : Int -> SeqDict PTy PTy -> ( List PTy, SeqDict PTy PTy )
passPlain n table =
    List.foldl
        (\i ( acc, t ) ->
            let
                ( ty, t1 ) =
                    buildPlain i t
            in
            ( ty :: acc, t1 )
        )
        ( [], table )
        (List.range 1 n)


{-| Builds the terms numbered 1 to `n` with `buildHashed`, and returns them, the last one first,
with the table they leave.
-}
passHashed : Int -> HashedSet HTy -> ( List (Hashed HTy), HashedSet HTy )
passHashed n table =
    List.foldl
        (\i ( acc, t ) ->
            let
                ( ty, t1 ) =
                    buildHashed i t
            in
            ( ty :: acc, t1 )
        )
        ( [], table )
        (List.range 1 n)


{-| Hash-conses `size` plain terms twice through one table. Checks that the second pass adds nothing
to the table, that the table is not empty, and that the two passes give equal terms.
-}
benchHashConsPlain : Int -> Bool
benchHashConsPlain size =
    let
        ( first, t1 ) =
            passPlain size SeqDict.empty

        ( second, t2 ) =
            passPlain size t1
    in
    SeqDict.size t1 == SeqDict.size t2 && SeqDict.size t1 > 0 && first == second


{-| Hash-conses `size` terms with `Hashed` children twice through one table, with the same checks as
`benchHashConsPlain`.
-}
benchHashConsHashed : Int -> Bool
benchHashConsHashed size =
    let
        ( first, t1 ) =
            passHashed size HashedSet.empty

        ( second, t2 ) =
            passHashed size t1
    in
    HashedSet.size t1 == HashedSet.size t2 && HashedSet.size t1 > 0 && first == second


{-| Returns the key numbered `i`: the 50 Ints from `i` upwards, and one of 97 short Strings.
-}
structKey : Int -> ( List Int, String )
structKey i =
    ( List.range i (i + 49), "k" ++ String.fromInt (modBy 97 i) )


{-| The number of times the structured-key workloads look up each key.
-}
lookupRounds : Int
lookupRounds =
    20


{-| Returns the sum of the Ints from 1 to `n`.
-}
triangle : Int -> Int
triangle n =
    n * (n + 1) // 2


{-| Inserts `size` structured keys into a `SeqDict`, then looks each one up `lookupRounds` times.
Checks the sum of the values found.
-}
benchStructKeysPlain : Int -> Bool
benchStructKeysPlain size =
    let
        keys =
            List.map structKey (List.range 1 size)

        dict =
            List.foldl (\( k, i ) d -> SeqDict.insert k i d) SeqDict.empty (List.map2 Tuple.pair keys (List.range 1 size))

        total =
            List.foldl
                (\_ acc -> List.foldl (\k a -> a + Maybe.withDefault 0 (SeqDict.get k dict)) acc keys)
                0
                (List.range 1 lookupRounds)
    in
    total == lookupRounds * triangle size


{-| Inserts `size` structured keys, each made `Hashed` once, into a `HashedDict`, then looks each
one up `lookupRounds` times with those same `Hashed` values. Checks the sum of the values found.
-}
benchStructKeysHashed : Int -> Bool
benchStructKeysHashed size =
    let
        keys =
            List.map (structKey >> hashed) (List.range 1 size)

        dict =
            List.foldl (\( k, i ) d -> HashedDict.insert k i d) HashedDict.empty (List.map2 Tuple.pair keys (List.range 1 size))

        total =
            List.foldl
                (\_ acc -> List.foldl (\k a -> a + Maybe.withDefault 0 (HashedDict.get k dict)) acc keys)
                0
                (List.range 1 lookupRounds)
    in
    total == lookupRounds * triangle size


{-| A binary tree with an Int at each `PLeaf` and two plain subtrees at each `PNode`.
-}
type PTree
    = PLeaf Int
    | PNode PTree PTree


{-| A binary tree with an Int at each `HLeaf` and two `Hashed` subtrees at each `HNode`.
-}
type HTree
    = HLeaf Int
    | HNode (Hashed HTree) (Hashed HTree)


{-| The depth of the trees that the traversal workloads sum. A tree has two to this power leaves.
-}
treeDepth : Int
treeDepth =
    14


{-| Builds a balanced tree of the given depth whose leaves hold successive Ints from left to right,
starting with `first`.
-}
buildPlainTree : Int -> Int -> PTree
buildPlainTree depth first =
    if depth == 0 then
        PLeaf first

    else
        PNode (buildPlainTree (depth - 1) first) (buildPlainTree (depth - 1) (first + 2 ^ (depth - 1)))


{-| Builds the same tree as `buildPlainTree`, with `Hashed` subtrees. The root itself is not hashed.
-}
buildHashedTree : Int -> Int -> HTree
buildHashedTree depth first =
    if depth == 0 then
        HLeaf first

    else
        HNode (hashed (buildHashedTree (depth - 1) first)) (hashed (buildHashedTree (depth - 1) (first + 2 ^ (depth - 1))))


{-| Returns the sum of the leaves of a plain tree.
-}
sumPlain : PTree -> Int
sumPlain tree =
    case tree of
        PLeaf n ->
            n

        PNode l r ->
            sumPlain l + sumPlain r


{-| Returns the sum of the leaves of a tree with `Hashed` subtrees.
-}
sumHashed : HTree -> Int
sumHashed tree =
    case tree of
        HLeaf n ->
            n

        HNode l r ->
            sumHashed (value l) + sumHashed (value r)


{-| Builds one plain tree and sums its leaves `size` times. Checks each sum.
-}
benchTraversePlain : Int -> Bool
benchTraversePlain size =
    let
        tree =
            buildPlainTree treeDepth 0
    in
    List.all (\_ -> sumPlain tree == triangle (2 ^ treeDepth - 1)) (List.range 1 size)


{-| Builds one tree with `Hashed` subtrees and sums its leaves `size` times. Checks each sum.
The summing hashes nothing.
-}
benchTraverseHashed : Int -> Bool
benchTraverseHashed size =
    let
        tree =
            buildHashedTree treeDepth 0
    in
    List.all (\_ -> sumHashed tree == triangle (2 ^ treeDepth - 1)) (List.range 1 size)


{-| The depth of the trees that `benchBuildHashed` builds. A tree has two to this power leaves.
-}
buildDepth : Int
buildDepth =
    12


{-| Builds a tree with `Hashed` subtrees `size` times, and checks the sum of the leaves of each.
-}
benchBuildHashed : Int -> Bool
benchBuildHashed size =
    List.all (\i -> sumHashed (buildHashedTree buildDepth (i - i)) == triangle (2 ^ buildDepth - 1)) (List.range 1 size)


{-| A value for `benchSpineHashed` to hash, with constructors of different sizes.

`Circle` holds a radius.

`Square` holds two side lengths, which here differ by one.

`Empty` has no fields.

-}
type Shape
    = Circle Int
    | Square Int Int
    | Empty


{-| Returns the shape numbered `i`, hashed. `hashed` is applied to the whole `case`, not to a
constructor, which is what `benchSpineHashed` is for.
-}
shapeOf : Int -> Hashed Shape
shapeOf i =
    hashed
        (case modBy 3 i of
            0 ->
                Circle i

            1 ->
                Square i (i + 1)

            _ ->
                Empty
        )


{-| Returns the same shape as `shapeOf`, without a hash.
-}
plainShapeOf : Int -> Shape
plainShapeOf i =
    case modBy 3 i of
        0 ->
            Circle i

        1 ->
            Square i (i + 1)

        _ ->
            Empty


{-| Returns a number for a shape, so that shapes can be checked by a sum.
-}
measure : Shape -> Int
measure shape =
    case shape of
        Circle r ->
            r

        Square a b ->
            a + b

        Empty ->
            1


{-| Makes `size` hashed shapes and sums their measures, reading each through `Hash.value`. Checks
the sum against that of the same shapes made without a hash.
-}
benchSpineHashed : Int -> Bool
benchSpineHashed size =
    let
        total =
            List.foldl (\i acc -> acc + measure (value (shapeOf i))) 0 (List.range 1 size)
    in
    total == List.foldl (\i acc -> acc + measure (plainShapeOf i)) 0 (List.range 1 size)
