module Compiler.Monomorphize.Solver.GlobalIds exposing
    ( GlobalIds
    , empty, fromSorted
    , idOf, globalAt, size
    , mint
    )

{-| The solver keeps tables with an entry per global, and this module numbers the
globals so that such a table can be an `Array` indexed by number instead of a map
keyed by the global.

The number is the global's _id_. Ids are dense: they count up from 0 without gaps,
in the order in which globals are first numbered. `fromSorted` numbers a list of
globals, and `mint` gives a global not yet numbered the next id.

An id therefore depends on the order of numbering: two `GlobalIds` built apart can
give one global different ids. Code that lets an id decide something in the
compiler's output makes the output depend on that order.


# Ids

@docs GlobalIds


# Build

@docs empty, fromSorted


# Query

@docs idOf, globalAt, size


# Mint

@docs mint

-}

import Array exposing (Array)
import Compiler.IR.Mono as Mono
import Kv exposing (Kv)


{-| The numbered globals. `byGlobal` maps a global to its id, and `globals` holds
at each id's index the global with that id.

The two fields must agree, which the functions here see to and the type does not
enforce.

-}
type alias GlobalIds =
    { byGlobal : Kv Mono.Global Int
    , globals : Array Mono.Global
    }


{-| No numbered globals; the first id minted is 0.
-}
empty : GlobalIds
empty =
    { byGlobal = Kv.empty, globals = Array.empty }


{-| Numbers `globals` from 0 in list order. A global listed again keeps the id
of its first occurrence and uses up no other.

The list is neither sorted nor checked here. If it is sorted, the ids follow
sorted order.

-}
fromSorted : List Mono.Global -> GlobalIds
fromSorted globals =
    List.foldl (\g acc -> Tuple.second (mint g acc)) empty globals


{-| Returns the id of `global`, or `Nothing` when it has none yet.
-}
idOf : Mono.Global -> GlobalIds -> Maybe Int
idOf global ids =
    Kv.get global ids.byGlobal


{-| Returns the global numbered `id`, or `Nothing` when no global has it.
-}
globalAt : Int -> GlobalIds -> Maybe Mono.Global
globalAt id ids =
    Array.get id ids.globals


{-| Returns how many globals are numbered, which is also the next id `mint` will
give.
-}
size : GlobalIds -> Int
size ids =
    Array.length ids.globals


{-| Returns the id of `global`, numbering it with the next id first when it has
none. Minting a global that already has an id returns that id and `ids`
unchanged.
-}
mint : Mono.Global -> GlobalIds -> ( Int, GlobalIds )
mint global ids =
    case Kv.get global ids.byGlobal of
        Just id ->
            ( id, ids )

        Nothing ->
            let
                id =
                    Array.length ids.globals
            in
            ( id, { byGlobal = Kv.insert global id ids.byGlobal, globals = Array.push global ids.globals } )
