module Compiler.IR.Mono.Intern exposing
    ( Intern, empty, disabled, readOnly, size, entries
    , hashCons, hashConsDeep, widenSets
    )

{-| Monomorphization builds the same `MonoType` structures over and over, and
this module lets structurally identical types share one object.

The technique is hash-consing. A table holds one object for each distinct
composite structure it has seen, its canonical copy. Code that builds a type
offers it to `hashCons`, which looks the structure up and hands back the
canonical copy if there is one. Two benefits follow. The runtime's `==` returns
at once for two references to the same object, so comparing canonical types is
cheap. And the heap holds one copy of each repeated structure instead of one
per construction.

Canonicalisation is by exact structure, `==`, never by comparable-key equality
(`Mono.eqKeySpec`, `Mono.eqKeyLayout`). The key equalities deliberately merge
structures that differ: an `MVar _ CNumber` keys as `MInt`, and variable ids
are erased. Sharing by key would hand back a type that keys the same but has a
different shape. So two types whose only difference is an arrow labelled
`LTop` in one and `LVar` in the other are two entries. The tables are `Kv`s
keyed by the type as a `Hashed` (`Mono.hashChild`): a composite built by its smart
constructor already carries its hash in a slot, so a probe reads the slot instead
of walking the type, and a match is decided by the hash and then `==`.

Only composites are canonicalised: `MList`, `MTuple`, `MRecord`, `MCustom` and
`MFunction`. Leaves and `MVar`s pass through unchanged. `hashCons` looks only
at the top node, so a whole type is shared only when it is built bottom-up,
each child consed before its parent.

A table is in one of three modes. A live table, from `empty`, looks structures
up and registers new ones. A read-only view, from `readOnly`, looks up but
never registers, for a traversal that cannot hand an updated table back. A
disabled table, `disabled`, does neither. Sharing is never needed for
correctness, so every mode gives correct types and differs only in how much
is shared.

The table also memoises `widenSets`, the table-threading form of
`Mono.widenSets`, on a live table only.

@docs Intern, empty, disabled, readOnly, size, entries
@docs hashCons, hashConsDeep, widenSets

-}

import Compiler.IR.Mono as Mono exposing (MonoType)
import Dict
import Hash exposing (Hashed)
import Kv exposing (Kv)


{-| A hash-consing table, in one of three modes, together with the memo of
`widenSets` results.

`Intern` is a live table. It answers a lookup with the canonical copy and
registers a structure it has not seen, so `hashCons` can return a grown table.
Only a live table memoises `widenSets`.

`ReadOnly` is a view of a live table's contents. It answers a lookup the same
way but registers nothing, and it is always returned unchanged. A traversal
given one can therefore discard the table it gets back.

`Disabled` holds nothing and shares nothing: `hashCons` returns its input. It
is for a traversal with no table to use, and costs nothing per node.

-}
type Intern
    = Intern (Kv (Hashed MonoType) MonoType) (Kv (Hashed MonoType) MonoType)
    | ReadOnly (Kv (Hashed MonoType) MonoType) (Kv (Hashed MonoType) MonoType)
    | Disabled


{-| An empty live table.
-}
empty : Intern
empty =
    Intern Kv.empty Kv.empty


{-| A table that shares nothing: `hashCons` returns its input, and `widenSets`
widens without memoising.
-}
disabled : Intern
disabled =
    Disabled


{-| Returns a read-only view of a table, for a traversal that has a table to
read but cannot hand an updated one back.

With the view, `hashCons` returns the stored copy of a structure the table
already holds, and the type as given for one it does not, without registering
it. `hashCons` and `widenSets` always return the view unchanged, so there is
nothing to write back. A view of a read-only view is the same view, and a view
of `disabled` is still disabled.

-}
readOnly : Intern -> Intern
readOnly intern =
    case intern of
        Intern m w ->
            ReadOnly m w

        ReadOnly _ _ ->
            intern

        Disabled ->
            intern


{-| Returns the number of distinct structures the table holds canonical copies
of. It does not count the `widenSets` memo; `entries` does.

Test hook: no production code calls it. `MonoComparableKeyEncodingTest` audits
the table through it.

-}
size : Intern -> Int
size intern =
    case intern of
        Intern m _ ->
            Kv.size m

        ReadOnly m _ ->
            Kv.size m

        Disabled ->
            0


