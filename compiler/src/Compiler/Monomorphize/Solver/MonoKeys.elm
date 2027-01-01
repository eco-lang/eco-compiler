module Compiler.Monomorphize.Solver.MonoKeys exposing
    ( init, endItem, drainLogs, finish
    , memberKey, specKey, demandKey, reservedFor, familyNumberKey, keyTypeHash, monoGlobalName
    , KeyTree(..), memberTree, renderTree
    , hasPart, showKey
    )

{-| The solver numbers what it works on in the order it meets it, so its numbers
mean nothing in another build. This module gives _stable keys_ in their place,
hashes made from what a thing is, by which two builds can recognise the same thing.
They can be computed while the solver is still running.

A _specialization_ (spec) is one global at one type. A function type can carry a
_lambda set_, the functions that can be its value, which are its _members_. Specs
and members are numbers in the solver, and so are type variables and lambdas. The
keys, each a pair of numbers from `Compiler.Core.StableHash`, are these:

  - `specKey` gives a spec's _filing key_, made from its global and the type it was
    filed under when it was created. Later changes of its stored type do not
    change it.
  - `keyTypeHash` gives the key of a type, which leaves out the ids of type
    variables, whether an open number is already `Int`, the provenance of a ⊤ and
    whether a set is partial.
  - `memberKey` gives the key of a member, made from its key in the engine's member
    table (`Engine.MemberKey`), with the types, members and specs inside it written
    by their own keys. A source lambda is written by its _holder name_, which says
    where in its top-level definition it is
    (`Compiler.IR.Typed.FreeLocals.lambdaHolders`).
  - `familyNumberKey` gives the key of a _family_, a lambda's member key without its
    capture signature, the part that has the lambda sets of what it captures.

The section headings call filing keys K2 and member keys K4.

A member met again while its own key is being computed is written as a marker and
counted in `memberCycles`. An id for which there is nothing stable to write is counted
in `fallbacks`, and two members, or two specs, with one key in `collisions`. All three
counts are in `Engine.MonoKeysCensus`.

`names.monoKeys` turns on more, by the parts chosen in `names.monoKeysParts`: 1 the
body hashes of the definitions (`Compiler.IR.Typed.BodyHash`), 2 the key of each interned
member, and 4 a _record_ for each spec the solver translates. A record has
the spec's filing key, a hash of its node and the filing keys of the specs the node
refers to. In the hash, specs and members are written by their keys. Type variables,
closures and the locals named `$ka<n>`, whose numbers come from counters of the run,
are written by an _ordinal_, their place in the order in which the walk first meets
them. Source regions are left out. `finish` gives the counts and, on request, a text of
the keys. The walk over the node is the longest section of this file.

@docs init, endItem, drainLogs, finish
@docs memberKey, specKey, demandKey, reservedFor, familyNumberKey, keyTypeHash, monoGlobalName
@docs KeyTree, memberTree, renderTree
@docs hasPart, showKey

-}

import Array
import Compiler.Config as Config
import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.StableHash as SH
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DTest
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Solver.Engine as Engine exposing (MonoKeys, S)
import Data.Map as DMap
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Kv


{-| Returns whether part `p` (1, 2 or 4) is chosen in the bitmask `parts`.
-}
hasPart : Int -> Int -> Bool
hasPart p parts =
    modBy 2 (parts // p) == 1


{-| Returns a key as text: its two numbers joined by `.`.
-}
showKey : ( Int, Int ) -> String
showKey ( a, b ) =
    String.fromInt a ++ "." ++ String.fromInt b



-- ====== SETUP AND DRIVER ======


{-| Creates the state for a run over the definitions `nodes`, turned on, with the
parts `cfg` chooses. It has the holder names of source lambdas and, with part 1, the
body hashes. Position hashes are added to these when a dump is asked for.
-}
init : Config.NamesConfig -> DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId) -> MonoKeys
init cfg nodes =
    let
        base =
            Engine.disabledMonoKeys

        bodies =
            if hasPart 1 cfg.monoKeysParts then
                BodyHash.hashNodes (cfg.monoKeysDump /= "") nodes

            else
                { hashes = Dict.empty, positions = Dict.empty, fallbacks = 0 }

        census =
            base.census
    in
    { base
        | enabled = True
        , parts = cfg.monoKeysParts
        , holders = FreeLocals.lambdaHolders nodes
        , bodies = bodies.hashes
        , bodyPositions = bodies.positions
        , census = { census | defs = Dict.size bodies.hashes, defFallbacks = bodies.fallbacks }
    }


{-| Returns the state after the translation of `specId` gave `node`: what
`drainLogs` makes of it, with part 4 also holding the spec's record. The record
replaces an earlier one of the same spec. With the keys off the state is unchanged.
-}
endItem : Mono.SpecId -> Mono.MonoNode -> S -> S
endItem specId node s =
    let
        s1 : S
        s1 =
            drainLogs s
    in
    if s1.monoKeys.enabled && hasPart 4 s1.monoKeys.parts then
        { s1 | monoKeys = recordItem s1.registry specId node s1.monoKeys }

    else
        s1


{-| Moves the members and families interned since the last call from the member
table's logs to the key state, where `memberKey` and `familyNumberKey` look them up.
With part 2 it also computes the keys of these members. With the keys off the state is
unchanged.
-}
drainLogs : S -> S
drainLogs s =
    if not s.monoKeys.enabled then
        s

    else
        let
            table =
                s.lssMemberTable

            mk0 =
                s.monoKeys

            newMembers =
                table.internLog

            mk1 =
                { mk0
                    | keyOf = List.foldl (\( mid, key ) acc -> Dict.insert mid key acc) mk0.keyOf newMembers
                    , familyKeyOf = List.foldl (\( fam, fk ) acc -> Dict.insert fam fk acc) mk0.familyKeyOf table.familyLog
                }

            reg =
                s.registry

            mk2 =
                if hasPart 2 mk1.parts then
                    -- Oldest first, so that ids are keyed in the order they were interned.
                    List.foldr (\( mid, _ ) acc -> Tuple.second (memberKey reg mid acc)) mk1 newMembers

                else
                    mk1
        in
        { s
            | lssMemberTable = { table | internLog = [], familyLog = [] }
            , monoKeys = mk2
        }


