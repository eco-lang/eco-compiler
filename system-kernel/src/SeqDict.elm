module SeqDict exposing
    ( SeqDict
    , empty, singleton, insert, update, updateIfExists, remove
    , get, lookup, isEmpty, member, size, unorderedEquals
    , union, intersect, diff, merge
    , toList, fromList, keys, values
    , foldl, foldr, map, filter, filterMap, partition
    )

{-| Some dictionaries are read back in the order they were filled, or have keys that elm/core's
`Dict` does not take because they are not `comparable`. This module is a dictionary for both: a key
can be any value that `==` can compare, and `foldl` and `toList` give the entries in insertion
order.

A new key goes at the end of that order. Inserting a key that is present keeps its place, and a key
that was removed and is inserted again goes at the end.

A key is found by its hash, the one [`Hash.Hashed`](Hash#Hashed) stores, and `==` then settles
whether two keys with the same hash are equal. Hashing walks into the key.
[`HashedDict`](HashedDict) keeps each key together with its hash, so that a large key need not be
walked at each operation.

`==` on two `SeqDict`s compares their entries in insertion order; `unorderedEquals` ignores the
order. `Debug.toString` of a `SeqDict` shows its internal structure, which may change; print
`toList` instead.


# Seq Dictionary

@docs SeqDict


# Build

@docs empty, singleton, insert, update, updateIfExists, remove


# Query

@docs get, lookup, isEmpty, member, size, unorderedEquals


# Combine

@docs union, intersect, diff, merge


# Lists

@docs toList, fromList, keys, values


# Transform

@docs foldl, foldr, map, filter, filterMap, partition

-}

import Array exposing (Array)
import Bitmap
import Bitwise
import FNV
import JsArray exposing (JsArray)
import SeqDictTrie


{-| A dictionary from keys `k` to values `v`, in which no two keys are equal by `==`, and which
keeps its entries in insertion order.
-}
type
    SeqDict k v
    -- The root of the hash trie, which is a `Branch`, and the entries in insertion order. The two
    -- share the `Entry` objects: the trie finds a key, the order array iterates. The runtimes' `==`
    -- and value hash know this constructor by name or tag and read the order array and the fields
    -- of `Entry` by position, so the layout must change in step with them.
    = SeqDict_elm_builtin (Node k v) (IntDict k v)


{-| One key-value pair: the hash of the key, the index of the pair in the order array, the key and
the value.
-}
type Entry k v
    = Entry Int Int k v


{-| A node of the hash trie, the tree that finds an entry by the hash of its key. Each level of the
tree goes by the next 5 bits of the hash, called a _chunk_, starting from the lowest.

A `Branch` holds a 32-bit bitmap of the chunks present at its level and one slot for each of them,
in bit order (`Bitmap.index` finds a slot).

A `Collision` holds two or more entries whose hashes are equal, in ascending index order, and that
hash.

A branch below the root is never empty, and it never has a single `Data` or a single
`Sub (Collision …)` as its only slot: a removal that would leave one puts that slot in the place of
the branch.

-}
type Node k v
    = Branch Int (JsArray (Slot k v))
    | Collision Int (List (Entry k v))


{-| A slot of a `Branch`: an entry for `Data`, or a node one level down for `Sub`.
-}
type Slot k v
    = Data (Entry k v)
    | Sub (Node k v)


{-| The number of bits of the hash that each level of the trie goes by.
-}
shiftStep : Int
shiftStep =
    5


{-| The mask that keeps one chunk of a hash, its lowest `shiftStep` bits.
-}
bitMask : Int
bitMask =
    31


{-| Returns the 5 bits of `hash` that start at bit `shift`, as a number from 0 to 31.
-}
chunkAt : Int -> Int -> Int
chunkAt shift hash =
    Bitwise.and bitMask (Bitwise.shiftRightZfBy shift hash)


{-| Returns the stored hash of an entry's key.
-}
entryHash : Entry k v -> Int
entryHash (Entry hash _ _ _) =
    hash


{-| A dictionary with no entries.
-}
empty : SeqDict k v
empty =
    SeqDict_elm_builtin emptyRoot intDictEmpty


{-| The root of a dictionary with no entries.
-}
emptyRoot : Node k v
emptyRoot =
    Branch 0 JsArray.empty


{-| Creates a dictionary of one key-value pair.
-}
singleton : k -> v -> SeqDict k v
singleton key val =
    insert key val empty


{-| Returns whether the dictionary has no entries.

    isEmpty empty == True

-}
isEmpty : SeqDict k v -> Bool
isEmpty (SeqDict_elm_builtin _ order) =
    order.size == 0


{-| Returns the number of entries, without walking the dictionary.
-}
size : SeqDict k v -> Int
size (SeqDict_elm_builtin _ order) =
    order.size


{-| Returns the value of `key`, or `Nothing` when the key is absent.

    animals = fromList [ ("Tom", Cat), ("Jerry", Mouse) ]

    get "Tom"   animals == Just Cat
    get "Jerry" animals == Just Mouse
    get "Spike" animals == Nothing

-}
get : k -> SeqDict k v -> Maybe v
get key (SeqDict_elm_builtin root _) =
    case getEntry (FNV.hash key) key root of
        Just (Entry _ _ _ value) ->
            Just value

        Nothing ->
            Nothing


{-| Returns the stored key that equals `key`, with its value, or `Nothing` when the key is absent.
The stored key may be a different object from `key`, which matters to a program that shares one copy
of each key.

    lookup "Tom" (fromList [ ( "Tom", 1 ) ]) == Just ( "Tom", 1 )

-}
lookup : k -> SeqDict k v -> Maybe ( k, v )
lookup key (SeqDict_elm_builtin root _) =
    case getEntry (FNV.hash key) key root of
        Just (Entry _ _ storedKey value) ->
            Just ( storedKey, value )

        Nothing ->
            Nothing


{-| Returns the entry of `key`, whose hash is `hash`, or `Nothing` when it is absent.
-}
getEntry : Int -> k -> Node k v -> Maybe (Entry k v)
getEntry hash key root =
    case root of
        Branch bitmap slots ->
            getHelp 0 hash key bitmap slots

        Collision h entries ->
            if h == hash then
                collisionFind key entries

            else
                Nothing


{-| Returns the entry of `key` under a branch, given as its bitmap and slots, or `Nothing` when it
is absent. `shift` is the first hash bit of the branch's level.
-}
getHelp : Int -> Int -> k -> Int -> JsArray (Slot k v) -> Maybe (Entry k v)
getHelp shift hash key bitmap slots =
    let
        chunk =
            chunkAt shift hash
    in
    if Bitwise.and bitmap (Bitwise.shiftLeftBy chunk 1) == 0 then
        Nothing

    else
        case JsArray.unsafeGet (Bitmap.index bitmap chunk) slots of
            Data ((Entry h _ k _) as entry) ->
                -- The stored hash first: comparing two keys can cost far more.
                if h == hash && k == key then
                    Just entry

                else
                    Nothing

            Sub (Branch subBitmap subSlots) ->
                getHelp (shift + shiftStep) hash key subBitmap subSlots

            Sub (Collision h entries) ->
                if h == hash then
                    collisionFind key entries

                else
                    Nothing


{-| Returns the entry of `key` in the list of a collision, or `Nothing` when it is absent.
-}
collisionFind : k -> List (Entry k v) -> Maybe (Entry k v)
collisionFind key entries =
    case entries of
        [] ->
            Nothing

        ((Entry _ _ k _) as entry) :: rest ->
            if k == key then
                Just entry

            else
                collisionFind key rest


{-| Returns whether `key` is present.
-}
member : k -> SeqDict k v -> Bool
member key (SeqDict_elm_builtin root _) =
    case getEntry (FNV.hash key) key root of
        Just _ ->
            True

        Nothing ->
            False


{-| Returns the dictionary with a key-value pair added at the end of the order. If an equal key is
present, both that key and its value are replaced, and the pair keeps its place in the order.
-}
insert : k -> v -> SeqDict k v -> SeqDict k v
insert key value (SeqDict_elm_builtin root order) =
    insertWithHash (FNV.hash key) key value root order


{-| Returns the dictionary of root `root` and entries `order` with a key-value pair added, as
`insert` does, given the hash of the key.
-}
insertWithHash : Int -> k -> v -> Node k v -> IntDict k v -> SeqDict k v
insertWithHash hash key value root order =
    case root of
        Branch bitmap slots ->
            let
                ( newBitmap, newSlots, newOrder ) =
                    insertHelp 0 hash key value bitmap slots order
            in
            SeqDict_elm_builtin (Branch newBitmap newSlots) newOrder

        Collision _ _ ->
            -- The root is always a Branch.
            SeqDict_elm_builtin root order


{-| Inserts a key-value pair under a branch, given as its bitmap and slots, whose level starts at
hash bit `shift`. Returns the branch's new bitmap and slots, and the entries in insertion order with
the pair pushed or put in the place of the old one.
-}
insertHelp : Int -> Int -> k -> v -> Int -> JsArray (Slot k v) -> IntDict k v -> ( Int, JsArray (Slot k v), IntDict k v )
insertHelp shift hash key value bitmap slots order =
    let
        chunk =
            chunkAt shift hash

        bit =
            Bitwise.shiftLeftBy chunk 1

        pos =
            Bitmap.index bitmap chunk
    in
    if Bitwise.and bitmap bit == 0 then
        let
            entry =
                Entry hash (Array.length order.array) key value
        in
        ( Bitwise.or bitmap bit, JsArray.unsafeInsert pos (Data entry) slots, intDictPush entry order )

    else
        case JsArray.unsafeGet pos slots of
            Data ((Entry h i k _) as existing) ->
                if h == hash then
                    if k == key then
                        let
                            entry =
                                Entry hash i key value
                        in
                        ( bitmap, JsArray.unsafeSet pos (Data entry) slots, intDictSet entry order )

                    else
                        let
                            entry =
                                Entry hash (Array.length order.array) key value
                        in
                        ( bitmap, JsArray.unsafeSet pos (Sub (Collision hash [ existing, entry ])) slots, intDictPush entry order )

                else
                    let
                        entry =
                            Entry hash (Array.length order.array) key value
                    in
                    ( bitmap, JsArray.unsafeSet pos (Sub (pairNode (shift + shiftStep) existing entry)) slots, intDictPush entry order )

            Sub (Branch subBitmap subSlots) ->
                let
                    ( newSubBitmap, newSubSlots, newOrder ) =
                        insertHelp (shift + shiftStep) hash key value subBitmap subSlots order
                in
                ( bitmap, JsArray.unsafeSet pos (Sub (Branch newSubBitmap newSubSlots)) slots, newOrder )

            Sub (Collision h entries) ->
                if h == hash then
                    let
                        ( newEntries, newOrder ) =
                            collisionInsert hash key value entries order
                    in
                    ( bitmap, JsArray.unsafeSet pos (Sub (Collision h newEntries)) slots, newOrder )

                else
                    let
                        entry =
                            Entry hash (Array.length order.array) key value
                    in
                    ( bitmap, JsArray.unsafeSet pos (Sub (collisionAndEntry (shift + shiftStep) h entries entry)) slots, intDictPush entry order )


{-| Replaces the entry of `key` in a collision list, keeping its index and place, or appends a new
entry. A new entry has the highest index, so the list stays in index order.
-}
collisionInsert : Int -> k -> v -> List (Entry k v) -> IntDict k v -> ( List (Entry k v), IntDict k v )
collisionInsert hash key value entries order =
    case collisionFind key entries of
        Just (Entry _ i _ _) ->
            let
                entry =
                    Entry hash i key value
            in
            ( List.map
                (\((Entry _ j _ _) as other) ->
                    if j == i then
                        entry

                    else
                        other
                )
                entries
            , intDictSet entry order
            )

        Nothing ->
            let
                entry =
                    Entry hash (Array.length order.array) key value
            in
            ( entries ++ [ entry ], intDictPush entry order )


{-| Returns the branch for the level at hash bit `shift` that holds two entries with different
hashes, nested as long as their chunks agree.
-}
pairNode : Int -> Entry k v -> Entry k v -> Node k v
pairNode shift a b =
    let
        ca =
            chunkAt shift (entryHash a)

        cb =
            chunkAt shift (entryHash b)
    in
    if ca == cb then
        Branch (Bitwise.shiftLeftBy ca 1) (JsArray.singleton (Sub (pairNode (shift + shiftStep) a b)))

    else
        twoSlots ca (Data a) cb (Data b)


{-| Returns the branch for the level at hash bit `shift` that holds the collision of hash `h` and an
entry with another hash, nested as long as their chunks agree.
-}
collisionAndEntry : Int -> Int -> List (Entry k v) -> Entry k v -> Node k v
collisionAndEntry shift h entries entry =
    let
        cc =
            chunkAt shift h

        ce =
            chunkAt shift (entryHash entry)
    in
    if cc == ce then
        Branch (Bitwise.shiftLeftBy cc 1) (JsArray.singleton (Sub (collisionAndEntry (shift + shiftStep) h entries entry)))

    else
        twoSlots cc (Sub (Collision h entries)) ce (Data entry)


{-| Returns a branch of two slots, `a` for chunk `ca` and `b` for chunk `cb`. The chunks must
differ.
-}
twoSlots : Int -> Slot k v -> Int -> Slot k v -> Node k v
twoSlots ca a cb b =
    let
        bitmap =
            Bitwise.or (Bitwise.shiftLeftBy ca 1) (Bitwise.shiftLeftBy cb 1)
    in
    if ca < cb then
        Branch bitmap (JsArray.push b (JsArray.singleton a))

    else
        Branch bitmap (JsArray.push a (JsArray.singleton b))


{-| Returns the dictionary with the gaps that removals left in the order array closed, if fewer than
half of the array's places hold an entry, and otherwise the dictionary itself.
-}
rebuildOnOverflow : SeqDict k v -> SeqDict k v
rebuildOnOverflow ((SeqDict_elm_builtin root order) as dict) =
    if (toFloat order.size / toFloat (Array.length order.array)) < 0.5 then
        rebuildWith (\(Entry _ _ _ value) -> Just value) root order

    else
        dict


{-| Returns the dictionary with a key-value pair added, as `insert` does, given the hash of the key.
-}
insertEntry : Int -> k -> v -> SeqDict k v -> SeqDict k v
insertEntry hash key value (SeqDict_elm_builtin root order) =
    insertWithHash hash key value root order


{-| Returns the dictionary without `key`. The other entries keep their order, and an absent key
changes nothing.
-}
remove : k -> SeqDict k v -> SeqDict k v
remove key dict =
    removeWithHash (FNV.hash key) key (rebuildOnOverflow dict)


{-| Returns the dictionary without `key`, given the hash of the key, or the same dictionary, not a
copy, when the key is absent.
-}
removeWithHash : Int -> k -> SeqDict k v -> SeqDict k v
removeWithHash hash key ((SeqDict_elm_builtin root order) as dict) =
    case root of
        Branch bitmap slots ->
            case removeHelp 0 hash key bitmap slots of
                Just ( index, newBitmap, newSlots ) ->
                    SeqDict_elm_builtin (Branch newBitmap newSlots) (intDictRemove index order)

                Nothing ->
                    dict

        Collision _ _ ->
            dict


{-| Removes `key` from under a branch, given as its bitmap and slots, whose level starts at hash bit
`shift`. Returns the index of the removed entry and the branch's new bitmap and slots, or `Nothing`
when the key is absent. If this branch is not the root, the caller passes it through `normalize`.
-}
removeHelp : Int -> Int -> k -> Int -> JsArray (Slot k v) -> Maybe ( Int, Int, JsArray (Slot k v) )
removeHelp shift hash key bitmap slots =
    let
        chunk =
            chunkAt shift hash

        bit =
            Bitwise.shiftLeftBy chunk 1

        pos =
            Bitmap.index bitmap chunk
    in
    if Bitwise.and bitmap bit == 0 then
        Nothing

    else
        case JsArray.unsafeGet pos slots of
            Data (Entry h i k _) ->
                if h == hash && k == key then
                    Just ( i, Bitwise.xor bitmap bit, JsArray.removeIndex pos slots )

                else
                    Nothing

            Sub (Branch subBitmap subSlots) ->
                case removeHelp (shift + shiftStep) hash key subBitmap subSlots of
                    Just ( i, newSubBitmap, newSubSlots ) ->
                        Just ( i, bitmap, JsArray.unsafeSet pos (normalize newSubBitmap newSubSlots) slots )

                    Nothing ->
                        Nothing

            Sub (Collision h entries) ->
                if h == hash then
                    case collisionFind key entries of
                        Just (Entry _ i _ _) ->
                            let
                                rest =
                                    List.filter (\(Entry _ j _ _) -> j /= i) entries
                            in
                            Just ( i, bitmap, JsArray.unsafeSet pos (collisionSlot h rest) slots )

                        Nothing ->
                            Nothing

                else
                    Nothing


{-| Returns the slot for a branch below the root after a removal. If a single `Data` or a single
`Sub (Collision …)` is left in the branch, that is the slot; otherwise the slot holds the branch.
-}
normalize : Int -> JsArray (Slot k v) -> Slot k v
normalize bitmap slots =
    if JsArray.length slots == 1 then
        case JsArray.unsafeGet 0 slots of
            Sub (Branch _ _) ->
                Sub (Branch bitmap slots)

            single ->
                single

    else
        Sub (Branch bitmap slots)


{-| Returns the slot for a collision after a removal: `Data` if one entry is left, and otherwise the
collision.
-}
collisionSlot : Int -> List (Entry k v) -> Slot k v
collisionSlot h entries =
    case entries of
        [ entry ] ->
            Data entry

        _ ->
            Sub (Collision h entries)


{-| Returns the dictionary with the entry of `key` set by a function, which is given the current
value or `Nothing`. A `Just` is inserted, as [`insert`](#insert) does, and `Nothing` removes the
key.
-}
update : k -> (Maybe v -> Maybe v) -> SeqDict k v -> SeqDict k v
update key fn ((SeqDict_elm_builtin root order) as dict) =
    let
        hash =
            FNV.hash key

        current =
            case getEntry hash key root of
                Just (Entry _ _ _ value) ->
                    Just value

                Nothing ->
                    Nothing
    in
    case fn current of
        Nothing ->
            removeWithHash hash key (rebuildOnOverflow dict)

        Just value ->
            insertWithHash hash key value root order


{-| Returns the dictionary with the value of `key` changed by a function, or the same dictionary
when the key is absent. The stored key is replaced by `key`, and the entry keeps its place in the
order.
-}
updateIfExists : k -> (v -> v) -> SeqDict k v -> SeqDict k v
updateIfExists key fn ((SeqDict_elm_builtin root order) as dict) =
    let
        hash =
            FNV.hash key
    in
    case getEntry hash key root of
        Just (Entry _ _ _ value) ->
            insertWithHash hash key (fn value) root order

        Nothing ->
            dict



-- STRUCTURAL REBUILD


{-| Returns a dictionary of the entries for which `pick` gives a `Just`, with that value, in the
same order. `pick` is called once for each entry, in insertion order.

The kept entries are numbered from 0, which leaves no gaps in the order array. The trie is rebuilt
in one pass over the old one (`remapSlots`), without hashing a key.

-}
rebuildWith : (Entry k a -> Maybe b) -> Node k a -> IntDict k a -> SeqDict k b
rebuildWith pick root order =
    let
        ( count, remapRev, keptRev ) =
            Array.foldl
                (\slot ( next, remapAcc, keptAcc ) ->
                    case slot of
                        Just ((Entry hash _ key _) as entry) ->
                            case pick entry of
                                Just value ->
                                    let
                                        kept =
                                            Just (Entry hash next key value)
                                    in
                                    ( next + 1, kept :: remapAcc, kept :: keptAcc )

                                Nothing ->
                                    ( next, Nothing :: remapAcc, keptAcc )

                        Nothing ->
                            ( next, Nothing :: remapAcc, keptAcc )
                )
                ( 0, [], [] )
                order.array
    in
    SeqDict_elm_builtin
        (remapRoot (flatArray (Array.length order.array) (List.reverse remapRev)) root)
        { size = count, array = Array.fromList (List.reverse keptRev) }


{-| Returns the root with each entry replaced by the one that `remap` holds at its old index, or
dropped where that is `Nothing`.
-}
remapRoot : JsArray (Maybe (Entry k b)) -> Node k a -> Node k b
remapRoot remap root =
    case root of
        Branch bitmap slots ->
            let
                ( newBitmap, newSlots ) =
                    remapSlots remap bitmap slots 0 0 0 []
            in
            Branch newBitmap (slotArray newSlots)

        Collision _ _ ->
            emptyRoot


{-| Returns the array of a list of at most 32 slots.
-}
slotArray : List (Slot k v) -> JsArray (Slot k v)
slotArray slots =
    Tuple.first (JsArray.initializeFromList 32 slots)


{-| Returns the bitmap and the slots of a branch after remapping, without the slots in which nothing
remains. It goes through the chunks from `chunk` to 31; `j` is the index of the next slot of the old
branch, and `newBitmap` and `acc` hold the result so far, `acc` in reverse.
-}
remapSlots : JsArray (Maybe (Entry k b)) -> Int -> JsArray (Slot k a) -> Int -> Int -> Int -> List (Slot k b) -> ( Int, List (Slot k b) )
remapSlots remap bitmap slots chunk j newBitmap acc =
    if chunk > 31 then
        ( newBitmap, List.reverse acc )

    else
        let
            bit =
                Bitwise.shiftLeftBy chunk 1
        in
        if Bitwise.and bitmap bit == 0 then
            remapSlots remap bitmap slots (chunk + 1) j newBitmap acc

        else
            case remapSlot remap (JsArray.unsafeGet j slots) of
                Sub (Branch 0 _) ->
                    -- This is `gone`: nothing remains of the slot.
                    remapSlots remap bitmap slots (chunk + 1) (j + 1) newBitmap acc

                slot ->
                    remapSlots remap bitmap slots (chunk + 1) (j + 1) (Bitwise.or newBitmap bit) (slot :: acc)


{-| Returns a slot below the root after remapping, or `gone` when nothing in it remains. A branch
left with a single `Data` or a single `Sub (Collision …)` is replaced by that slot, and a collision
left with one entry becomes `Data`.

The result is not a `Maybe (Slot k b)`, because a `Maybe` of a `Slot` can keep the compiler from
choosing the representation of `Slot` in which a slot needs no object of its own.

-}
remapSlot : JsArray (Maybe (Entry k b)) -> Slot k a -> Slot k b
remapSlot remap slot =
    case slot of
        Data entry ->
            case remapEntry remap entry of
                Just kept ->
                    Data kept

                Nothing ->
                    gone

        Sub (Branch bitmap slots) ->
            case remapSlots remap bitmap slots 0 0 0 [] of
                ( _, [] ) ->
                    gone

                ( _, [ (Data _) as single ] ) ->
                    single

                ( _, [ (Sub (Collision _ _)) as single ] ) ->
                    single

                ( newBitmap, newSlots ) ->
                    Sub (Branch newBitmap (slotArray newSlots))

        Sub (Collision h entries) ->
            case List.filterMap (remapEntry remap) entries of
                [] ->
                    gone

                [ entry ] ->
                    Data entry

                kept ->
                    Sub (Collision h kept)


{-| The slot `remapSlot` gives when nothing remains: an empty branch, which no trie has below its
root.
-}
gone : Slot k v
gone =
    Sub emptyRoot


{-| Returns what `remap` holds at an entry's index.
-}
remapEntry : JsArray (Maybe (Entry k b)) -> Entry k a -> Maybe (Entry k b)
remapEntry remap (Entry _ index _ _) =
    JsArray.unsafeGet index remap


{-| Returns the array of a list whose length is `length`. Reading an element of it walks no tree.
-}
flatArray : Int -> List a -> JsArray a
flatArray length list =
    Tuple.first (JsArray.initializeFromList length list)

-- LISTS


{-| Creates a dictionary from a list of key-value pairs, inserted in the order of the list. When a
key occurs more than once, it has the place of the first occurrence and the value of the last.
-}
fromList : List ( k, v ) -> SeqDict k v
fromList list =
    List.foldl (\( key, value ) acc -> insert key value acc) empty list


{-| Returns the key-value pairs in insertion order.
-}
toList : SeqDict k v -> List ( k, v )
toList (SeqDict_elm_builtin _ order) =
    intDictFoldr (\(Entry _ _ key value) acc -> ( key, value ) :: acc) [] order


{-| Returns the keys in insertion order.

    keys (fromList [ ( 0, "Alice" ), ( 1, "Bob" ) ]) == [ 0, 1 ]

-}
keys : SeqDict k v -> List k
keys (SeqDict_elm_builtin _ order) =
    intDictFoldr (\(Entry _ _ key _) acc -> key :: acc) [] order


{-| Returns the values in the insertion order of their keys.

    values (fromList [ ( 0, "Alice" ), ( 1, "Bob" ) ]) == [ "Alice", "Bob" ]

-}
values : SeqDict k v -> List v
values (SeqDict_elm_builtin _ order) =
    intDictFoldr (\(Entry _ _ _ value) acc -> value :: acc) [] order



-- TRANSFORM


{-| Folds over the key-value pairs in insertion order.
-}
foldl : (k -> v -> b -> b) -> b -> SeqDict k v -> b
foldl fn acc (SeqDict_elm_builtin _ order) =
    intDictFoldl (\(Entry _ _ key value) acc2 -> fn key value acc2) acc order


{-| Folds over the key-value pairs in reverse insertion order, from the last to the first.
-}
foldr : (k -> v -> b -> b) -> b -> SeqDict k v -> b
foldr fn acc (SeqDict_elm_builtin _ order) =
    intDictFoldr (\(Entry _ _ key value) acc2 -> fn key value acc2) acc order


{-| Returns the dictionary with each value replaced by the result of a function of the key and the
value. The function is called once for each entry, in insertion order.
-}
map : (k -> a -> b) -> SeqDict k a -> SeqDict k b
map fn (SeqDict_elm_builtin root order) =
    let
        newArray =
            Array.map (Maybe.map (\(Entry hash i key value) -> Entry hash i key (fn key value))) order.array
    in
    SeqDict_elm_builtin (remapTrie (flatArray (Array.length newArray) (Array.toList newArray)) gone root) { size = order.size, array = newArray }


{-| Returns a copy of the trie `root` with each entry replaced by the one at its index in
`newArray`. `probe` is a slot of the result's type that holds a node; its contents are not used
(`SeqDictTrie.remap`).
-}
remapTrie : JsArray (Maybe (Entry k b)) -> Slot k b -> Node k a -> Node k b
remapTrie newArray probe root =
    SeqDictTrie.remap newArray probe root


{-| Returns the dictionary of the key-value pairs that satisfy a predicate, in the same order.
-}
filter : (k -> v -> Bool) -> SeqDict k v -> SeqDict k v
filter predicate (SeqDict_elm_builtin root order) =
    rebuildWith
        (\(Entry _ _ key value) ->
            if predicate key value then
                Just value

            else
                Nothing
        )
        root
        order


{-| Returns the dictionary of the keys for which a function gives a `Just`, with the values it
gives, in the same order.
-}
filterMap : (k -> v -> Maybe v2) -> SeqDict k v -> SeqDict k v2
filterMap mapFunc (SeqDict_elm_builtin root order) =
    rebuildWith (\(Entry _ _ key value) -> mapFunc key value) root order


{-| Splits a dictionary by a predicate: the first result has the key-value pairs that satisfy it and
the second has the rest, both in the same order as before.
-}
partition : (k -> v -> Bool) -> SeqDict k v -> ( SeqDict k v, SeqDict k v )
partition predicate (SeqDict_elm_builtin root order) =
    let
        -- Computed first, so that the predicate is called once for each entry, not twice.
        flags =
            Array.map (Maybe.map (\(Entry _ _ key value) -> predicate key value)) order.array

        side want (Entry _ index _ value) =
            if Array.get index flags == Just (Just want) then
                Just value

            else
                Nothing
    in
    ( rebuildWith (side True) root order, rebuildWith (side False) root order )


-- COMBINE


{-| Combines two dictionaries. For a key in both, the key and the value of the first are kept.

The entries of the second dictionary come first in the result, in their order, and then those whose
keys only the first has.

-}
union : SeqDict k v -> SeqDict k v -> SeqDict k v
union (SeqDict_elm_builtin _ t1Order) t2 =
    intDictFoldl (\(Entry hash _ key value) acc -> insertEntry hash key value acc) t2 t1Order


{-| The size ratio of the two dictionaries from which `diff` removes the keys one at a time. If the
first is less than this many times as large as the second, `diff` rebuilds the result in one pass.
-}
bulkRatio : Int
bulkRatio =
    8


{-| Returns the key-value pairs of the first dictionary whose keys are also in the second, in the
order of the first.
-}
intersect : SeqDict k v -> SeqDict k v1 -> SeqDict k v
intersect (SeqDict_elm_builtin t1Root t1Order) (SeqDict_elm_builtin t2Root _) =
    rebuildWith
        (\(Entry hash _ key value) ->
            case getEntry hash key t2Root of
                Just _ ->
                    Just value

                Nothing ->
                    Nothing
        )
        t1Root
        t1Order


{-| Returns whether two dictionaries have the same keys with equal values, whatever the insertion
order. `==` also compares the order.

    dict1 = SeqDict.fromList [ ( "A", 1 ), ( "B", 2 ) ]
    dict2 = SeqDict.fromList [ ( "B", 2 ), ( "A", 1 ) ]

    SeqDict.unorderedEquals dict1 dict2 -- True
    dict1 == dict2 -- False

-}
unorderedEquals : SeqDict k v -> SeqDict k v -> Bool
unorderedEquals ((SeqDict_elm_builtin root1 _) as dict1) ((SeqDict_elm_builtin _ order2) as dict2) =
    if size dict1 == size dict2 then
        arrayAll
            (\slot ->
                case slot of
                    Just (Entry hash _ key value) ->
                        case getEntry hash key root1 of
                            Just (Entry _ _ _ value1) ->
                                value1 == value

                            Nothing ->
                                False

                    Nothing ->
                        True
            )
            order2.array

    else
        False


{-| Returns whether all elements of an array satisfy a predicate, trying them from the last to the
first.
-}
arrayAll : (a -> Bool) -> Array a -> Bool
arrayAll func array =
    arrayAllHelp (Array.length array - 1) func array


{-| Returns whether the elements from `index` down to the first satisfy a predicate. An index
outside the array ends the walk with `True`.
-}
arrayAllHelp : Int -> (a -> Bool) -> Array a -> Bool
arrayAllHelp index func array =
    case Array.get index array of
        Just item ->
            if func item then
                arrayAllHelp (index - 1) func array

            else
                False

        Nothing ->
            True


{-| Returns the key-value pairs of the first dictionary whose keys are not in the second, in the
order of the first.
-}
diff : SeqDict k v -> SeqDict k v1 -> SeqDict k v
diff ((SeqDict_elm_builtin t1Root t1Order) as t1) (SeqDict_elm_builtin t2Root t2Order) =
    if t2Order.size * bulkRatio <= t1Order.size then
        intDictFoldl (\(Entry hash _ key _) acc -> removeWithHash hash key (rebuildOnOverflow acc)) t1 t2Order

    else
        rebuildWith
            (\(Entry hash _ key value) ->
                case getEntry hash key t2Root of
                    Just _ ->
                        Nothing

                    Nothing ->
                        Just value
            )
            t1Root
            t1Order


{-| Folds over the keys of two dictionaries, with one function for a key that is only in the left
dictionary, one for a key in both, and one for a key only in the right.

The keys of the left dictionary come first, in its insertion order, and then the keys that only the
right one has, in its order. For a key in both, the function is given the left dictionary's key.

-}
merge :
    (k -> a -> result -> result)
    -> (k -> a -> b -> result -> result)
    -> (k -> b -> result -> result)
    -> SeqDict k a
    -> SeqDict k b
    -> result
    -> result
merge leftStep bothStep rightStep (SeqDict_elm_builtin _ leftOrder) rightDict initialResult =
    let
        ( acc2, SeqDict_elm_builtin _ rightOrder ) =
            intDictFoldl
                (\(Entry hash _ key value) ( acc, (SeqDict_elm_builtin rightRoot _) as right ) ->
                    case getEntry hash key rightRoot of
                        Just (Entry _ _ _ value2) ->
                            ( bothStep key value value2 acc, removeWithHash hash key right )

                        Nothing ->
                            ( leftStep key value acc, right )
                )
                ( initialResult, rightDict )
                leftOrder
    in
    intDictFoldl (\(Entry _ _ key value) acc -> rightStep key value acc) acc2 rightOrder


{-| The entries of a dictionary in insertion order, in what this module calls the order array.

The index in an `Entry` is its place in `array`. A removed entry leaves a `Nothing` there, a gap,
and `size` counts the entries without the gaps.

-}
type alias IntDict k v =
    { size : Int
    , array : Array (Maybe (Entry k v))
    }


{-| An order array with no entries.
-}
intDictEmpty : IntDict k v
intDictEmpty =
    { size = 0
    , array = Array.empty
    }


{-| Adds an entry at the end. Its index must be the length of the array, which nothing checks.
-}
intDictPush : Entry k v -> IntDict k v -> IntDict k v
intDictPush entry dict =
    { size = dict.size + 1
    , array = Array.push (Just entry) dict.array
    }


{-| Replaces the entry at the new entry's own index.
-}
intDictSet : Entry k v -> IntDict k v -> IntDict k v
intDictSet ((Entry _ index _ _) as entry) dict =
    { size = dict.size
    , array = Array.set index (Just entry) dict.array
    }


{-| Removes the entry at an index, leaving a gap. There must be an entry at that index.
-}
intDictRemove : Int -> IntDict k v -> IntDict k v
intDictRemove index dict =
    { size = dict.size - 1
    , array = Array.set index Nothing dict.array
    }


{-| Folds over the entries in insertion order.
-}
intDictFoldl : (Entry k v -> acc -> acc) -> acc -> IntDict k v -> acc
intDictFoldl func baseCase dict =
    Array.foldl
        (\maybe acc ->
            case maybe of
                Just entry ->
                    func entry acc

                Nothing ->
                    acc
        )
        baseCase
        dict.array


{-| Folds over the entries in reverse insertion order.
-}
intDictFoldr : (Entry k v -> acc -> acc) -> acc -> IntDict k v -> acc
intDictFoldr func baseCase dict =
    Array.foldr
        (\maybe acc ->
            case maybe of
                Just entry ->
                    func entry acc

                Nothing ->
                    acc
        )
        baseCase
        dict.array