{-| Returns the canonical copy of a type and the table to carry on with.

On a live table, a composite already held comes back as its stored copy, and
one not held is registered and comes back as given. On a read-only view a
composite not held also comes back as given, but is not registered. A leaf or
`MVar`, or any type given a disabled table, comes back as given.

Only the top node is looked up. Its children are compared with `==`, which is
fast when they are already canonical, so a type should be consed bottom-up.

-}
hashCons : MonoType -> Intern -> ( MonoType, Intern )
hashCons mt intern =
    case intern of
        Disabled ->
            ( mt, intern )

        Intern m w ->
            case mt of
                Mono.MList _ ->
                    probe mt m w intern

                Mono.MTuple _ ->
                    probe mt m w intern

                Mono.MRecord _ ->
                    probe mt m w intern

                Mono.MCustom _ _ _ ->
                    probe mt m w intern

                Mono.MFunction _ _ _ ->
                    probe mt m w intern

                _ ->
                    -- Leaves and `MVar` are never registered.
                    ( mt, intern )

        ReadOnly m _ ->
            case mt of
                Mono.MList _ ->
                    probeRO mt m intern

                Mono.MTuple _ ->
                    probeRO mt m intern

                Mono.MRecord _ ->
                    probeRO mt m intern

                Mono.MCustom _ _ _ ->
                    probeRO mt m intern

                Mono.MFunction _ _ _ ->
                    probeRO mt m intern

                _ ->
                    ( mt, intern )


{-| Looks a composite up in a live table's maps `m` and `w`, returning the stored
copy and `intern` unchanged on a hit, or the type and a table with it
registered on a miss.

`intern` is the table `m` and `w` came from, passed so that a hit returns it
as it is instead of building a new wrapper.

-}
probe : MonoType -> Kv (Hashed MonoType) MonoType -> Kv (Hashed MonoType) MonoType -> Intern -> ( MonoType, Intern )
probe mt m w intern =
    let
        key =
            Mono.hashChild mt
    in
    case Kv.get key m of
        Just canonical ->
            ( canonical, intern )

        Nothing ->
            ( mt, Intern (Kv.insert key mt m) w )


{-| Looks a composite up in a read-only view's map `m`, returning the stored copy
on a hit and the type as given on a miss. `intern` is returned unchanged
either way.
-}
probeRO : MonoType -> Kv (Hashed MonoType) MonoType -> Intern -> ( MonoType, Intern )
probeRO mt m intern =
    case Kv.get (Mono.hashChild mt) m of
        Just canonical ->
            ( canonical, intern )

        Nothing ->
            ( mt, intern )


{-| Returns the canonical copy of a type whose parts need not be canonical, such
as one an annotation pass rebuilt, and the table to carry on with.

A type the table holds comes back as its stored copy after one lookup. Of any
other type the parts are made canonical first, then the type itself, so a new
type shares every part the table already held. The result is `==` to the type
given. A read-only view or a disabled table returns the type as given.

-}
hashConsDeep : MonoType -> Intern -> ( MonoType, Intern )
hashConsDeep mt intern0 =
    case intern0 of
        Intern m _ ->
            case mt of
                Mono.MList inner ->
                    case Kv.get (Mono.hashChild mt) m of
                        Just canonical ->
                            ( canonical, intern0 )

                        Nothing ->
                            let
                                ( inner1, i1 ) =
                                    hashConsDeep (Hash.value inner) intern0
                            in
                            hashCons (Mono.mList inner1) i1

                Mono.MTuple elems ->
                    case Kv.get (Mono.hashChild mt) m of
                        Just canonical ->
                            ( canonical, intern0 )

                        Nothing ->
                            let
                                ( elems1, i1 ) =
                                    Mono.tupleMapAccum (\t i -> hashConsDeep (Hash.value t) i) intern0 elems
                            in
                            hashCons (Mono.mTuple elems1) i1

                Mono.MRecord fields ->
                    case Kv.get (Mono.hashChild mt) m of
                        Just canonical ->
                            ( canonical, intern0 )

                        Nothing ->
                            let
                                ( fields1, i1 ) =
                                    Dict.foldl
                                        (\k t ( acc, i ) ->
                                            let
                                                ( t1, i2 ) =
                                                    hashConsDeep (Hash.value t) i
                                            in
                                            ( Dict.insert k t1 acc, i2 )
                                        )
                                        ( Dict.empty, intern0 )
                                        fields
                            in
                            hashCons (Mono.mRecord fields1) i1

                Mono.MCustom home name args ->
                    case Kv.get (Mono.hashChild mt) m of
                        Just canonical ->
                            ( canonical, intern0 )

                        Nothing ->
                            let
                                ( args1, i1 ) =
                                    hashConsDeepList args intern0
                            in
                            hashCons (Mono.mCustom home name args1) i1

                Mono.MFunction anno args result ->
                    case Kv.get (Mono.hashChild mt) m of
                        Just canonical ->
                            ( canonical, intern0 )

                        Nothing ->
                            let
                                ( args1, i1 ) =
                                    hashConsDeepList args intern0

                                ( result1, i2 ) =
                                    hashConsDeep (Hash.value result) i1
                            in
                            hashCons (Mono.mFunction anno args1 result1) i2

                _ ->
                    ( mt, intern0 )

        _ ->
            ( mt, intern0 )