{-| Returns the counts by name, `mk` in front of each, and, if `dump` is set, the
keys as lines of text with columns separated by tabs:

  - `def`, a definition's name, its body hash, and its position hash or `-` if it has
    none;
  - `spec`, a spec's global, its filing key, the hash of its record, the number of
    filing keys it refers to, and these keys;
  - `member`, a member's key, and the key as a tree three levels deep (`memberTree`).

There is one line for each body hash, record and member key in `mk`, sorted within
each group.

-}
finish : Bool -> Mono.SpecializationRegistry -> MonoKeys -> ( Dict String Int, Maybe String )
finish dump reg mk =
    let
        c =
            mk.census

        entries =
            Dict.fromList
                [ ( "mkDefs", c.defs )
                , ( "mkDefFallbacks", c.defFallbacks )
                , ( "mkMembers", c.members )
                , ( "mkSpecs", c.specs )
                , ( "mkRecords", c.records )
                , ( "mkRetranslated", c.retranslated )
                , ( "mkCollisions", c.collisions )
                , ( "mkFallbacks", c.fallbacks )
                , ( "mkMemberCycles", c.memberCycles )
                ]

        text () =
            let
                defLines =
                    Dict.foldr
                        (\name h acc ->
                            ("def\t" ++ name ++ "\t" ++ showKey h ++ "\t" ++ Maybe.withDefault "-" (Maybe.map showKey (Dict.get name mk.bodyPositions))) :: acc
                        )
                        []
                        mk.bodies

                specLines =
                    Dict.foldl
                        (\_ r acc ->
                            ("spec\t" ++ r.global ++ "\t" ++ showKey r.key ++ "\t" ++ showKey r.hash ++ "\t" ++ String.fromInt (List.length r.refs) ++ "\t" ++ String.join "," (List.map showKey r.refs)) :: acc
                        )
                        []
                        mk.records
                        |> List.sort

                memberLines =
                    Dict.foldl
                        (\mid h acc ->
                            ("member\t" ++ showKey h ++ "\t" ++ renderTree (memberTree reg mk 3 mid)) :: acc
                        )
                        []
                        mk.memberKeys
                        |> List.sort
            in
            String.join "\n" (defLines ++ specLines ++ memberLines) ++ "\n"
    in
    ( entries
    , if dump then
        Just (text ())

      else
        Nothing
    )



-- ====== HASH ACCUMULATION ======


{-| A key part of the way through being hashed: the hash so far, and the key state
with its memos and counts.
-}
type alias KAcc =
    ( SH.Wide, MonoKeys )


{-| Folds in a number that must be in the range `StableHash.wordW` takes.
-}
kword : Int -> KAcc -> KAcc
kword n ( h, mk ) =
    ( SH.wordW n h, mk )


{-| Folds in any `Int`.
-}
kint : Int -> KAcc -> KAcc
kint n ( h, mk ) =
    ( SH.intW n h, mk )


{-| Folds in a string.
-}
kstr : String -> KAcc -> KAcc
kstr s ( h, mk ) =
    ( SH.stringW s h, mk )


{-| Folds in the key that `f` gives, and keeps the state it returns.
-}
kthen : (MonoKeys -> ( ( Int, Int ), MonoKeys )) -> KAcc -> KAcc
kthen f ( h, mk ) =
    case f mk of
        ( p, mk1 ) ->
            ( SH.pairW p h, mk1 )


{-| Folds in the number of keys and then the keys in sorted order, so that the order
of the list does not show.
-}
kset : List (MonoKeys -> ( ( Int, Int ), MonoKeys )) -> KAcc -> KAcc
kset fs ( h, mk ) =
    let
        ( keys, mk1 ) =
            List.foldl
                (\f ( ks, m ) ->
                    case f m of
                        ( k, m1 ) ->
                            ( k :: ks, m1 )
                )
                ( [], mk )
                fs
    in
    ( List.foldl SH.pairW (SH.wordW (List.length keys) h) (List.sort keys), mk1 )


{-| Returns the finished key and the state.
-}
kfinish : KAcc -> ( ( Int, Int ), MonoKeys )
kfinish ( h, mk ) =
    ( SH.finishW h, mk )


{-| Starts a key with `tag`, which tells what kind of thing it is of.
-}
start : Int -> MonoKeys -> KAcc
start tag mk =
    ( SH.wordW tag SH.initW, mk )


{-| Returns the state with its counts changed by `f`.
-}
bump : (Engine.MonoKeysCensus -> Engine.MonoKeysCensus) -> MonoKeys -> MonoKeys
bump f mk =
    { mk | census = f mk.census }


{-| Counts one id or text that had no stable form.
-}
fallback : MonoKeys -> MonoKeys
fallback =
    bump (\c -> { c | fallbacks = c.fallbacks + 1 })


{-| Folds in a marker for something with no stable form, and counts it.
-}
kfallback : KAcc -> KAcc
kfallback ( h, mk ) =
    ( SH.wordW 999 h, fallback mk )


{-| Folds in a module: author, project and module name.
-}
canonicalW : ModuleName.Canonical -> KAcc -> KAcc
canonicalW (ModuleName.Canonical ( author, project ) moduleName) acc =
    acc |> kstr author |> kstr project |> kstr moduleName


{-| Folds in a global of the typed graph: its module and name.
-}
tglobalW : TOpt.Global -> KAcc -> KAcc
tglobalW (TOpt.Global home name) acc =
    acc |> canonicalW home |> kstr name


{-| Folds in a global of the monomorphized program: a definition's module and name,
or an accessor's field.
-}
monoGlobalW : Mono.Global -> KAcc -> KAcc
monoGlobalW g acc =
    case g of
        Mono.Global home name ->
            acc |> kword 1 |> canonicalW home |> kstr name

        Mono.Accessor field ->
            acc |> kword 2 |> kstr field


{-| Returns a global's name as text: `<author>/<project>/<Module>.<name>`, or
`.<field>` for an accessor.
-}
monoGlobalName : Mono.Global -> String
monoGlobalName g =
    case g of
        Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name ->
            author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name

        Mono.Accessor field ->
            "." ++ field



-- ====== K4: MEMBER KEYS ======


{-| Returns the key of member `mid`, and the state after it. `reg` is used for a member
key that names a spec.

An interned member is known once `drainLogs` has moved it to the state. A source
lambda's own id gets a key made from its holder name. Any other id gets a key made from
the number, which is not stable, and is counted in `fallbacks`.

-}
memberKey : Mono.SpecializationRegistry -> Int -> MonoKeys -> ( ( Int, Int ), MonoKeys )
memberKey reg mid mk =
    case Dict.get mid mk.memberKeys of
        Just h ->
            ( h, mk )

        Nothing ->
            if Dict.member mid mk.visiting then
                ( SH.finishW (SH.wordW 98 SH.initW), bump (\c -> { c | memberCycles = c.memberCycles + 1 }) mk )

            else
                case Dict.get mid mk.keyOf of
                    Just key ->
                        let
                            ( h, mk1 ) =
                                keyHash reg key { mk | visiting = Dict.insert mid () mk.visiting }
                        in
                        ( h, noteMember mid h { mk1 | visiting = Dict.remove mid mk1.visiting } )

                    Nothing ->
                        case Dict.get mid mk.holders of
                            Just holder ->
                                let
                                    h =
                                        SH.finishW (SH.stringW holder (SH.wordW 20 SH.initW))
                                in
                                ( h, noteMember mid h mk )

                            Nothing ->
                                ( SH.finishW (SH.intW mid (SH.wordW 997 SH.initW)), fallback mk )


