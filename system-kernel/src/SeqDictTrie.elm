module SeqDictTrie exposing (remap)

{-| Changing every value of a `SeqDict` leaves the shape of its hash trie as it is, so the trie can
be copied with new entries put in place of the old ones, without hashing a key. This module gives
access to a kernel function that makes that copy in one call.

A trie is made of nodes. A _slot_ is one place in a branch, the common kind of node, and holds
either an entry or a node one level down. An entry carries its _order index_, the index of its place
in the dictionary's order array, which holds the entries in insertion order. The types of all these
are `SeqDict`'s, and the signature here leaves them open.

@docs remap

-}

import Eco.Kernel.SeqDictTrie
import JsArray exposing (JsArray)


{-| Returns a copy of a trie with its entries replaced: `remap flat probe root` has the shape of
`root`, and in place of each entry the one that `flat` holds at that entry's order index.

`flat` must hold a `Just` at the order index of every entry in the trie. The signature cannot say
so, and what happens otherwise depends on the kernel: it can be a broken trie or the end of the
program.

`probe` must be a slot of the result's type that holds a node, not an entry. Its contents are not
used. A kernel that can represent a slot in more than one way takes the representation from it.

-}
remap : JsArray (Maybe entryB) -> slotB -> nodeA -> nodeB
remap =
    Eco.Kernel.SeqDictTrie.remap
