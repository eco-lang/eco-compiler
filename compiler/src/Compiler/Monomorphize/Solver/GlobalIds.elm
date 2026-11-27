module Compiler.Monomorphize.Solver.GlobalIds exposing
    ( GlobalIds
    , empty, fromSorted
    , idOf, globalAt, size
    , mint
    )

{-| Dense integer ids for the globals of one solver run, so that the run's
per-global tables can be `Array`s indexed by id instead of maps keyed by a
global or by its comparable String.

An id is a global's position in `globals`. `fromSorted` numbers a list of
globals from 0 in list order; the solver seeds it with the program's globals in
sorted order (`TOpt.toComparableGlobal`), so a seeded global's id is its rank in
that order, the same on both backends. `mint` gives a global not yet numbered
the next id.

Ids live in memory for one run only. They are never written to an artifact and
must never reach the compiler's output: a `TOpt.Global` does not carry its id,
and a table indexed by id is read by id, never emitted in id order.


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


{-| The numbered globals. `byGlobal` maps each global to its id and `globals`
holds the global at the index of each id, so the ids are exactly
`0 .. Array.length globals - 1`.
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
of its first occurrence, so the ids stay dense.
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


{-| How many globals are numbered: one more than the largest id.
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