{-| Returns the state with `h` kept as the key of member `mid`. If another member had
that key first, a collision is counted.
-}
noteMember : Int -> ( Int, Int ) -> MonoKeys -> MonoKeys
noteMember mid h mk =
    let
        clash =
            case Dict.get h mk.memberOwner of
                Just other ->
                    other /= mid

                Nothing ->
                    False

        c =
            mk.census
    in
    { mk
        | memberKeys = Dict.insert mid h mk.memberKeys
        , memberOwner =
            if clash then
                mk.memberOwner

            else
                Dict.insert h mid mk.memberOwner
        , census =
            { c
                | members = c.members + 1
                , collisions =
                    if clash then
                        c.collisions + 1

                    else
                        c.collisions
            }
    }


{-| Returns the key made from an interned member key.
-}
keyHash : Mono.SpecializationRegistry -> Engine.MemberKey -> MonoKeys -> ( ( Int, Int ), MonoKeys )
keyHash reg key mk =
    kfinish
        (case key of
            Engine.KeyGlobal g ->
                start 1 mk |> tglobalW g

            Engine.KeyCtor g ->
                start 2 mk |> tglobalW g

            Engine.KeyGround g q ->
                start 3 mk |> tglobalW g |> qualW reg q

            Engine.KeyKernel home name ->
                start 4 mk |> kstr home |> kstr name

            Engine.KeyAccessor field ->
                start 5 mk |> kstr field

            Engine.KeyPap g n ->
                start 6 mk |> tglobalW g |> kint n

            Engine.KeyLambda fk sig ->
                start 7 mk
                    |> kthen (familyHash reg fk)
                    |> (if sig == "" then
                            kword 0

                        else
                            kword 1 >> sigW reg sig
                       )
        )


{-| Returns the key of a family, made from its source lambda's holder name, its
qualifier and its instance tag.
-}
familyHash : Mono.SpecializationRegistry -> Engine.FamilyKey -> MonoKeys -> ( ( Int, Int ), MonoKeys )
familyHash reg (Engine.FamilyKey raw q tag) mk =
    start 30 mk
        |> holderW raw
        |> qualW reg q
        |> kint tag
        |> kfinish


{-| Folds in the holder name of source lambda `raw`, or the fallback marker if it has
none.
-}
holderW : Int -> KAcc -> KAcc
holderW raw (( _, mk ) as acc) =
    case Dict.get raw mk.holders of
        Just holder ->
            kstr holder acc

        Nothing ->
            kfallback acc


{-| Folds in a qualifier: a type by its key, or a spec by its filing key.
-}
qualW : Mono.SpecializationRegistry -> Engine.KeyQualifier -> KAcc -> KAcc
qualW reg q acc =
    case q of
        Engine.QualType t ->
            acc |> kword 1 |> kthen (keyTypeHashed reg t)

        Engine.QualSpecId specId ->
            acc |> kword 2 |> kthen (specKey reg specId)


{-| Returns the key of the family with the number `fam`, and the state after it. A
family that `drainLogs` has not moved to the state gets a key made from the
number, which is not stable, and is counted in `fallbacks`.
-}
familyNumberKey : Mono.SpecializationRegistry -> Int -> MonoKeys -> ( ( Int, Int ), MonoKeys )
familyNumberKey reg fam mk =
    case Dict.get fam mk.familyKeys of
        Just h ->
            ( h, mk )

        Nothing ->
            case Dict.get fam mk.familyKeyOf of
                Just fk ->
                    case familyHash reg fk mk of
                        ( h, mk1 ) ->
                            ( h, { mk1 | familyKeys = Dict.insert fam h mk1.familyKeys } )

                Nothing ->
                    ( SH.finishW (SH.intW fam (SH.wordW 996 SH.initW)), fallback mk )


{-| Folds in a capture signature, with the members and families in it written by
their keys, sorted within each set. One that does not parse is folded in as text after
the fallback marker.
-}
sigW : Mono.SpecializationRegistry -> String -> KAcc -> KAcc
sigW reg sig acc =
    case Engine.parseCaptureSig sig of
        Just entries ->
            List.foldl
                (\( name, toks ) a ->
                    List.foldl
                        (\tok a2 ->
                            case tok of
                                Engine.SigUnknown ->
                                    kword 0 a2

                                Engine.SigVariable ->
                                    kword 3 a2

                                Engine.SigSet partial ms ->
                                    a2
                                        |> kword
                                            (if partial then
                                                2

                                             else
                                                1
                                            )
                                        |> kset
                                            (List.map
                                                (\m ->
                                                    case m of
                                                        Engine.SigFamily fam ->
                                                            familyNumberKey reg fam

                                                        Engine.SigMember id ->
                                                            memberKey reg id
                                                )
                                                ms
                                            )
                        )
                        (a |> kstr name |> kword (List.length toks))
                        toks
                )
                (kword (List.length entries) acc)
                entries

        Nothing ->
            acc |> kfallback |> kstr sig



-- ====== K2: FILING KEYS ======


{-| Returns the filing key of spec `specId`, made from its global in `reg` and the
type it was filed under, and the state after it.

If the type was not recorded, the stored type in `reg` is used. If `reg` has no entry
for the spec, the key is made from the number, which is not stable. Both are counted in
`fallbacks`.

-}
specKey : Mono.SpecializationRegistry -> Int -> MonoKeys -> ( ( Int, Int ), MonoKeys )
specKey reg specId mk =
    case Dict.get specId mk.specKeys of
        Just h ->
            ( h, mk )

        Nothing ->
            let
                entry =
                    Array.get specId reg.reverseMapping |> Maybe.andThen identity

                filing =
                    Array.get specId mk.filing |> Maybe.andThen identity
            in
            case ( entry, filing ) of
                ( Just ( g, _ ), Just t ) ->
                    let
                        ( h, mk1 ) =
                            start 40 mk |> monoGlobalW g |> kthen (keyTypeHash reg t) |> kfinish
                    in
                    ( h, noteSpec specId h mk1 )

                ( Just ( g, stored ), Nothing ) ->
                    let
                        ( h, mk1 ) =
                            start 40 mk |> monoGlobalW g |> kthen (keyTypeHash reg stored) |> kfinish
                    in
                    ( h, fallback (noteSpec specId h mk1) )

                _ ->
                    ( SH.finishW (SH.intW specId (SH.wordW 995 SH.initW)), fallback mk )