{-| Makes each type of a list canonical with `hashConsDeep`, in order, threading
the table.
-}
hashConsDeepList : List (Hashed MonoType) -> Intern -> ( List MonoType, Intern )
hashConsDeepList types intern0 =
    case types of
        [] ->
            ( [], intern0 )

        t :: rest ->
            let
                ( t1, i1 ) =
                    hashConsDeep (Hash.value t) intern0

                ( rest1, i2 ) =
                    hashConsDeepList rest i1
            in
            ( t1 :: rest1, i2 )


{-| Returns the number of canonical structures plus the number of `widenSets`
memo entries in the table.

Nothing is ever removed from either, so the table `hashCons` or `widenSets`
returns is the one it was given exactly when the two have equal `entries`.
Unlike `size`, this notices a table that grew only in its memo.

-}
entries : Intern -> Int
entries intern =
    case intern of
        Intern m w ->
            Kv.size m + Kv.size w

        ReadOnly m w ->
            Kv.size m + Kv.size w

        Disabled ->
            0


{-| Returns the type with every arrow's annotation replaced by `Mono.topWiden`,
as `Mono.widenSets` does, with every rebuilt composite consed through the
table.

The result is `==` to what `Mono.widenSets` returns, and the two must change
together, as `Mono.widenSets` says. This one rebuilds a record by inserting its
fields into an empty `Dict` rather than with `Dict.map`, which can give a
different tree but the same contents, and `==` on a `Dict` compares contents.

On a live table, consing the result makes it the canonical copy, so later
comparisons against it can succeed on reference. A type whose arrows are all
already `topWiden` widens to a structure `==` to itself, and if that type is
canonical the lookup returns the same object.

On a live table every input is memoised, leaves and `MVar`s included, and the
memo is consulted at every node, so a repeated subterm is widened once even
within one call. A read-only view or a disabled table does not memoise.

-}
widenSets : MonoType -> Intern -> ( MonoType, Intern )
widenSets monoType intern0 =
    -- Widening is a pure function of the input, so the memo is keyed on it.
    case intern0 of
        Intern _ w ->
            let
                key =
                    Mono.hashChild monoType
            in
            case Kv.get key w of
                Just widened ->
                    ( widened, intern0 )

                Nothing ->
                    let
                        ( widened, intern1 ) =
                            widenSetsGo monoType intern0
                    in
                    ( widened, putWiden key widened intern1 )

        _ ->
            -- A read-only view must not grow.
            widenSetsGo monoType intern0


{-| Records in a live table's memo that `key` widens to `widened`. Any other
table is returned unchanged.
-}
putWiden : Hashed MonoType -> MonoType -> Intern -> Intern
putWiden key widened intern =
    case intern of
        Intern m w ->
            Intern m (Kv.insert key widened w)

        _ ->
            intern


{-| Widens one node without consulting the memo for it: its children go through
`widenSets`, and the rebuilt composite is consed. A leaf or `MVar` is returned
unchanged.
-}
widenSetsGo : MonoType -> Intern -> ( MonoType, Intern )
widenSetsGo monoType intern0 =
    case monoType of
        Mono.MFunction _ args result ->
            let
                ( args1, i1 ) =
                    widenList args intern0

                ( result1, i2 ) =
                    widenSets (Hash.value result) i1
            in
            hashCons (Mono.mFunction Mono.topWiden args1 result1) i2

        Mono.MList inner ->
            let
                ( inner1, i1 ) =
                    widenSets (Hash.value inner) intern0
            in
            hashCons (Mono.mList inner1) i1

        Mono.MTuple elems ->
            let
                ( elems1, i1 ) =
                    Mono.tupleMapAccum (\t i -> widenSets (Hash.value t) i) intern0 elems
            in
            hashCons (Mono.mTuple elems1) i1

        Mono.MRecord fields ->
            let
                ( fields1, i1 ) =
                    Dict.foldl
                        (\k t ( acc, i ) ->
                            let
                                ( t1, i2 ) =
                                    widenSets (Hash.value t) i
                            in
                            ( Dict.insert k t1 acc, i2 )
                        )
                        ( Dict.empty, intern0 )
                        fields
            in
            hashCons (Mono.mRecord fields1) i1

        Mono.MCustom home name args ->
            let
                ( args1, i1 ) =
                    widenList args intern0
            in
            hashCons (Mono.mCustom home name args1) i1

        _ ->
            ( monoType, intern0 )


{-| Widens each type of a list through `widenSets`, in order, threading the
table.
-}
widenList : List (Hashed MonoType) -> Intern -> ( List MonoType, Intern )
widenList types intern0 =
    case types of
        [] ->
            ( [], intern0 )

        t :: rest ->
            let
                ( t1, i1 ) =
                    widenSets (Hash.value t) intern0

                ( rest1, i2 ) =
                    widenList rest i1
            in
            ( t1 :: rest1, i2 )
