module Compiler.IR.Mono.Intern exposing
    ( Intern, empty, disabled, readOnly, size, entries
    , hashCons, hashConsDeep, widenSets
    )

{-| Monomorphization builds the same `MonoType` structures over and over, and
this module lets structurally identical types share one object.

The technique is hash-consing. A table holds one object for each distinct
composite structure it has seen, its canonical copy. Code that builds a type
offers it to `hashCons`, which looks the structure up and hands back the
canonical copy if there is one. Two benefits follow. Two references to one object
are found equal by `==` without a walk of the type. And the heap can hold one
copy of a repeated structure instead of one per construction.

Canonicalisation is by exact structure, `==`, never by comparable-key equality
(`Mono.eqKeySpec`, `Mono.eqKeyLayout`). The key equalities deliberately merge
structures that differ, such as `MInt` and an `MVar _ CNumber`. Sharing by key
could hand back a type that keys the same but is not the one offered. So two
types whose only difference is the provenance code of a ⊤ can have one key but
are two entries here.

Only composites are canonicalised: `MList`, `MTuple`, `MRecord`, `MCustom` and
`MFunction`. Leaves and `MVar`s pass through unchanged. `hashCons` replaces only
the top node, so it suits a type built bottom-up, each child consed before its
parent. `hashConsDeep` is for a type that was built without the table.

A table is in one of three modes. A live table, from `empty`, looks structures
up and registers new ones. A read-only view, from `readOnly`, never registers,
for a traversal that cannot hand an updated table back; `hashCons` still looks
structures up in it, but `hashConsDeep` does not. A disabled table, `disabled`,
does neither. The types returned are `==` in every mode, and the modes differ
only in how much is shared.

The table also memoises `widenSets`, the table-threading form of
`Mono.widenSets`, on a live table only.

@docs Intern, empty, disabled, readOnly, size, entries
@docs hashCons, hashConsDeep, widenSets

-}

import Compiler.IR.Mono as Mono exposing (MonoType)
import Dict
import Hash exposing (Hashed)
import Kv exposing (Kv)


{-| A hash-consing table, in one of three modes. Whatever the mode, a type that
comes back from `hashCons` or `hashConsDeep` is `==` to the one given.

`Intern` is a live table, which starts as `empty`. It registers a structure it has
not seen, so `hashCons` can return a grown table. Only a live table memoises
`widenSets`.

`ReadOnly` is a view of a live table, made by `readOnly`. It registers nothing and
is always returned unchanged, so a traversal given one can discard the table it
gets back.

`Disabled` is the table `disabled`. It holds nothing and shares nothing, for a
traversal with no table to use.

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

On a live table, a composite already held comes back as its stored copy after one
lookup. Of any other composite the parts are made canonical first, then the type
itself. The result is `==` to the type given.

A leaf or `MVar` comes back as given, and so does any type given a read-only view
or a disabled table. Unlike `hashCons`, this does not look a type up in a
read-only view.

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

Nothing in this module removes either, so a table returned by `hashCons`,
`hashConsDeep` or `widenSets` has grown exactly when it has more `entries` than
the one given. Unlike `size`, this notices a table that grew only in its memo.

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
together, as `Mono.widenSets` says.

On a live table every input is memoised, leaves and `MVar`s included, and the
memo is consulted at every node, so a repeated subterm is widened once even
within one call. A read-only view or a disabled table does not memoise.

-}
widenSets : MonoType -> Intern -> ( MonoType, Intern )
widenSets monoType intern0 =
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