{-| Returns the filing key of a demand for `global` at `monoType`: the one that `specKey` makes of a spec
filed under that type.

It is `Nothing` for a key that could not be made of stable parts alone, or that has a member on a cycle of
members, whose key depends on where the walk along the cycle began. The state is then returned as it was, so
that nothing of such a key is kept.

-}
demandKey : Mono.SpecializationRegistry -> Mono.Global -> Mono.MonoType -> MonoKeys -> ( Maybe ( Int, Int ), MonoKeys )
demandKey reg global monoType mk =
    let
        ( key, mk1 ) =
            start 40 mk |> monoGlobalW global |> kthen (keyTypeHash reg (Mono.specKeyType monoType)) |> kfinish
    in
    if mk1.census.fallbacks > mk.census.fallbacks || mk1.census.memberCycles > mk.census.memberCycles then
        ( Nothing, mk )

    else
        ( Just key, mk1 )


{-| Finds the spec of the state file that a demand for `global` at `monoType` means: the one whose
filing key is that of the demand (`demandKey`, `Engine.Reserved`). The members and families interned so far
are taken from the logs first (`drainLogs`). A demand without a key names no spec of the file.
-}
reservedFor : Engine.Reserved
reservedFor global monoType s0 =
    let
        s : S
        s =
            drainLogs s0

        ( key, mk ) =
            demandKey s.registry global monoType s.monoKeys
    in
    ( Maybe.andThen (\k -> Dict.get k s.indexed.keys) key, { s | monoKeys = mk } )


{-| Returns the state with `h` kept as the filing key of `specId`. If another spec had
that key first, a collision is counted.
-}
noteSpec : Int -> ( Int, Int ) -> MonoKeys -> MonoKeys
noteSpec specId h mk =
    let
        clash =
            case Dict.get h mk.specOwner of
                Just other ->
                    other /= specId

                Nothing ->
                    False

        c =
            mk.census
    in
    { mk
        | specKeys = Dict.insert specId h mk.specKeys
        , specOwner =
            if clash then
                mk.specOwner

            else
                Dict.insert h specId mk.specOwner
        , census =
            { c
                | specs = c.specs + 1
                , collisions =
                    if clash then
                        c.collisions + 1

                    else
                        c.collisions
            }
    }


{-| Returns the key made from `tag` alone, for a type without parts.
-}
leaf : Int -> ( Int, Int )
leaf tag =
    SH.finishW (SH.wordW tag SH.initW)


{-| Returns the key of a type, and the state with the keys of its child types kept.

All boxed type variables are alike, an open number is `Int`, all ⊤s are alike, and a
partial set is like a complete one. A set variable keeps its number. The members of a
set are written by their keys, sorted.

-}
keyTypeHash : Mono.SpecializationRegistry -> Mono.MonoType -> MonoKeys -> ( ( Int, Int ), MonoKeys )
keyTypeHash reg t mk =
    case t of
        Mono.MInt ->
            ( leaf 1, mk )

        Mono.MFloat ->
            ( leaf 2, mk )

        Mono.MBool ->
            ( leaf 3, mk )

        Mono.MChar ->
            ( leaf 4, mk )

        Mono.MString ->
            ( leaf 5, mk )

        Mono.MUnit ->
            ( leaf 6, mk )

        Mono.MVar _ Mono.CEcoValue ->
            ( leaf 7, mk )

        Mono.MVar _ Mono.CNumber ->
            ( leaf 1, mk )

        Mono.MList inner ->
            start 8 mk |> kthen (keyTypeHashed reg inner) |> kfinish

        Mono.MTuple shape ->
            List.foldl (\x a -> kthen (keyTypeHashed reg x) a) (start 9 mk |> kword (List.length (Mono.tupleToList shape))) (Mono.tupleToList shape) |> kfinish

        Mono.MRecord fields ->
            Dict.foldl (\name x a -> a |> kstr name |> kthen (keyTypeHashed reg x)) (start 10 mk |> kword (Dict.size fields)) fields |> kfinish

        Mono.MCustom home name args ->
            List.foldl (\x a -> kthen (keyTypeHashed reg x) a) (start 11 mk |> canonicalW home |> kstr name |> kword (List.length args)) args |> kfinish

        Mono.MFunction anno args ret ->
            let
                acc1 =
                    case anno of
                        Mono.LTop _ ->
                            start 12 mk |> kword 0

                        Mono.LVar n ->
                            start 12 mk |> kword 1 |> kint n

                        Mono.LSet ms ->
                            start 12 mk |> kword 2 |> kset (List.map (memberKey reg) ms)

                        Mono.LPartial ms ->
                            start 12 mk |> kword 2 |> kset (List.map (memberKey reg) ms)
            in
            List.foldl (\x a -> kthen (keyTypeHashed reg x) a) (kword (List.length args) acc1) args
                |> kthen (keyTypeHashed reg ret)
                |> kfinish


{-| Returns the key of a child type, from the memo when it is there.
-}
keyTypeHashed : Mono.SpecializationRegistry -> Hashed Mono.MonoType -> MonoKeys -> ( ( Int, Int ), MonoKeys )
keyTypeHashed reg ht mk =
    case Kv.get ht mk.keyTypes of
        Just h ->
            ( h, mk )

        Nothing ->
            case keyTypeHash reg (Hash.value ht) mk of
                ( h, mk1 ) ->
                    ( h, { mk1 | keyTypes = Kv.insert ht h mk1.keyTypes } )



-- ====== THE KEY AS A TREE ======


{-| A member's key written out for a person to read.

`KNode` is a part of the key with parts of its own. Its label says what the part is, or
is the name of a captured local.

`KLeaf` is a part written as text.

`KCycle` stands for a member that is already being written out further up. It carries
how many members up, 1 being the nearest.

-}
type KeyTree
    = KNode String (List KeyTree)
    | KLeaf String
    | KCycle Int


{-| Returns member `mid`'s key as a tree with up to `depth` levels of members written out,
`mid` being the first. A member below that is `#` and its key, or a `KCycle`. Types and
specs are written by their keys at every level.
-}
memberTree : Mono.SpecializationRegistry -> MonoKeys -> Int -> Int -> KeyTree
memberTree reg mk depth mid =
    memberTreeGo reg mk depth [] mid


