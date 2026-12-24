module Kv exposing
    ( Kv
    , empty, singleton, insert, update, remove
    , get, member, isEmpty, size
    , foldUnordered, map, fromList
    )

{-| A table used only for lookups need not remember an order of its entries. This module
is a dictionary for that use: unlike `SeqDict`, it does not keep its entries in the order they were
added, and unlike elm/core's `Dict`, it does not need keys that are `comparable`.

A key can be any value that `==` can compare. A key is found by its hash, the one
[`Hash.Hashed`](Hash#Hashed) stores, and `==` then settles whether two keys with the same hash are
equal. Hashing walks into the key, but seldom has to walk a `Hashed` inside it again, so wrapping a
large part of a key can save time.

`foldUnordered` visits the entries in no particular order. The order depends on the keys' hashes,
whose numbers depend on the kernel that computes them, so a result must not depend on it. Use
`SeqDict` for insertion order and `Dict` for sorted order.

`==` on two `Kv`s compares how they are stored, so two with the same entries can be unequal.
`Debug.toString` of a `Kv` shows its internal structure.


# Dictionary

@docs Kv


# Build

@docs empty, singleton, insert, update, remove


# Query

@docs get, member, isEmpty, size


# Transform

@docs foldUnordered, map, fromList

-}

import Bitmap
import Bitwise
import FNV
import JsArray exposing (JsArray)


{-| A dictionary from keys `k` to values `v`, in which no two keys are equal by `==`.
-}
type Kv k v
    = Kv Int (Node k v)


{-| One key-value pair and the key's hash.
-}
type Entry k v
    = Entry Int k v


{-| A node of the hash trie, the tree that finds an entry by the hash of its key. Each level of the
tree goes by the next 5 bits of the hash, called a _chunk_, starting from the lowest. A dictionary
is its number of entries and a root node, which is a `Branch`.

A `Branch` holds a 32-bit bitmap of the chunks present at its level and one slot for each of them,
in bit order (`Bitmap.index` finds a slot).

A `Collision` holds two or more entries whose hashes are equal, and that hash.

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


{-| Returns the 5 bits of `hash` that start at bit `shift`, as a number from 0 to 31.
-}
chunkAt : Int -> Int -> Int
chunkAt shift hash =
    Bitwise.and 31 (Bitwise.shiftRightZfBy shift hash)


{-| Returns the stored hash of an entry's key.
-}
entryHash : Entry k v -> Int
entryHash (Entry hash _ _) =
    hash


{-| A dictionary with no entries.
-}
empty : Kv k v
empty =
    Kv 0 (Branch 0 JsArray.empty)


{-| Creates a dictionary of one key-value pair.
-}
singleton : k -> v -> Kv k v
singleton key value =
    insert key value empty


{-| Returns whether the dictionary has no entries.
-}
isEmpty : Kv k v -> Bool
isEmpty (Kv n _) =
    n == 0


{-| Returns the number of entries, without walking the dictionary.
-}
size : Kv k v -> Int
size (Kv n _) =
    n


{-| Returns the value of `key`, or `Nothing` when it is absent.
-}
get : k -> Kv k v -> Maybe v
get key (Kv _ root) =
    case getEntry (FNV.hash key) key root of
        Just (Entry _ _ value) ->
            Just value

        Nothing ->
            Nothing


{-| Returns whether `key` is present.
-}
member : k -> Kv k v -> Bool
member key (Kv _ root) =
    case getEntry (FNV.hash key) key root of
        Just _ ->
            True

        Nothing ->
            False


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
            Data ((Entry h k _) as entry) ->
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

        ((Entry _ k _) as entry) :: rest ->
            if k == key then
                Just entry

            else
                collisionFind key rest


{-| Returns the dictionary with a key-value pair added. If an equal key is present, both that key
and its value are replaced.
-}
insert : k -> v -> Kv k v -> Kv k v
insert key value (Kv n root) =
    insertWithHash (FNV.hash key) key value n root


{-| Returns the dictionary of `n` entries and root `root` with a key-value pair added, as `insert`
does, given the hash of the key.
-}
insertWithHash : Int -> k -> v -> Int -> Node k v -> Kv k v
insertWithHash hash key value n root =
    case root of
        Branch bitmap slots ->
            let
                ( added, newBitmap, newSlots ) =
                    insertHelp 0 (Entry hash key value) bitmap slots
            in
            if added then
                Kv (n + 1) (Branch newBitmap newSlots)

            else
                Kv n (Branch newBitmap newSlots)

        Collision _ _ ->
            -- The root is always a Branch.
            Kv n root


{-| Inserts `entry` under a branch, given as its bitmap and slots, whose level starts at hash bit
`shift`. Returns whether the key is new, and the branch's new bitmap and slots.
-}
insertHelp : Int -> Entry k v -> Int -> JsArray (Slot k v) -> ( Bool, Int, JsArray (Slot k v) )
insertHelp shift ((Entry hash key _) as entry) bitmap slots =
    let
        chunk =
            chunkAt shift hash

        bit =
            Bitwise.shiftLeftBy chunk 1

        pos =
            Bitmap.index bitmap chunk
    in
    if Bitwise.and bitmap bit == 0 then
        ( True, Bitwise.or bitmap bit, JsArray.unsafeInsert pos (Data entry) slots )

    else
        case JsArray.unsafeGet pos slots of
            Data ((Entry h k _) as existing) ->
                if h == hash then
                    if k == key then
                        ( False, bitmap, JsArray.unsafeSet pos (Data entry) slots )

                    else
                        ( True, bitmap, JsArray.unsafeSet pos (Sub (Collision hash [ existing, entry ])) slots )

                else
                    ( True, bitmap, JsArray.unsafeSet pos (Sub (pairNode (shift + shiftStep) existing entry)) slots )

            Sub (Branch subBitmap subSlots) ->
                let
                    ( added, newSubBitmap, newSubSlots ) =
                        insertHelp (shift + shiftStep) entry subBitmap subSlots
                in
                ( added, bitmap, JsArray.unsafeSet pos (Sub (Branch newSubBitmap newSubSlots)) slots )

            Sub (Collision h entries) ->
                if h == hash then
                    let
                        ( added, newEntries ) =
                            collisionInsert entry entries
                    in
                    ( added, bitmap, JsArray.unsafeSet pos (Sub (Collision h newEntries)) slots )

                else
                    ( True, bitmap, JsArray.unsafeSet pos (Sub (collisionAndEntry (shift + shiftStep) h entries entry)) slots )


{-| Replaces the entry of `entry`'s key in a collision list, or appends `entry`. Returns whether the
key is new.
-}
collisionInsert : Entry k v -> List (Entry k v) -> ( Bool, List (Entry k v) )
collisionInsert ((Entry _ key _) as entry) entries =
    case collisionFind key entries of
        Just _ ->
            ( False
            , List.map
                (\((Entry _ k _) as other) ->
                    if k == key then
                        entry

                    else
                        other
                )
                entries
            )

        Nothing ->
            ( True, entries ++ [ entry ] )


{-| Builds a branch at `shift` holding two entries with different hashes, nested while their
chunks agree.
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


{-| Builds a branch at `shift` holding the collision of hash `h` and an entry with another hash,
nested while their chunks agree.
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


{-| Builds a branch of two slots, `a` for chunk `ca` and `b` for chunk `cb`. The chunks must differ.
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


{-| Returns the dictionary without `key`. If the key is absent, the result is the dictionary itself,
with nothing copied.
-}
remove : k -> Kv k v -> Kv k v
remove key dict =
    removeWithHash (FNV.hash key) key dict


{-| Returns the dictionary without `key`, as `remove` does, given the hash of the key.
-}
removeWithHash : Int -> k -> Kv k v -> Kv k v
removeWithHash hash key ((Kv n root) as dict) =
    case root of
        Branch bitmap slots ->
            case removeHelp 0 hash key bitmap slots of
                Just ( newBitmap, newSlots ) ->
                    Kv (n - 1) (Branch newBitmap newSlots)

                Nothing ->
                    dict

        Collision _ _ ->
            dict


{-| Returns the new bitmap and slots of a branch after removing `key`, or `Nothing` when the key is
absent. The branches below it on the way to the key are put back in the form that `Node` describes.
-}
removeHelp : Int -> Int -> k -> Int -> JsArray (Slot k v) -> Maybe ( Int, JsArray (Slot k v) )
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
            Data (Entry h k _) ->
                if h == hash && k == key then
                    Just ( Bitwise.xor bitmap bit, JsArray.removeIndex pos slots )

                else
                    Nothing

            Sub (Branch subBitmap subSlots) ->
                case removeHelp (shift + shiftStep) hash key subBitmap subSlots of
                    Just ( newSubBitmap, newSubSlots ) ->
                        Just ( bitmap, JsArray.unsafeSet pos (normalize newSubBitmap newSubSlots) slots )

                    Nothing ->
                        Nothing

            Sub (Collision h entries) ->
                if h == hash then
                    case collisionFind key entries of
                        Just _ ->
                            Just ( bitmap, JsArray.unsafeSet pos (collisionSlot h (List.filter (\(Entry _ k _) -> k /= key) entries)) slots )

                        Nothing ->
                            Nothing

                else
                    Nothing


{-| Returns the slot for a branch below the root after a removal: a branch left with a
single `Data` or a single `Sub (Collision …)` is replaced by that slot.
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


{-| Returns the slot for a collision after a removal: if one entry is left, a `Data`.
-}
collisionSlot : Int -> List (Entry k v) -> Slot k v
collisionSlot h entries =
    case entries of
        [ entry ] ->
            Data entry

        _ ->
            Sub (Collision h entries)


{-| Returns the dictionary with the value of `key` changed by a function. The function is given the
current value, or `Nothing` if the key is absent. If it returns a value, the pair is inserted as
`insert` does; if it returns `Nothing`, the key is removed. The key is hashed once.
-}
update : k -> (Maybe v -> Maybe v) -> Kv k v -> Kv k v
update key fn ((Kv n root) as dict) =
    let
        hash =
            FNV.hash key

        current =
            case getEntry hash key root of
                Just (Entry _ _ value) ->
                    Just value

                Nothing ->
                    Nothing
    in
    case fn current of
        Nothing ->
            case current of
                Nothing ->
                    dict

                Just _ ->
                    removeWithHash hash key dict

        Just value ->
            insertWithHash hash key value n root


{-| Reduces the entries to one value, visiting each once in no particular order. The order can
differ between two dictionaries with the same entries, so the result must not depend on it.
-}
foldUnordered : (k -> v -> b -> b) -> b -> Kv k v -> b
foldUnordered func acc (Kv _ root) =
    foldNode func acc root


{-| Reduces the entries under a node to one value.
-}
foldNode : (k -> v -> b -> b) -> b -> Node k v -> b
foldNode func acc node =
    case node of
        Branch _ slots ->
            JsArray.foldl
                (\slot a ->
                    case slot of
                        Data (Entry _ k v) ->
                            func k v a

                        Sub sub ->
                            foldNode func a sub
                )
                acc
                slots

        Collision _ entries ->
            List.foldl (\(Entry _ k v) a -> func k v a) acc entries


{-| Returns the dictionary with each value replaced by the result of applying a function to its key
and the value. The keys stay as they are, so nothing is hashed.
-}
map : (k -> a -> b) -> Kv k a -> Kv k b
map func (Kv n root) =
    Kv n (mapNode func root)


{-| Returns a copy of a node with the function applied to each entry under it.
-}
mapNode : (k -> a -> b) -> Node k a -> Node k b
mapNode func node =
    case node of
        Branch bitmap slots ->
            Branch bitmap
                (JsArray.map
                    (\slot ->
                        case slot of
                            Data (Entry h k v) ->
                                Data (Entry h k (func k v))

                            Sub sub ->
                                Sub (mapNode func sub)
                    )
                    slots
                )

        Collision h entries ->
            Collision h (List.map (\(Entry eh k v) -> Entry eh k (func k v)) entries)


{-| Creates a dictionary of the pairs in a list. A later pair replaces an earlier one with an equal
key.
-}
fromList : List ( k, v ) -> Kv k v
fromList pairs =
    List.foldl (\( k, v ) acc -> insert k v acc) empty pairs