{-| Returns `memberTree` of a member inside the members `seen`, the nearest first.
-}
memberTreeGo : Mono.SpecializationRegistry -> MonoKeys -> Int -> List Int -> Int -> KeyTree
memberTreeGo reg mk depth seen mid =
    if List.member mid seen then
        KCycle (distance mid seen)

    else if depth <= 0 then
        KLeaf ("#" ++ showKey (Tuple.first (memberKey reg mid mk)))

    else
        let
            sub =
                memberTreeGo reg mk (depth - 1) (mid :: seen)

            tg (TOpt.Global (ModuleName.Canonical ( a, p ) m) n) =
                KLeaf (a ++ "/" ++ p ++ "/" ++ m ++ "." ++ n)

            typeLeaf t =
                KLeaf ("type#" ++ showKey (Tuple.first (keyTypeHash reg t mk)))

            qual q =
                case q of
                    Engine.QualType t ->
                        KNode "qtype" [ typeLeaf (Hash.value t) ]

                    Engine.QualSpecId specId ->
                        KNode "qspec" [ KLeaf ("spec#" ++ showKey (Tuple.first (specKey reg specId mk))) ]

            holder raw =
                KLeaf (Maybe.withDefault ("?" ++ String.fromInt raw) (Dict.get raw mk.holders))

            family (Engine.FamilyKey raw q tag) =
                KNode "family" [ holder raw, qual q, KLeaf (String.fromInt tag) ]

            sig s =
                case Engine.parseCaptureSig s of
                    Just entries ->
                        KNode "sig"
                            (List.map
                                (\( name, toks ) ->
                                    KNode name
                                        (List.map
                                            (\tok ->
                                                case tok of
                                                    Engine.SigUnknown ->
                                                        KLeaf "?"

                                                    Engine.SigVariable ->
                                                        KLeaf "!"

                                                    Engine.SigSet partial ms ->
                                                        KNode
                                                            (if partial then
                                                                "~set"

                                                             else
                                                                "set"
                                                            )
                                                            (List.map
                                                                (\m ->
                                                                    case m of
                                                                        Engine.SigFamily fam ->
                                                                            case Dict.get fam mk.familyKeyOf of
                                                                                Just fk ->
                                                                                    family fk

                                                                                Nothing ->
                                                                                    KLeaf ("?f" ++ String.fromInt fam)

                                                                        Engine.SigMember id ->
                                                                            sub id
                                                                )
                                                                ms
                                                            )
                                            )
                                            toks
                                        )
                                )
                                entries
                            )

                    Nothing ->
                        KLeaf ("?sig " ++ s)
        in
        case Dict.get mid mk.keyOf of
            Just key ->
                case key of
                    Engine.KeyGlobal g ->
                        KNode "g" [ tg g ]

                    Engine.KeyCtor g ->
                        KNode "c" [ tg g ]

                    Engine.KeyGround g q ->
                        KNode "G" [ tg g, qual q ]

                    Engine.KeyKernel home name ->
                        KNode "k" [ KLeaf home, KLeaf name ]

                    Engine.KeyAccessor field ->
                        KNode "a" [ KLeaf field ]

                    Engine.KeyPap g n ->
                        KNode "p" [ tg g, KLeaf (String.fromInt n) ]

                    Engine.KeyLambda fk s ->
                        KNode "l" [ family fk, sig s ]

            Nothing ->
                case Dict.get mid mk.holders of
                    Just h ->
                        KNode "L" [ KLeaf h ]

                    Nothing ->
                        KLeaf ("?" ++ String.fromInt mid)


{-| Returns the place of `mid` in `seen`, counted from 1. If it is not there, the result
is the length of `seen`.
-}
distance : Int -> List Int -> Int
distance mid seen =
    case seen of
        [] ->
            0

        x :: rest ->
            if x == mid then
                1

            else
                1 + distance mid rest


{-| Returns a key tree as text on one line: `label(child child ...)` for a node, and
`^` and the number for a `KCycle`.
-}
renderTree : KeyTree -> String
renderTree tree =
    case tree of
        KLeaf s ->
            s

        KCycle mid ->
            "^" ++ String.fromInt mid

        KNode label kids ->
            label ++ "(" ++ String.join " " (List.map renderTree kids) ++ ")"



-- ====== THE RECORD FORM OF AN ITEM ======


{-| The state of the walk over one node.

`RAcc` holds the hash so far, and the ordinals and references found up to there.

-}
type RAcc
    = RAcc SH.Wide Item


{-| What the walk over one node has found so far, beside its hash: the ordinals given to
type variables (`mvars`), closures (`lambdas`) and `$ka<n>` locals (`kaNames`), each
with the next one to give, and the filing keys of the specs referred to (`refs`). `mk` is
the key state of the run.
-}
type alias Item =
    { mk : MonoKeys
    , mvars : Dict Int Int
    , nextMVar : Int
    , lambdas : Dict ( String, Int ) Int
    , nextLambda : Int
    , kaNames : Dict String Int
    , nextKa : Int
    , refs : Dict ( Int, Int ) ()
    }


{-| Folds in a number that must be in the range `StableHash.wordW` takes.
-}
rword : Int -> RAcc -> RAcc
rword n (RAcc h it) =
    RAcc (SH.wordW n h) it


{-| Folds in any `Int`.
-}
rint : Int -> RAcc -> RAcc
rint n (RAcc h it) =
    RAcc (SH.intW n h) it


{-| Folds in a string.
-}
rstr : String -> RAcc -> RAcc
rstr s (RAcc h it) =
    RAcc (SH.stringW s h) it


{-| Folds in a `Bool`.
-}
rbool : Bool -> RAcc -> RAcc
rbool b =
    rword
        (if b then
            1

         else
            0
        )


{-| Folds in the length of a list, then each element by `f`.
-}
rlist : (a -> RAcc -> RAcc) -> List a -> RAcc -> RAcc
rlist f xs acc =
    List.foldl f (rword (List.length xs) acc) xs


{-| Folds in whether there is a value, then the value by `f`.
-}
rmaybe : (a -> RAcc -> RAcc) -> Maybe a -> RAcc -> RAcc
rmaybe f m acc =
    case m of
        Nothing ->
            rword 0 acc

        Just x ->
            f x (rword 1 acc)


{-| Folds in the key that `f` gives from the run's key state, and keeps the state it
returns.
-}
rkey : (MonoKeys -> ( ( Int, Int ), MonoKeys )) -> RAcc -> RAcc
rkey f (RAcc h it) =
    case f it.mk of
        ( k, mk1 ) ->
            RAcc (SH.pairW k h) { it | mk = mk1 }


{-| Folds in a marker for something with no stable form, and counts it.
-}
rfallback : RAcc -> RAcc
rfallback (RAcc h it) =
    RAcc (SH.wordW 999 h) { it | mk = fallback it.mk }


{-| Returns the key state with the record of `specId`, whose node is `node`. A spec that
has a record already is counted in `retranslated`, and any other in `records`.
-}
recordItem : Mono.SpecializationRegistry -> Mono.SpecId -> Mono.MonoNode -> MonoKeys -> MonoKeys
recordItem reg specId node mk0 =
    let
        ( ownKey, mk1 ) =
            specKey reg specId mk0

        it0 =
            { mk = mk1, mvars = Dict.empty, nextMVar = 0, lambdas = Dict.empty, nextLambda = 0, kaNames = Dict.empty, nextKa = 0, refs = Dict.empty }

        (RAcc h it1) =
            nodeR reg node (RAcc (SH.pairW ownKey (SH.wordW 50 SH.initW)) it0)

        global =
            case Array.get specId reg.reverseMapping |> Maybe.andThen identity of
                Just ( g, _ ) ->
                    monoGlobalName g

                Nothing ->
                    "?"

        mk2 =
            it1.mk

        c =
            mk2.census

        again =
            Dict.member specId mk2.records
    in
    { mk2
        | records =
            Dict.insert specId
                { global = global, key = ownKey, hash = SH.finishW h, refs = Dict.keys it1.refs }
                mk2.records
        , census =
            if again then
                { c | retranslated = c.retranslated + 1 }

            else
                { c | records = c.records + 1 }
    }


{-| Folds in a module: author, project and module name.
-}
rcanonical : ModuleName.Canonical -> RAcc -> RAcc
rcanonical (ModuleName.Canonical ( author, project ) moduleName) acc =
    acc |> rstr author |> rstr project |> rstr moduleName


{-| Folds in a local's name. A name `$ka<n>`, whose number comes from a counter of the
run, is written by its ordinal in the node.
-}
rname : String -> RAcc -> RAcc
rname n ((RAcc h it) as acc) =
    if String.startsWith "$ka" n && String.toInt (String.dropLeft 3 n) /= Nothing then
        case Dict.get n it.kaNames of
            Just k ->
                RAcc (SH.wordW k (SH.wordW 3 h)) it

            Nothing ->
                RAcc (SH.wordW it.nextKa (SH.wordW 3 h)) { it | kaNames = Dict.insert n it.nextKa it.kaNames, nextKa = it.nextKa + 1 }

    else
        rstr n (rword 4 acc)


{-| Folds in a reference to a spec by its filing key, and adds the key to the references.
-}
rspec : Mono.SpecializationRegistry -> Mono.SpecId -> RAcc -> RAcc
rspec reg specId (RAcc h it) =
    case specKey reg specId it.mk of
        ( k, mk1 ) ->
            RAcc (SH.pairW k h) { it | mk = mk1, refs = Dict.insert k () it.refs }


{-| Folds in a closure's `LambdaId` by its ordinal in the node.
-}
rlambda : Mono.LambdaId -> RAcc -> RAcc
rlambda (Mono.AnonymousLambda home uid) (RAcc h it) =
    let
        key =
            ( ModuleName.toComparableCanonical home, uid )
    in
    case Dict.get key it.lambdas of
        Just k ->
            RAcc (SH.wordW k h) it

        Nothing ->
            RAcc (SH.wordW it.nextLambda h) { it | lambdas = Dict.insert key it.nextLambda it.lambdas, nextLambda = it.nextLambda + 1 }


{-| Folds in a `LambdaId` that a call names: its ordinal if the walk has met it already,
and the fallback marker otherwise.
-}
rlambdaRef : Mono.LambdaId -> RAcc -> RAcc
rlambdaRef ((Mono.AnonymousLambda home uid) as lid) ((RAcc _ it) as acc) =
    if Dict.member ( ModuleName.toComparableCanonical home, uid ) it.lambdas then
        rlambda lid acc

    else
        rfallback acc


{-| Folds in a member by its key.
-}
rmember : Mono.SpecializationRegistry -> Int -> RAcc -> RAcc
rmember reg mid =
    rkey (memberKey reg mid)


{-| Folds in a source lambda's id by its holder name, or the fallback marker if it has
none.
-}
rsrcLambda : TypeIds.SrcLambdaId -> RAcc -> RAcc
rsrcLambda lam ((RAcc _ it) as acc) =
    case Dict.get (Id.toComparable lam) it.mk.holders of
        Just holder ->
            rstr holder acc

        Nothing ->
            rfallback acc


{-| Folds in a type with what `keyTypeHash` leaves out: each type variable's ordinal and
constraint, the provenance code of a ⊤, and whether a set is partial.
-}
rtype : Mono.SpecializationRegistry -> Mono.MonoType -> RAcc -> RAcc
rtype reg t (RAcc h it) =
    case exactType reg t it of
        ( k, _, it1 ) ->
            RAcc (SH.pairW k h) it1


{-| Returns the hash `rtype` folds in for a type, whether the type has no type variable,
and the item after it.
-}
exactType : Mono.SpecializationRegistry -> Mono.MonoType -> Item -> ( ( Int, Int ), Bool, Item )
exactType reg t it =
    let
        node tag build =
            case build (RAcc (SH.wordW tag SH.initW) it) True of
                ( RAcc h it1, ground ) ->
                    ( SH.finishW h, ground, it1 )

        child ht ( RAcc h i, ground ) =
            case exactChild reg ht i of
                ( k, g, i1 ) ->
                    ( RAcc (SH.pairW k h) i1, ground && g )

        children kids ( acc, ground ) =
            List.foldl child ( rword (List.length kids) acc, ground ) kids

        lift f ( acc, ground ) =
            ( f acc, ground )
    in
    case t of
        Mono.MInt ->
            ( leaf 1, True, it )

        Mono.MFloat ->
            ( leaf 2, True, it )

        Mono.MBool ->
            ( leaf 3, True, it )

        Mono.MChar ->
            ( leaf 4, True, it )

        Mono.MString ->
            ( leaf 5, True, it )

        Mono.MUnit ->
            ( leaf 6, True, it )

        Mono.MVar id constraint ->
            let
                raw =
                    Id.toComparable id

                ( k, it1 ) =
                    case Dict.get raw it.mvars of
                        Just o ->
                            ( o, it )

                        Nothing ->
                            ( it.nextMVar, { it | mvars = Dict.insert raw it.nextMVar it.mvars, nextMVar = it.nextMVar + 1 } )

                c =
                    case constraint of
                        Mono.CEcoValue ->
                            0

                        Mono.CNumber ->
                            1
            in
            ( SH.finishW (SH.wordW k (SH.wordW c (SH.wordW 7 SH.initW))), False, it1 )

        Mono.MList inner ->
            node 8 (\acc g -> child inner ( acc, g ))

        Mono.MTuple shape ->
            node 9 (\acc g -> children (Mono.tupleToList shape) ( acc, g ))

        Mono.MRecord fields ->
            node 10
                (\acc g ->
                    Dict.foldl (\name x a -> child x (lift (rstr name) a)) ( rword (Dict.size fields) acc, g ) fields
                )

        Mono.MCustom home name args ->
            node 11 (\acc g -> children args ( acc |> rcanonical home |> rstr name, g ))

        Mono.MFunction anno args ret ->
            node 12
                (\acc g ->
                    let
                        acc1 =
                            case anno of
                                Mono.LTop code ->
                                    acc |> rword 0 |> rint code

                                Mono.LVar n ->
                                    acc |> rword 1 |> rint n

                                Mono.LSet ms ->
                                    acc |> rword 2 |> rmembers reg ms

                                Mono.LPartial ms ->
                                    acc |> rword 3 |> rmembers reg ms
                    in
                    child ret (children args ( acc1, g ))
                )


{-| Folds in the members of a set by their keys, sorted.
-}
rmembers : Mono.SpecializationRegistry -> List Int -> RAcc -> RAcc
rmembers reg ms (RAcc h it) =
    case kset (List.map (memberKey reg) ms) ( h, it.mk ) of
        ( h1, mk1 ) ->
            RAcc h1 { it | mk = mk1 }


{-| Returns `exactType` of a child type, from the memo when it is there. Only a type
without type variables is kept, since the hash of any other depends on the ordinals.
-}
exactChild : Mono.SpecializationRegistry -> Hashed Mono.MonoType -> Item -> ( ( Int, Int ), Bool, Item )
exactChild reg ht it =
    case Kv.get ht it.mk.nodeTypes of
        Just k ->
            ( k, True, it )

        Nothing ->
            case exactType reg (Hash.value ht) it of
                ( k, ground, it1 ) ->
                    if ground then
                        let
                            mk =
                                it1.mk
                        in
                        ( k, True, { it1 | mk = { mk | nodeTypes = Kv.insert ht k mk.nodeTypes } } )

                    else
                        ( k, False, it1 )


{-| Folds in a node.
-}
nodeR : Mono.SpecializationRegistry -> Mono.MonoNode -> RAcc -> RAcc
nodeR reg node acc =
    case node of
        Mono.MonoDefine e t ->
            acc |> rword 1 |> exprR reg e |> rtype reg t

        Mono.MonoTailFunc params e t ->
            acc |> rword 2 |> rlist (paramR reg) params |> exprR reg e |> rtype reg t

        Mono.MonoCtor home shape t ->
            acc |> rword 3 |> rcanonical home |> rstr shape.name |> rint shape.tag |> rlist (rtype reg) shape.fieldTypes |> rtype reg t

        Mono.MonoEnum home name tag t ->
            acc |> rword 4 |> rcanonical home |> rstr name |> rint tag |> rtype reg t

        Mono.MonoExtern t ->
            acc |> rword 5 |> rtype reg t

        Mono.MonoManagerLeaf home t ->
            acc |> rword 6 |> rcanonical home |> rtype reg t

        Mono.MonoPortIncoming e t ->
            acc |> rword 7 |> exprR reg e |> rtype reg t

        Mono.MonoPortOutgoing e t ->
            acc |> rword 8 |> exprR reg e |> rtype reg t


{-| Folds in a parameter: its name and type.
-}
paramR : Mono.SpecializationRegistry -> ( String, Mono.MonoType ) -> RAcc -> RAcc
paramR reg ( n, t ) acc =
    acc |> rname n |> rtype reg t


{-| Folds in an expression, without its source regions.
-}
exprR : Mono.SpecializationRegistry -> Mono.MonoExpr -> RAcc -> RAcc
exprR reg e acc =
    case e of
        Mono.MonoLiteral lit t ->
            acc |> rword 1 |> literalR lit |> rtype reg t

        Mono.MonoVarLocal n t ->
            acc |> rword 2 |> rname n |> rtype reg t

        Mono.MonoVarGlobal r specId t ->
            acc |> rword 3 |> rspec reg specId |> rtype reg t

        Mono.MonoVarKernel r prefix home name t ->
            acc |> rword 4 |> rstr prefix |> rstr home |> rstr name |> rtype reg t

        Mono.MonoList r es t ->
            acc |> rword 5 |> rlist (exprR reg) es |> rtype reg t

        Mono.MonoClosure info body t ->
            acc |> rword 6 |> closureInfoR reg info |> exprR reg body |> rtype reg t

        Mono.MonoCall r f args t info ->
            acc |> rword 7 |> exprR reg f |> rlist (exprR reg) args |> rtype reg t |> callInfoR reg info

        Mono.MonoTailCall n args t ->
            acc |> rword 8 |> rname n |> rlist (\( an, ae ) a -> a |> rname an |> exprR reg ae) args |> rtype reg t

        Mono.MonoIf branches final t ->
            acc |> rword 9 |> rlist (\( c, b ) a -> a |> exprR reg c |> exprR reg b) branches |> exprR reg final |> rtype reg t

        Mono.MonoLet d body t ->
            acc |> rword 10 |> defR reg d |> exprR reg body |> rtype reg t

        Mono.MonoDestruct (Mono.MonoDestructor n path dt) body t ->
            acc |> rword 11 |> rname n |> pathR reg path |> rtype reg dt |> exprR reg body |> rtype reg t

        Mono.MonoCase label root decider jumps t ->
            acc |> rword 12 |> rname label |> rname root |> deciderR reg decider |> rlist (\( i, j ) a -> a |> rint i |> exprR reg j) jumps |> rtype reg t

        Mono.MonoRecordCreate fields t ->
            acc |> rword 13 |> rlist (\( n, fe ) a -> a |> rstr n |> exprR reg fe) fields |> rtype reg t

        Mono.MonoRecordAccess rec n t ->
            acc |> rword 14 |> exprR reg rec |> rstr n |> rtype reg t

        Mono.MonoRecordUpdate rec fields t ->
            acc |> rword 15 |> exprR reg rec |> rlist (\( n, fe ) a -> a |> rstr n |> exprR reg fe) fields |> rtype reg t

        Mono.MonoTupleCreate r shape t ->
            acc |> rword 16 |> rlist (exprR reg) (Mono.tupleToList shape) |> rtype reg t

        Mono.MonoUnit ->
            rword 17 acc

        Mono.MonoAccessorValue r n t ->
            acc |> rword 18 |> rstr n |> rtype reg t


{-| Folds in a literal.
-}
literalR : Mono.Literal -> RAcc -> RAcc
literalR lit acc =
    case lit of
        Mono.LBool b ->
            acc |> rword 1 |> rbool b

        Mono.LInt i ->
            acc |> rword 2 |> rint i

        Mono.LFloat f ->
            acc |> rword 3 |> rstr (String.fromFloat f)

        Mono.LChar s ->
            acc |> rword 4 |> rstr s

        Mono.LStr s ->
            acc |> rword 5 |> rstr s


{-| Folds in a local definition.
-}
defR : Mono.SpecializationRegistry -> Mono.MonoDef -> RAcc -> RAcc
defR reg d acc =
    case d of
        Mono.MonoDef n e ->
            acc |> rword 1 |> rname n |> exprR reg e

        Mono.MonoTailDef n params body ->
            acc |> rword 2 |> rname n |> rlist (paramR reg) params |> exprR reg body


{-| Folds in what a closure expression records beside its body.
-}
closureInfoR : Mono.SpecializationRegistry -> Mono.ClosureInfo -> RAcc -> RAcc
closureInfoR reg info acc =
    acc
        |> rlambda info.lambdaId
        |> rmaybe rsrcLambda info.srcLambda
        |> rmaybe (rmember reg) info.lssMember
        |> rlist (\( n, ce, unboxed ) a -> a |> rname n |> exprR reg ce |> rbool unboxed) info.captures
        |> rlist (paramR reg) info.params
        |> rmaybe closureKindR info.closureKind
        |> rmaybe (captureAbiR reg) info.captureAbi


{-| Folds in a closure kind by its number.
-}
closureKindR : Mono.ClosureKind -> RAcc -> RAcc
closureKindR (Mono.Known (Mono.ClosureKindId k)) =
    rint k


{-| Folds in the types of a capture ABI.
-}
captureAbiR : Mono.SpecializationRegistry -> Mono.CaptureABI -> RAcc -> RAcc
captureAbiR reg abi acc =
    acc |> rlist (rtype reg) abi.captureTypes |> rlist (rtype reg) abi.paramTypes |> rtype reg abi.returnType


{-| Folds in what a call records beside its callee, arguments and type.
-}
callInfoR : Mono.SpecializationRegistry -> Mono.CallInfo -> RAcc -> RAcc
callInfoR reg info acc =
    acc
        |> rword
            (case info.callModel of
                Mono.FlattenedExternal ->
                    1

                Mono.StageCurried ->
                    2
            )
        |> rlist rint info.stageArities
        |> rbool info.isSingleStageSaturated
        |> rint info.initialRemaining
        |> rlist rint info.remainingStageArities
        |> rmaybe closureKindR info.closureKind
        |> rmaybe (captureAbiR reg) info.captureAbi
        |> rmaybe rlambdaRef info.fastEvaluator
        |> rmaybe (rspec reg) info.fastEvaluatorSpec
        |> rmaybe rint info.fastPapPrefix
        |> rword
            (case info.callKind of
                Mono.CallDirectKnownSegmentation ->
                    1

                Mono.CallDirectFlat ->
                    2

                Mono.CallGenericApply ->
                    3

                Mono.CallSegmentationUnknown ->
                    4
            )
        |> rtype reg info.evaluatorReturnType
        |> rmaybe (rtype reg) info.printType
        |> rmaybe rint info.setArity
        |> rmaybe (callbackStampR reg) info.callbackStamp


{-| Folds in a callback stamp, the code a call's callback argument is known to be.
-}
callbackStampR : Mono.SpecializationRegistry -> Mono.CallbackStamp -> RAcc -> RAcc
callbackStampR reg stamp acc =
    case stamp of
        Mono.CallbackLambda lid mspec types ->
            acc |> rword 1 |> rlambdaRef lid |> rmaybe (rspec reg) mspec |> rlist (rtype reg) types

        Mono.CallbackSpec specId ->
            acc |> rword 2 |> rspec reg specId

        Mono.CallbackPap specId types ->
            acc |> rword 3 |> rspec reg specId |> rlist (rtype reg) types


{-| Folds in the kind of container that a path step reads from.
-}
containerR : Mono.ContainerKind -> RAcc -> RAcc
containerR kind acc =
    case kind of
        Mono.ListContainer ->
            rword 1 acc

        Mono.Tuple2Container ->
            rword 2 acc

        Mono.Tuple3Container ->
            rword 3 acc

        Mono.CustomContainer n ->
            acc |> rword 4 |> rstr n


{-| Folds in the path of a destructuring, from the last step to the root.
-}
pathR : Mono.SpecializationRegistry -> Mono.MonoPath -> RAcc -> RAcc
pathR reg path acc =
    case path of
        Mono.MonoIndex i kind t rest ->
            acc |> rword 1 |> rint i |> containerR kind |> rtype reg t |> pathR reg rest

        Mono.MonoField n t rest ->
            acc |> rword 2 |> rstr n |> rtype reg t |> pathR reg rest

        Mono.MonoUnbox t rest ->
            acc |> rword 3 |> rtype reg t |> pathR reg rest

        Mono.MonoRoot n t ->
            acc |> rword 4 |> rname n |> rtype reg t


{-| Folds in the path of a decision-tree test, from the last step to the root.
-}
dtPathR : Mono.SpecializationRegistry -> Mono.MonoDtPath -> RAcc -> RAcc
dtPathR reg path acc =
    case path of
        Mono.DtRoot n t ->
            acc |> rword 1 |> rname n |> rtype reg t

        Mono.DtIndex i kind t rest ->
            acc |> rword 2 |> rint i |> containerR kind |> rtype reg t |> dtPathR reg rest

        Mono.DtUnbox t rest ->
            acc |> rword 3 |> rtype reg t |> dtPathR reg rest


{-| Folds in which form of union a tested constructor belongs to.
-}
ctorOptsR : Can.CtorOpts -> RAcc -> RAcc
ctorOptsR opts =
    rword
        (case opts of
            Can.Normal ->
                1

            Can.Enum ->
                2

            Can.Unbox ->
                3
        )


{-| Folds in a test of a decision tree's chain.
-}
testR : DTest.Test -> RAcc -> RAcc
testR test acc =
    case test of
        DTest.IsCtor home n i numAlts opts ->
            acc |> rword 1 |> rcanonical home |> rstr n |> rint (Index.toMachine i) |> rint numAlts |> ctorOptsR opts

        DTest.IsCons ->
            rword 2 acc

        DTest.IsNil ->
            rword 3 acc

        DTest.IsInt i ->
            acc |> rword 4 |> rint i

        DTest.IsChr s ->
            acc |> rword 5 |> rstr s

        DTest.IsStr s ->
            acc |> rword 6 |> rstr s

        DTest.IsBool b ->
            acc |> rword 7 |> rbool b


{-| Folds in the test of one branch of a decision tree's fan-out.
-}
fanTestR : DTest.FanTest -> RAcc -> RAcc
fanTestR test acc =
    case test of
        DTest.FCtor home n i numAlts opts ->
            acc |> rword 1 |> rcanonical home |> rstr n |> rint (Index.toMachine i) |> rint numAlts |> ctorOptsR opts

        DTest.FInt i ->
            acc |> rword 2 |> rint i

        DTest.FChr s ->
            acc |> rword 3 |> rstr s

        DTest.FStr s ->
            acc |> rword 4 |> rstr s


{-| Folds in a decision tree, with the expressions in its leaves.
-}
deciderR : Mono.SpecializationRegistry -> Mono.Decider Mono.MonoChoice -> RAcc -> RAcc
deciderR reg decider acc =
    case decider of
        Mono.Leaf choice ->
            case choice of
                Mono.Inline e ->
                    acc |> rword 1 |> exprR reg e

                Mono.Jump i ->
                    acc |> rword 2 |> rint i

        Mono.Chain (NE.Nonempty t0 ts) yes no ->
            acc
                |> rword 3
                |> rlist (\( p, t ) a -> a |> dtPathR reg p |> testR t) (t0 :: ts)
                |> deciderR reg yes
                |> deciderR reg no

        Mono.FanOut p (NE.Nonempty e0 es) fallbackD ->
            acc
                |> rword 4
                |> dtPathR reg p
                |> rlist (\( t, d ) a -> a |> fanTestR t |> deciderR reg d) (e0 :: es)
                |> deciderR reg fallbackD
