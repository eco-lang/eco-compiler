module Compiler.GenerateMlir.Slices exposing
    ( Stamp, stamp, cacheFormatVersion
    , Memo, emptyMemo
    , UnitSlices, unitSlices, descPoolKey, poolKey, contentUnitKey
    , opHash, hashBytes
    , int, sharedNames
    , nodeDigest, typeDigest, nestedDigest, entryRow, typesWithLayout
    , Asked, asksOf, linkAsks, linkMisses, withoutAsked
    , unitCacheMode
    )

{-| The MLIR generated for a part of the program can be taken from an earlier build
only if nothing that it is made from has changed. This module turns what it is made
from into a hash, so that the question becomes whether two hashes are equal.

An _output unit_ (`Compiler.GenerateMlir.Units`) is the part that is reused. Its key,
the _unit key_, is a hash of what the code of its specializations (_specs_) is
generated from. The key finds the unit's entry in the fragment cache
(`Compiler.GenerateMlir.Store`), and is written to the slice dump
(`names.slicesDump`), which shows what an edit changes and why. Both are off by
default.

The key is made of a _slice hash_ for each spec. If code generation reads something for
the spec that its slice hash does not cover, old code can be reused by mistake. The
reverse error is harmless: when a hash changes and the code would not, a reuse is missed.

A slice hash is made of these components, each hashed on its own, and the stamp:

  - `c1`, the spec's optimized node. SpecIds are written as the specs' stable
    symbols. Some parts that code generation does not read are left out, such as source
    positions, lambda sets and the ids of type variables.
  - `c2`, its identity: its symbol, its unit, and whether it is the program's `main`.
  - `c3`, its _rows_, the entries for it in six of the code generator's tables: result
    promotion, parameter promotion, hashed worker, arity-0 constant, constructor and
    list template.
  - `c4`, the _shallow entry_ of each other spec that the node or the rows refer to:
    the symbol, the signature and the rows of that spec (`Shallow`).
  - `c5`, the shallow entries of the further specs that the rows of those specs lead to.
    The body of a constant thunk (`Compiler.GenerateMlir.ConstThunks`), which is copied
    into the spec's code, is in its rows, and can refer to such specs. When the node calls
    `Bytes.encode`, whose fusion looks into the bodies of functions (`Ctx.inlineBodies`),
    those bodies are here too, for the specs reached, and are followed in the same way. With them comes which of the numbered
    local names (`nameE`) of the node and of the bodies are the same name (`sharedNames`), since each is written with numbers of its own.
  - `c5b`, the stable symbols of the closures met in the others.

The layout of a custom type is not a component. It is part of the _digest_ by which a
type is written (`typeDigest`), so a type mentioned in a component brings it along. A type
is _mentioned_ when it is written on its own: as the type of an expression, a parameter, a
capture or a step of a path, or in a row or a signature. An argument or result of a function
type that is mentioned counts as mentioned too.

The types inside a list, tuple, record or custom type that is mentioned, and those of a
constructor's fields, come without their layouts. Code that takes such a value apart has an
expression or a path step of the inner type, which is mentioned there. So a change of a
layout does not change the slice of code that only passes the type on. This takes it that
code generation reads no layout but those of mentioned types, which the value 256 of
`test.loopCheck` checks (`Compiler.GenerateMlir.Layouts`).

**The slice asks for everything that code generation reads.** While it makes the code of a unit, code generation reads the
tables of `Compiler.GenerateMlir.Context.Tables` only where the slice of the unit has asked them, and crashes on any other
read (`Compiler.IR.Mono.Reads.inSlice`). The slice alone says what is to be loaded for a unit. So a build that generates a
unit from a part of the program must always compute its slice first, also when the fragment cache and the slice dump, the two
that need the key, are off. Today every table has the whole program, and a build with both off computes no slices. The value
512 of `test.loopCheck` computes them always, and gives code generation tables with only what was asked for (`asksOf`).

The _stamp_ (`stamp`) stands for the compiler and its settings. The unit key is the
hash of the stamp, the unit's label, and the symbols and slice hashes of its specs in
symbol order.

A unit of the type descriptor pool has no specs. Its descriptors are generated in every
build, and its key (`descPoolKey`) is made from what they say of themselves, so that they
need not be encoded again. In most builds they need not even be made: the pool has a key as a
whole (`poolKey`), made from the types and layouts it describes. The link unit is generated in every build and has no key in the
cache. `contentUnitKey` makes one with its contents for the slice dump.

What is hashed is written with `Bytes.Encode` and never read back. The tags and lengths
in it are there to keep different inputs from being written as the same bytes. An Int of any size and a Float are written
exactly.

@docs Stamp, stamp, cacheFormatVersion
@docs Memo, emptyMemo
@docs UnitSlices, unitSlices, descPoolKey, poolKey, contentUnitKey
@docs opHash, hashBytes
@docs int, sharedNames
@docs nodeDigest, typeDigest, nestedDigest, entryRow, typesWithLayout
@docs Asked, asksOf, linkAsks, linkMisses, withoutAsked
@docs unitCacheMode

-}

import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.Core.Index as Index
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.Layouts as Layouts
import Compiler.GenerateMlir.Types as Types
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DTest
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Eco.Hash
import Hash
import Kv exposing (Kv)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType)
import Mlir.Pretty as Pretty
import Set exposing (Set)
import System.Crash exposing (crash)



-- ====== THE STAMP ======


{-| The version of what a slice covers and how it is encoded, which is part of the
stamp. It must be raised when either changes.
-}
cacheFormatVersion : Int
cacheFormatVersion =
    9


{-| A hash that stands for the compiler and its settings, as 32 hex digits. `stamp` says
what is in it. Code made under one stamp is not taken for code made under another.
-}
type alias Stamp =
    String


{-| Returns the stamp of this compiler with the settings `ecoConfig`: the hash of the
cache format version, `Eco.Hash.executableHash` and `Config.hash`.

`executableHash` is the build id of the compiler's executable, or the hash of its file.
On a host that has neither it is empty, and the stamp does not tell compilers apart. A
setting that `Config.hash` leaves out does not change the stamp. Neither do the two
shuffle settings of `test`, which are reset first: the output is not meant to depend on
them, and with a common stamp the cache can be used to check that.

-}
stamp : Config.EcoConfig -> Stamp
stamp ecoConfig =
    let
        test : Config.TestConfig
        test =
            ecoConfig.test
    in
    hashEncoders
        [ str "eco-mlir-cache"
        , int cacheFormatVersion
        , str Eco.Hash.executableHash
        , str (Config.hash { ecoConfig | test = { test | shuffle = 0, shuffleSolver = False } })
        ]



-- ====== HASHING ======


{-| Returns the 128-bit hash of some bytes, as 32 hex digits.
-}
hashBytes : Bytes -> String
hashBytes =
    Eco.Hash.bytes128


{-| Returns the hash of what the encoders write, one after the other.
-}
hashEncoders : List BE.Encoder -> String
hashEncoders encs =
    hashBytes (BE.encode (BE.sequence encs))


{-| Returns the hash of a top-level op, taken from its printed text.
-}
opHash : MlirOp -> String
opHash op =
    hashBytes (BE.encode (BE.string (Pretty.ppTopLevelOp op)))


{-| Returns the key of a unit of the type descriptor pool, made from the stamp, the
unit's label, and the symbol and the `shape` of each of its descriptors `descs`, in order.
Returns `Nothing` when one of the ops has no integer `shape`.

`shape` is a hash of all else in the descriptor (`Compiler.GenerateMlir.TypeTable`), and
the fragment is made from the descriptors alone. So units with one key have one fragment,
as long as no attribute is added to a descriptor after its `shape` is computed.

-}
descPoolKey : Stamp -> Units.UnitId -> List MlirOp -> Maybe String
descPoolKey stampHash unit descs =
    let
        encodeDescs : List MlirOp -> List BE.Encoder -> Maybe (List BE.Encoder)
        encodeDescs left revEncs =
            case left of
                [] ->
                    Just (List.reverse revEncs)

                op :: rest ->
                    case Dict.get "shape" op.attrs of
                        Just (IntAttr _ shape) ->
                            encodeDescs rest (int shape :: str (Units.opSymbol op) :: revEncs)

                        _ ->
                            Nothing
    in
    encodeDescs descs []
        |> Maybe.map (\encs -> hashEncoders (str stampHash :: str (Units.unitLabel unit) :: int (List.length descs) :: encs))


{-| Returns the key of the whole type descriptor pool, which can be known before a
descriptor is made. `asked` has the descriptor keys (`StableNames.typeKeyPair`) of the types
that the program's units and its runtime entries ask for.

A descriptor is made from its type and the layouts of the program's types, and so are the
further types that are described because one asked for leads to them
(`Compiler.GenerateMlir.Context.getOrCreateTypeIdForMonoType`). So the key is made from the
stamp, the keys `asked`, and the layout of every type that has one (`layoutHash`). A layout
that no descriptor has in it can so change the key for nothing. The version of the
descriptors is in the stamp.

-}
poolKey : Stamp -> Ctx.Context -> Memo -> Set ( Int, Int ) -> String
poolKey stampHash ctx memo0 asked =
    let
        ( digests, _ ) =
            Mono.layoutMapFoldl
                (\t _ ( acc, memo ) -> Tuple.mapFirst (\d -> d :: acc) (typeDigest ctx t memo))
                ( [], memo0 )
                (Layouts.laidOutTypes ctx.layouts)

        encodeAsked : List BE.Encoder
        encodeAsked =
            Set.foldr (\( a, b ) acc -> int a :: int b :: acc) [] asked
    in
    hashEncoders
        (str stampHash
            :: str "typedescs"
            :: int (Set.size asked)
            :: BE.sequence encodeAsked
            :: int (List.length digests)
            :: List.map str (List.sort digests)
        )


{-| Returns a key for a unit made from the stamp, the unit's label and the hashes of its
ops (`opHash`), in order. The fragment cache does not use it. It is what the slice dump
shows for the link unit, which has no slices.
-}
contentUnitKey : Stamp -> Units.UnitId -> List String -> String
contentUnitKey stampHash unit opHashes =
    hashEncoders (str stampHash :: str (Units.unitLabel unit) :: List.map str opHashes)


{-| Returns what the fragment cache does in this build. That is `names.unitCache`,
except that the cache is off where a unit's key does not cover its output, or where a
reused unit would leave something out:

  - in a build that keeps nothing for a later one (`incremental` off);
  - without a bundle, a unit has no fragment;
  - without a build id or hash of the running executable, the stamp does not name
    the compiler;
  - with the constructor census, code generation numbers the constructors of the
    program by position;
  - with `test.inject` the output can be wrong on purpose;
  - with `names.dump` or `names.unitsDump`, rows are written that only
    generating a unit gives.

-}
unitCacheMode : Config.EcoConfig -> Config.UnitCache
unitCacheMode ecoConfig =
    -- The first two come first so that a build without the cache does not ask for `executableHash`,
    -- which can hash the whole executable.
    if
        ecoConfig.incremental
            && (ecoConfig.names.unitCache /= Config.CacheOff)
            && Config.bundleOn ecoConfig.names
            && (Eco.Hash.executableHash /= "")
            && (ecoConfig.repr.census == Nothing)
            && (ecoConfig.test.inject == 0)
            && String.isEmpty ecoConfig.names.dump
            && String.isEmpty ecoConfig.names.unitsDump
    then
        ecoConfig.names.unitCache

    else
        Config.CacheOff



-- ====== THE UNIT ======


{-| What has been computed so far and can be used again for other specs and units of
the same program.

`types` holds the digests that `typeDigest` gives, `shapes` those without layouts, and
`nested` those of `nestedDigest`. `shallow` and `inline` hold entries by SpecId: the shallow entry of a spec, and
the entry made from its inlinable body. An entry for which something was not loaded is not kept.
`asked`, if there is one, gathers the types whose digest `typeDigest` gives for the code at hand; the entries of other specs
add theirs when a slice takes them in (`closure`).

-}
type alias Memo =
    { types : Kv Mono.MonoType String
    , shapes : Kv Mono.MonoType String
    , nested : Kv Mono.MonoType String
    , shallow : Dict Int Shallow
    , inline : Dict Int Shallow
    , asked : Maybe (Kv Mono.MonoType ())
    }


{-| The memo to start a program with.
-}
emptyMemo : Memo
emptyMemo =
    { types = Kv.empty, shapes = Kv.empty, nested = Kv.empty, shallow = Dict.empty, inline = Dict.empty, asked = Nothing }


{-| What a spec contributes to the slice of a spec that refers to it.

The shallow entry of a spec covers its symbol, signature and rows. Its inline entry
covers its symbol and its inlinable body. `refs` are the other specs referred to in what
the entry covers, and `lambdas` the symbols of the closures in it. `names` are the numbered local names (`nameE`) in the order
of the numbers that stand for them in what is hashed. The hash does not cover them, and `sharedNames` is what they are for.
`types` are the types whose layout is in the entry, if the memo gathers them (`asked`).

-}
type alias Shallow =
    { hash : String
    , refs : List Int
    , lambdas : List String
    , names : List String
    , types : List Mono.MonoType
    }


{-| The key of a unit, and the lines of the slice dump for its specs.

A line has these columns, separated by tabs: `spec`, the unit's label, the spec's
symbol, its slice hash, the components `c1`, `c2`, `c3`, `c4`, `c5` and `c5b`, and the
symbols of the specs whose bodies code generation may copy into this one, separated by
commas. `reached` has for each spec the others of which its slice has an entry, which is all that code generation reads of others for it.

-}
type alias UnitSlices =
    { key : String
    , slices : List ( String, String )
    , reached : List (Set Int)
    , rows : List String
    }


{-| Returns the key of the unit `unit` with the specs `specs`, and the memo extended.
`ctx` is the context with the code generator's tables in it. The dump lines are left
empty unless `withRows` is set.
-}
unitSlices : Bool -> Stamp -> Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> Memo -> ( Reads.Noted UnitSlices, Memo )
unitSlices withRows stampHash ctx unit specs memo0 =
    let
        label =
            Units.unitLabel unit

        step : ( Int, Mono.MonoNode ) -> { pairs : List ( String, String ), reached : List (Set Int), rows : List String, notes : Reads.Notes, memo : Memo } -> { pairs : List ( String, String ), reached : List (Set Int), rows : List String, notes : Reads.Notes, memo : Memo }
        step ( specId, node ) acc =
            let
                s : SpecSlice
                s =
                    specSlice stampHash ctx label specId node acc.notes acc.memo
            in
            { pairs = ( s.symbol, s.slice ) :: acc.pairs
            , reached = s.reached :: acc.reached
            , rows =
                if withRows then
                    String.join "\t" [ "spec", label, s.symbol, s.slice, s.c1, s.c2, s.c3, s.c4, s.c5, s.c5b, String.join "," s.bodies ] :: acc.rows

                else
                    acc.rows
            , notes = s.notes
            , memo = s.memo
            }

        all =
            List.foldl step { pairs = [], reached = [], rows = [], notes = Reads.noNotes, memo = memo0 } specs

        pairs =
            List.sortBy Tuple.first all.pairs

        key =
            hashEncoders
                (str stampHash
                    :: str label
                    :: int (List.length pairs)
                    :: List.concatMap (\( sym, sl ) -> [ str sym, str sl ]) pairs
                )
    in
    ( Reads.noted all.notes { key = key, slices = pairs, reached = all.reached, rows = List.reverse all.rows }, all.memo )


{-| Returns the custom types whose layout is in the key of the unit `unit` with the specs
`specs`. They are what `unitSlices` leaves in the memo's `types` when it starts with an
empty memo, since every type whose layout it hashes goes there.
-}
typesWithLayout : Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> Reads.Noted (Mono.LayoutMap ())
typesWithLayout ctx unit specs =
    let
        ( slices, memo ) =
            unitSlices False "" ctx unit specs emptyMemo

        types : Mono.LayoutMap ()
        types =
            Kv.foldUnordered
                (\t _ acc ->
                    case t of
                        Mono.MCustom _ _ _ ->
                            Mono.layoutMapInsert t () acc

                        _ ->
                            acc
                )
                Mono.layoutMapEmpty
                memo.types
    in
    Reads.map (\_ -> types) slices


{-| What the slice of a unit asks for, and in how many rounds.
-}
type alias Asked =
    { asks : Reads.Asks
    , rounds : Int
    }


{-| Returns what the slice of the unit `unit` with the specs `specs` asks for, and the memo extended.

It is found as a build finds it that has loaded nothing. The slice is computed on tables that have nothing, and what it asks
for is added to them, until it asks for no more. Each round can ask for more, since a row can refer to further specs. What
the memo has of other units is not used, as nothing would be asked for it.

-}
asksOf : Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> Memo -> ( Asked, Memo )
asksOf ctx unit specs memo =
    asksUntilWhole (\tables -> unitSlices False "" { ctx | tables = tables } unit specs) ctx.tables { memo | shallow = Dict.empty, inline = Dict.empty }


{-| Returns what generating the main entry asks for, and in how many rounds. It is part of the link unit, which is generated in
every build and has no slice. `flagsInit` is the init of the flags, if the program has one, which the main entry refers to.
-}
linkAsks : Ctx.Context -> Mono.MainInfo -> Maybe Int -> Asked
linkAsks ctx main flagsInit =
    Tuple.first (asksUntilWhole (linkWalk ctx main flagsInit) ctx.tables emptyMemo)


{-| Returns what generating the main entry asks for that the tables of `ctx` have not loaded, in a build that has rows for a part of the program only.
With any of these the main entry cannot be generated.
-}
linkMisses : Ctx.Context -> Mono.MainInfo -> Maybe Int -> List Reads.Asked
linkMisses ctx main flagsInit =
    Reads.toLoad (Tuple.first (linkWalk ctx main flagsInit ctx.tables emptyMemo))


{-| Walks what generating the main entry reads of the tables `tables`, and notes what it asks for.
-}
linkWalk : Ctx.Context -> Mono.MainInfo -> Maybe Int -> Ctx.Tables -> Memo -> ( Reads.Noted (), Memo )
linkWalk ctx (Mono.StaticMain mainSpec) flagsInit tables memo =
    let
        tablesCtx : Ctx.Context
        tablesCtx =
            { ctx | tables = tables }

        refs : Acc
        refs =
            emptyAcc Reads.noNotes memo
                |> symbolE tablesCtx mainSpec
                |> maybeE (specE tablesCtx) flagsInit

        cl : Closure
        cl =
            closure tablesCtx False refs.st.specs refs.st.notes refs.st.memo
    in
    ( Reads.noted cl.notes (), cl.memo )


{-| Returns the memo without the types that the slices noted for the facts (`Memo.asked`), so that the slices made with it note none.
-}
withoutAsked : Memo -> Memo
withoutAsked memo =
    { memo | asked = Nothing }


{-| Runs `walk` on the tables with what it has asked for so far, until nothing is missing.
-}
asksUntilWhole : (Ctx.Tables -> Memo -> ( Reads.Noted a, Memo )) -> Ctx.Tables -> Memo -> ( Asked, Memo )
asksUntilWhole walk tables =
    let
        go : Asked -> Memo -> ( Asked, Memo )
        go { asks, rounds } memo0 =
            let
                ( result, memo ) =
                    walk (Ctx.onlyAsked "" asks tables) memo0
            in
            case Reads.toLoad result of
                [] ->
                    ( { asks = asks, rounds = rounds + 1 }, memo )

                missing ->
                    go { asks = Reads.withAsks missing asks, rounds = rounds + 1 } memo
    in
    go { asks = Reads.noAsks, rounds = 0 }


{-| The slice hash of one spec, with the components it is made of, as the module
docstring names them. `bodies` are the symbols of the specs whose bodies code generation may
copy into this one, and `reached` all specs of which the slice has an entry. `notes` and `memo` are those given, extended.
-}
type alias SpecSlice =
    { symbol : String
    , slice : String
    , c1 : String
    , c2 : String
    , c3 : String
    , c4 : String
    , c5 : String
    , c5b : String
    , bodies : List String
    , reached : Set Int
    , notes : Reads.Notes
    , memo : Memo
    }


{-| Returns the slice of the spec `specId`, whose node is `node` and whose unit has the
label `label`.
-}
specSlice : Stamp -> Ctx.Context -> String -> Int -> Mono.MonoNode -> Reads.Notes -> Memo -> SpecSlice
specSlice stampHash ctx label specId node notes0 memo0 =
    symbolFor ctx specId
        |> Reads.andNotes notes0 (\symbol notes -> namedSlice stampHash ctx label specId symbol node notes memo0)


{-| Does what `specSlice` does for the spec with the symbol `symbol`.
-}
namedSlice : Stamp -> Ctx.Context -> String -> Int -> String -> Mono.MonoNode -> Reads.Notes -> Memo -> SpecSlice
namedSlice stampHash ctx label specId symbol node notes0 memo0 =
    let
        nodeAcc =
            nodeE ctx node (emptyAcc notes0 memo0)

        c1 =
            hashEncoders (List.reverse nodeAcc.enc)

        c2 =
            hashEncoders
                [ str symbol
                , str label
                , bool (ctx.entryMainSpec == Just specId)
                ]

        -- What code generation reads of the spec itself besides its rows is made from its node, which c1 covers.
        ownNotes =
            nodeAcc.st.notes
                |> ask (Reads.ofSpec specId ctx.tables.signatures)
                |> (if nodeAcc.st.bytesEncode then
                        ask (Reads.ofSpec specId ctx.tables.inlineBodies)

                    else
                        identity
                   )

        rowsAcc =
            rowsE ctx specId (emptyAcc ownNotes nodeAcc.st.memo)

        c3 =
            hashEncoders (List.reverse rowsAcc.enc)

        direct =
            Set.remove specId (Set.union nodeAcc.st.specs rowsAcc.st.specs)

        cl =
            closure ctx nodeAcc.st.bytesEncode direct rowsAcc.st.notes rowsAcc.st.memo

        c4 =
            hashEncoders (List.map str cl.direct)

        c5 =
            hashEncoders (sharedNames (namesInOrder nodeAcc.st) cl.inlined ++ List.map str cl.copied)

        c5b =
            hashEncoders (List.map str (List.sort (nodeAcc.st.lambdas ++ rowsAcc.st.lambdas ++ cl.lambdas)))

        slice =
            hashEncoders (List.map str [ c1, c2, c3, c4, c5, c5b, stampHash ])
    in
    { symbol = symbol, slice = slice, c1 = c1, c2 = c2, c3 = c3, c4 = c4, c5 = c5, c5b = c5b, bodies = cl.bodies, reached = cl.reached, notes = cl.notes, memo = cl.memo }


{-| What `closure` finds by following references from one spec.

`direct` are the hashes of the shallow entries of the specs it refers to itself, and
`copied` those of the other entries. `lambdas` are the symbols of the closures in both,
and `bodies` the symbols of the specs whose bodies code generation may copy. `inlined` has the inline entries among the
others, each as its hash and its `names`. `reached` are all specs with an entry. The types of the entries are added to those that the memo gathers.

-}
type alias Closure =
    { direct : List String
    , copied : List String
    , inlined : List ( String, List String )
    , lambdas : List String
    , bodies : List String
    , reached : Set Int
    , notes : Reads.Notes
    , memo : Memo
    }


{-| Follows the references from a spec that refers to the specs `direct`.

The specs an entry refers to are followed in turn. The shallow entry of a spec in `direct`
is a direct one, and that of any other spec reached is a copied one. The inline entries,
which are used only when `bytesEncode` is set, are copied ones. Both lists of hashes are
sorted.

-}
closure : Ctx.Context -> Bool -> Set Int -> Reads.Notes -> Memo -> Closure
closure ctx bytesEncode direct notes0 memo0 =
    let
        visit ref ( seen, acc ) =
            if Set.member ref seen then
                ( seen, acc )

            else
                shallowOf ctx ref acc.memo
                    |> Reads.andNotes acc.notes
                        (\( sh, memo ) notes ->
                            (if bytesEncode then
                                inlineOf ctx ref memo

                             else
                                Reads.known ( Nothing, memo )
                            )
                                |> Reads.andNotes notes (\( inl, memo1 ) -> visitEntry ref sh inl seen { acc | memo = memo1 })
                        )

        visitEntry ref sh inl seen acc notes0After =
            isConstThunk ctx ref
                |> Reads.andNotes notes0After
                    (\thunk notes ->
                        (if inl /= Nothing || thunk then
                            Reads.map (\symbol -> symbol :: acc.bodies) (symbolFor ctx ref)

                         else
                            Reads.known acc.bodies
                        )
                            |> Reads.andNotes notes (\bodies -> follow ref sh inl seen { acc | bodies = bodies })
                    )

        follow ref sh inl seen acc notes =
            let
                isDirect =
                    Set.member ref direct

                acc1 =
                    { acc
                        | direct =
                            if isDirect then
                                sh.hash :: acc.direct

                            else
                                acc.direct
                        , copied =
                            (if isDirect then
                                acc.copied

                             else
                                sh.hash :: acc.copied
                            )
                                |> (\c -> Maybe.withDefault c (Maybe.map (\i -> i.hash :: c) inl))
                        , inlined =
                            case inl of
                                Just i ->
                                    ( i.hash, i.names ) :: acc.inlined

                                Nothing ->
                                    acc.inlined
                        , notes = notes
                        , memo = gather (sh.types ++ Maybe.withDefault [] (Maybe.map .types inl)) acc.memo
                        , lambdas = sh.lambdas ++ Maybe.withDefault [] (Maybe.map .lambdas inl) ++ acc.lambdas
                    }

                next =
                    sh.refs ++ Maybe.withDefault [] (Maybe.map .refs inl)
            in
            List.foldl visit ( Set.insert ref seen, acc1 ) next

        ( reached, result ) =
            Set.foldl visit ( Set.empty, { direct = [], copied = [], inlined = [], lambdas = [], bodies = [], reached = Set.empty, notes = notes0, memo = memo0 } ) direct
    in
    { result | reached = reached, direct = List.sort result.direct, copied = List.sort result.copied, inlined = List.sort result.inlined }


{-| Returns what tells which numbered names a spec's node and the bodies that bytes fusion may look into have in common.

The node and each body are written with numbers of their own for these names, so the hashes of the parts do not tell a body
that binds the caller's `mono_inline$1` from one that binds another name in the same place. Here the names of all parts are
numbered together, first those of the node, `own`, and then those of the bodies in the order of `inlined`, and each part's names are
written with these numbers. A counter that has shifted for all of them does not change it. It is empty when no body has such a name.

-}
sharedNames : List String -> List ( String, List String ) -> List BE.Encoder
sharedNames own inlined =
    let
        number : String -> ( Dict String Int, List BE.Encoder ) -> ( Dict String Int, List BE.Encoder )
        number name ( numbers, encs ) =
            case Dict.get name numbers of
                Just k ->
                    ( numbers, int k :: encs )

                Nothing ->
                    ( Dict.insert name (Dict.size numbers) numbers, int (Dict.size numbers) :: encs )

        part : List String -> ( Dict String Int, List BE.Encoder ) -> ( Dict String Int, List BE.Encoder )
        part names ( numbers, encs ) =
            List.foldl number ( numbers, int (List.length names) :: encs ) names
    in
    if List.all (\( _, names ) -> List.isEmpty names) inlined then
        []

    else
        List.foldl (\( _, names ) acc -> part names acc) (part own ( Dict.empty, [] )) inlined
            |> Tuple.second
            |> List.reverse


{-| Returns whether `ref` is a constant thunk, whose body code generation emits at a
reference to it.
-}
isConstThunk : Ctx.Context -> Int -> Reads.Noted Bool
isConstThunk ctx ref =
    case Reads.ofSpec ref ctx.tables.constants of
        Reads.Known constant ->
            case constant of
                Ctx.ConstThunkRef _ ->
                    Reads.known True

                _ ->
                    Reads.known False

        Reads.Absent ->
            Reads.known False

        Reads.NotLoaded miss ->
            Reads.withMiss miss (Reads.known False)


{-| Returns the symbol of `specId`. It is empty when it is not loaded, which is noted. A spec
that the program does not have crashes the compile.
-}
symbolFor : Ctx.Context -> Int -> Reads.Noted String
symbolFor ctx specId =
    case Reads.ofSpec specId ctx.tables.symbols of
        Reads.Known symbol ->
            Reads.known symbol

        Reads.Absent ->
            crash ("Slices.symbolFor: MONO_005 no registry entry for SpecId " ++ String.fromInt specId)

        Reads.NotLoaded miss ->
            Reads.withMiss miss (Reads.known "")


{-| Returns the shallow entry of `ref`, from the memo if it is there, and the memo
with it.
-}
shallowOf : Ctx.Context -> Int -> Memo -> Reads.Noted ( Shallow, Memo )
shallowOf ctx ref memo =
    case Dict.get ref memo.shallow of
        Just sh ->
            Reads.known ( sh, memo )

        Nothing ->
            let
                acc =
                    emptyAcc Reads.noNotes (gathersAnew memo)
                        |> symbolE ctx ref
                        |> signatureE ctx ref
                        |> rowsE ctx ref

                entry : Reads.Noted Shallow
                entry =
                    accShallow ref acc

                -- An entry for which something was not loaded is not kept, so that a later walk asks for that again.
                memo1 : Memo
                memo1 =
                    { memo
                        | shallow = Reads.keepWhole ref entry acc.st.memo.shallow
                        , types = acc.st.memo.types
                        , shapes = acc.st.memo.shapes
                    }
            in
            Reads.map (\sh -> ( sh, memo1 )) entry


{-| Returns the inline entry of `ref`, or `Nothing` when it has no inlinable body, and
the memo with it.
-}
inlineOf : Ctx.Context -> Int -> Memo -> Reads.Noted ( Maybe Shallow, Memo )
inlineOf ctx ref memo =
    case Reads.ofSpec ref ctx.tables.inlineBodies of
        Reads.Absent ->
            Reads.known ( Nothing, memo )

        Reads.NotLoaded miss ->
            Reads.withMiss miss (Reads.known ( Nothing, memo ))

        Reads.Known ( params, body ) ->
            case Dict.get ref memo.inline of
                Just sh ->
                    Reads.known ( Just sh, memo )

                Nothing ->
                    let
                        acc =
                            emptyAcc Reads.noNotes (gathersAnew memo)
                                |> symbolE ctx ref
                                |> listE (paramE ctx) params
                                |> exprE ctx body

                        entry : Reads.Noted Shallow
                        entry =
                            accShallow ref acc

                        memo1 : Memo
                        memo1 =
                            { memo
                                | inline = Reads.keepWhole ref entry acc.st.memo.inline
                                , types = acc.st.memo.types
                                , shapes = acc.st.memo.shapes
                            }
                    in
                    Reads.map (\sh -> ( Just sh, memo1 )) entry


{-| Returns a hash of a node, as `c1` is, and the memo extended. The symbols of the closures
the node names are hashed with it.
-}
nodeDigest : Ctx.Context -> Mono.MonoNode -> Memo -> ( Reads.Noted String, Memo )
nodeDigest ctx node memo =
    let
        acc : Acc
        acc =
            nodeE ctx node (emptyAcc Reads.noNotes memo)
    in
    ( Reads.noted acc.st.notes (hashEncoders (List.reverse acc.enc)), acc.st.memo )


{-| Returns a row `entry <spec> <symbol> <shallow> <specs> <inline> <specs> <specs>`: the hashes of
the shallow and the inline entry of a spec, each with the specs it leads to, and then the specs
that its node refers to. The inline hash is `-` when the spec has no such entry.
-}
entryRow : Ctx.Context -> Int -> Mono.MonoNode -> Memo -> ( Reads.Noted String, Memo )
entryRow ctx specId node memo =
    let
        specsOf : List Int -> String
        specsOf ids =
            String.join "," (List.map String.fromInt ids)

        rowOf : String -> Shallow -> ( Maybe Shallow, Memo ) -> Reads.Notes -> ( Reads.Noted String, Memo )
        rowOf symbol shallow ( inline, memo2 ) notes =
            let
                nodeAcc : Acc
                nodeAcc =
                    nodeE ctx node (emptyAcc notes memo2)
            in
            ( String.join "\t"
                [ "entry"
                , String.fromInt specId
                , symbol
                , shallow.hash
                , specsOf shallow.refs
                , Maybe.withDefault "-" (Maybe.map .hash inline)
                , specsOf (Maybe.withDefault [] (Maybe.map .refs inline))
                , specsOf (Set.toList nodeAcc.st.specs)
                ]
                |> Reads.noted nodeAcc.st.notes
            , nodeAcc.st.memo
            )
    in
    symbolFor ctx specId
        |> Reads.andNotes Reads.noNotes
            (\symbol notes ->
                shallowOf ctx specId memo
                    |> Reads.andNotes notes
                        (\( shallow, memo1 ) notes1 -> inlineOf ctx specId memo1 |> Reads.andNotes notes1 (rowOf symbol shallow))
            )


{-| Returns the entry for `ref` made from what a walk collected, with the notes of the walk. Its `refs` do not hold
`ref` itself.
-}
accShallow : Int -> Acc -> Reads.Noted Shallow
accShallow ref acc =
    Reads.noted acc.st.notes
        { hash = hashEncoders (List.reverse acc.enc)
        , refs = Set.toList (Set.remove ref acc.st.specs)
        , lambdas = acc.st.lambdas
        , names = namesInOrder acc.st
        , types = Maybe.withDefault [] (Maybe.map (Kv.foldUnordered (\t _ types -> t :: types) []) acc.st.memo.asked)
        }


{-| Returns the memo for a walk whose types are gathered by themselves, if this one gathers any.
-}
gathersAnew : Memo -> Memo
gathersAnew memo =
    { memo | asked = Maybe.map (\_ -> Kv.empty) memo.asked }


{-| Adds types to those that the memo gathers, if it gathers any.
-}
gather : List Mono.MonoType -> Memo -> Memo
gather types memo =
    case ( types, memo.asked ) of
        ( _ :: _, Just asked ) ->
            { memo | asked = Just (List.foldl (\t acc -> Kv.insert t () acc) asked types) }

        _ ->
            memo


{-| Returns the names that `nameE` has replaced by numbers, in the order of the numbers.
-}
namesInOrder : St -> List String
namesInOrder st =
    Dict.toList st.counterNames
        |> List.sortBy Tuple.second
        |> List.map Tuple.first



-- ====== THE ACCUMULATOR ======


{-| What a walk over a part of the program has collected.

`enc` holds the encoders, newest first. The rest of the state is kept apart in `st`, so
that adding an encoder copies a record of two fields only.

-}
type alias Acc =
    { enc : List BE.Encoder
    , st : St
    }


{-| What a walk has collected beside the encoders.

`specs` are the specs referred to, and `lambdas` the symbols of the closures met.
`counterNames` numbers the local names that `nameE` replaces. `bytesEncode` is set once a
call of `Bytes.encode` has been met. `notes` has what was asked for and is not loaded.

-}
type alias St =
    { specs : Set Int
    , counterNames : Dict String Int
    , lambdas : List String
    , bytesEncode : Bool
    , notes : Reads.Notes
    , memo : Memo
    }


{-| Returns the state at the start of a walk.
-}
emptyAcc : Reads.Notes -> Memo -> Acc
emptyAcc notes memo =
    { enc = [], st = { specs = Set.empty, counterNames = Dict.empty, lambdas = [], bytesEncode = False, notes = notes, memo = memo } }


{-| Writes down what is not loaded. Nothing is added for it, since the hash is then not used.
-}
noteMiss : Reads.Miss -> Acc -> Acc
noteMiss miss acc =
    let
        st =
            acc.st
    in
    { acc | st = { st | notes = Reads.note miss st.notes } }


{-| Asks for something that code generation reads and that the hash covers in another way: it is written down if it is not loaded,
and nothing is added to the hash.
-}
ask : Reads.Read a -> Reads.Notes -> Reads.Notes
ask answer notes =
    case answer of
        Reads.Known _ ->
            notes

        Reads.Absent ->
            notes

        Reads.NotLoaded miss ->
            Reads.note miss notes


{-| Adds an encoder.
-}
put : BE.Encoder -> Acc -> Acc
put e acc =
    { acc | enc = e :: acc.enc }


{-| Encodes a string, after its length.
-}
str : String -> BE.Encoder
str s =
    BE.sequence [ BE.unsignedInt32 Bytes.LE (String.length s), BE.string s ]


{-| Encodes an Int, so that no two Ints have the same bytes.

An Int below 2^53 in size is written as a 64-bit float, which holds it exactly. Of the larger ones several have one nearest
float, so such an Int is written as infinity, which no Int gives, and then as text.

-}
int : Int -> BE.Encoder
int n =
    if n < 9007199254740992 && n > -9007199254740992 then
        BE.float64 Bytes.LE (toFloat n)

    else
        BE.sequence [ BE.float64 Bytes.LE (1 / 0), str (String.fromInt n) ]


{-| Encodes a Bool as one byte.
-}
bool : Bool -> BE.Encoder
bool b =
    BE.unsignedInt8
        (if b then
            1

         else
            0
        )


{-| Adds a one-byte tag, which tells the alternatives of a type apart.
-}
tag : Int -> Acc -> Acc
tag n =
    put (BE.unsignedInt8 n)


{-| Adds a string, as `str` encodes it.
-}
strE : String -> Acc -> Acc
strE s acc =
    { acc | enc = BE.string s :: BE.unsignedInt32 Bytes.LE (String.length s) :: acc.enc }


{-| Adds an Int, as `int` encodes it.
-}
intE : Int -> Acc -> Acc
intE n =
    put (int n)


{-| Adds a Bool.
-}
boolE : Bool -> Acc -> Acc
boolE b =
    put (bool b)


{-| Adds the length of a list, then each element by `f`.
-}
listE : (a -> Acc -> Acc) -> List a -> Acc -> Acc
listE f xs acc =
    List.foldl f (intE (List.length xs) acc) xs


{-| Adds a local name.

A name with a number from a counter (`StableNames.numberedPrefix`) is written as its position among such names
in this walk, so that a counter that has shifted does not change the slice. A slice made from several walks whose names can meet
needs `sharedNames` too.
This takes it that such a name does not show in the generated code, and that nothing in code generation follows the order of
such names as text. Where names must be put in an order, `StableNames.sortLocals` gives one that does not change with the
numbers.

-}
nameE : String -> Acc -> Acc
nameE n acc =
    case StableNames.numberedPrefix n of
        Just _ ->
            let
                st =
                    acc.st
            in
            case Dict.get n st.counterNames of
                Just k ->
                    acc |> tag 1 |> intE k

                Nothing ->
                    let
                        k =
                            Dict.size st.counterNames
                    in
                    { acc | st = { st | counterNames = Dict.insert n k st.counterNames } } |> tag 1 |> intE k

        Nothing ->
            acc |> tag 0 |> strE n


{-| Adds a tag that tells `Just` from `Nothing`, and the value by `f` if there is one.
-}
maybeE : (a -> Acc -> Acc) -> Maybe a -> Acc -> Acc
maybeE f m acc =
    case m of
        Just x ->
            f x (tag 1 acc)

        Nothing ->
            tag 0 acc



-- ====== TYPES ======


{-| Adds a type, by its digest (`typeDigest`).
-}
typeE : Ctx.Context -> Mono.MonoType -> Acc -> Acc
typeE ctx t acc =
    case primitiveDigest t of
        Just d ->
            strE d acc

        Nothing ->
            let
                st =
                    acc.st

                ( d, memo1 ) =
                    typeDigest ctx t st.memo
            in
            strE d { acc | st = { st | memo = memo1 } }


{-| Returns the digest, a letter, of a primitive type, Unit or a type variable, and
`Nothing` for any other type. A type variable is known by its constraint alone.
-}
primitiveDigest : Mono.MonoType -> Maybe String
primitiveDigest t =
    case t of
        Mono.MInt ->
            Just "i"

        Mono.MFloat ->
            Just "f"

        Mono.MBool ->
            Just "b"

        Mono.MChar ->
            Just "c"

        Mono.MString ->
            Just "s"

        Mono.MUnit ->
            Just "u"

        Mono.MVar _ Mono.CEcoValue ->
            Just "v"

        Mono.MVar _ Mono.CNumber ->
            Just "n"

        _ ->
            Nothing


{-| Returns the digest of `t`, from the memo if it is there, and the memo with it.

Unless `primitiveDigest` gives it, the digest is a hash of the type's structure, made
from the digests of the types in it. A custom type counts by its home, name and arguments,
and by its layout (`layoutHash`). A function type counts without its lambda set.

The layouts in it are that of `t` itself and, when `t` is a function type, those of its
arguments and result, by the same rule. Code generation takes function types apart, and may
read the layout of a part that is mentioned nowhere else. The types inside a list, tuple,
record or custom type count without their layouts (`shapeDigest`).

-}
typeDigest : Ctx.Context -> Mono.MonoType -> Memo -> ( String, Memo )
typeDigest ctx t memo =
    case memo.asked of
        Nothing ->
            digestWith (OwnLayout ctx) t memo

        Just asked ->
            digestWith (OwnLayout ctx)
                t
                (if Kv.member t asked then
                    memo

                 else
                    { memo | asked = Just (Kv.insert t () asked) }
                )


{-| Returns a digest of `t` with the layout of every type in it, at any depth but in the
fields of constructors, and the memo with it. No slice has it. It is for comparing what is
known of the types themselves (`Compiler.Pipeline.StageDump`).
-}
nestedDigest : Ctx.Context -> Mono.MonoType -> Memo -> ( String, Memo )
nestedDigest ctx t memo =
    digestWith (NestedLayouts ctx) t memo


{-| Returns the digest of `t` without layouts, and the memo with it. It is for the types
inside another type, and for the fields of a constructor. A recursive type has itself in a
field, so a layout made from layouts would never end.
-}
shapeDigest : Mono.MonoType -> Memo -> ( String, Memo )
shapeDigest t memo =
    digestWith NoLayout t memo


{-| Which layouts a digest has in it: none, those that `typeDigest` describes, or those
that `nestedDigest` does.
-}
type Cover
    = NoLayout
    | OwnLayout Ctx.Context
    | NestedLayouts Ctx.Context


{-| Returns the digest of `t` with the layouts that `cover` says, and the memo with it.
-}
digestWith : Cover -> Mono.MonoType -> Memo -> ( String, Memo )
digestWith cover t memo =
    let
        table : Memo -> Kv Mono.MonoType String
        table m =
            case cover of
                NoLayout ->
                    m.shapes

                OwnLayout _ ->
                    m.types

                NestedLayouts _ ->
                    m.nested

        -- What the types inside a list, tuple, record or custom type are digested with.
        inside : Cover
        inside =
            case cover of
                OwnLayout _ ->
                    NoLayout

                _ ->
                    cover
    in
    case primitiveDigest t of
        Just d ->
            ( d, memo )

        Nothing ->
            case Kv.get t (table memo) of
                Just d ->
                    ( d, memo )

                Nothing ->
                    let
                        children childCover ts m0 =
                            List.foldr
                                (\c ( ds, m ) ->
                                    let
                                        ( d, m1 ) =
                                            digestWith childCover (Hash.value c) m
                                    in
                                    ( str d :: ds, m1 )
                                )
                                ( [], m0 )
                                ts

                        withCount ( ds, m ) =
                            ( int (List.length ds) :: ds, m )

                        ( encs, memo1 ) =
                            case t of
                                Mono.MList e ->
                                    Tuple.mapFirst ((::) (BE.unsignedInt8 7)) (withCount (children inside [ e ] memo))

                                Mono.MTuple shape ->
                                    Tuple.mapFirst ((::) (BE.unsignedInt8 8)) (withCount (children inside (Mono.tupleToList shape) memo))

                                Mono.MRecord fields ->
                                    Tuple.mapFirst (\ds -> BE.unsignedInt8 9 :: List.map str (Dict.keys fields) ++ ds) (withCount (children inside (Dict.values fields) memo))

                                Mono.MCustom (ModuleName.Canonical ( author, project ) moduleName) name args ->
                                    let
                                        ( ds, m1 ) =
                                            withCount (children inside args memo)

                                        ( lay, m2 ) =
                                            case cover of
                                                NoLayout ->
                                                    ( "", m1 )

                                                OwnLayout ctx ->
                                                    layoutHash ctx t m1

                                                NestedLayouts ctx ->
                                                    layoutHash ctx t m1
                                    in
                                    ( BE.unsignedInt8 10 :: str author :: str project :: str moduleName :: str name :: str lay :: ds, m2 )

                                Mono.MFunction _ args result ->
                                    Tuple.mapFirst ((::) (BE.unsignedInt8 11)) (withCount (children cover (args ++ [ result ]) memo))

                                _ ->
                                    ( [ BE.unsignedInt8 0 ], memo )

                        digest =
                            hashEncoders encs
                    in
                    case cover of
                        NoLayout ->
                            ( digest, { memo1 | shapes = Kv.insert t digest memo1.shapes } )

                        OwnLayout _ ->
                            ( digest, { memo1 | types = Kv.insert t digest memo1.types } )

                        NestedLayouts _ ->
                            ( digest, { memo1 | nested = Kv.insert t digest memo1.nested } )


{-| Adds the name of a module, with its package.
-}
canonicalE : ModuleName.Canonical -> Acc -> Acc
canonicalE (ModuleName.Canonical ( author, project ) moduleName) acc =
    acc |> strE author |> strE project |> strE moduleName


{-| Returns the hash of how the custom type `t` is represented, and the memo extended.
It covers the shapes of its constructors, those from before wrapper types were erased,
whether it was erased itself, and how it is represented if it is nullable or tagged.
-}
layoutHash : Ctx.Context -> Mono.MonoType -> Memo -> ( String, Memo )
layoutHash ctx t memo0 =
    let
        entry : Layouts.Entry
        entry =
            Layouts.entryOf t ctx.layouts

        shapeE ft a =
            let
                st =
                    a.st

                ( d, m ) =
                    shapeDigest ft st.memo
            in
            strE d { a | st = { st | memo = m } }

        shapesE shapes =
            listE (\sh a -> a |> strE sh.name |> intE sh.tag |> listE shapeE sh.fieldTypes) shapes

        laid =
            emptyAcc Reads.noNotes memo0
                |> maybeE shapesE entry.ctorShapes
                |> maybeE shapesE entry.printShapes
                |> boolE entry.erased
                |> maybeE (\n a -> a |> strE n.nullCtor |> strE n.valueCtor |> boolE n.nullFirst |> nullWordE n.nullWord) entry.nullable
                |> maybeE (listE (\( n, form ) a -> a |> strE n |> tagFormE form)) entry.tagged
    in
    ( hashEncoders (List.reverse laid.enc), laid.st.memo )


{-| Adds a null word.
-}
nullWordE : Mono.NullWord -> Acc -> Acc
nullWordE w acc =
    acc |> boolE w.nullCons |> intE w.index


{-| Adds the form a constructor of a tagged union takes.
-}
tagFormE : Mono.TagForm -> Acc -> Acc
tagFormE form =
    tag
        (case form of
            Mono.TagNullary ->
                1

            Mono.TagBare ->
                2

            Mono.TagBoxed ->
                3
        )



-- ====== TABLE ROWS ======


{-| Adds the rows of `specId`: for each table that `c3` in the module docstring lists,
the entry for it, or a tag that there is none.
-}
rowsE : Ctx.Context -> Int -> Acc -> Acc
rowsE ctx specId acc =
    let
        tables : Ctx.Tables
        tables =
            ctx.tables
    in
    acc
        |> readE (sretE ctx) (Reads.ofSpec specId tables.structReturn)
        |> readE (\p a -> listE (maybeE (slotPlanE ctx)) p.paramPlans a) (Reads.ofSpec specId tables.paramSplit)
        |> readE (hashedE ctx) (Reads.ofSpec specId tables.hashed)
        |> readE (arity0E ctx) (Reads.ofSpec specId tables.constants)
        |> readE (ctorShapeE ctx) (Reads.ofSpec specId tables.constructors)
        |> readE (listTemplateE ctx) (Reads.ofSpec specId tables.listTemplates)


{-| Adds what a table has for a spec, as `maybeE` does.
-}
readE : (a -> Acc -> Acc) -> Reads.Read a -> Acc -> Acc
readE f answer acc =
    case answer of
        Reads.Known a ->
            maybeE f (Just a) acc

        Reads.Absent ->
            maybeE f Nothing acc

        Reads.NotLoaded miss ->
            noteMiss miss acc


{-| Adds the result promotion of a spec.
-}
sretE : Ctx.Context -> Ctx.SretInfo -> Acc -> Acc
sretE ctx info acc =
    acc
        |> tupleLayoutE ctx info.layout
        |> listE mlirTypeE (Mono.tupleToList info.slotTypes)
        |> maybeE (ctorShapeE ctx) info.ctor


{-| Adds the layout of a tuple.
-}
tupleLayoutE : Ctx.Context -> Types.TupleLayout -> Acc -> Acc
tupleLayoutE ctx layout acc =
    acc
        |> intE layout.unboxedBitmap
        |> listE (\( t, unboxed ) a -> a |> typeE ctx t |> boolE unboxed) (Mono.tupleToList layout.elements)


{-| Adds the promotion of one parameter.
-}
slotPlanE : Ctx.Context -> Ctx.SlotPlan -> Acc -> Acc
slotPlanE ctx plan acc =
    (case plan.spec of
        Ctx.SplitTuple layout ->
            acc |> tag 1 |> tupleLayoutE ctx layout

        Ctx.SplitCtor layout ->
            acc
                |> tag 2
                |> strE layout.name
                |> intE layout.tag
                |> listE (\f a -> a |> strE f.name |> intE f.index |> typeE ctx f.monoType |> boolE f.isUnboxed) layout.fields
    )
        |> listE mlirTypeE plan.slotTypes


{-| Adds an MLIR type, by its text.
-}
mlirTypeE : MlirType -> Acc -> Acc
mlirTypeE t =
    strE (Types.mlirTypeToString t)


{-| Adds the template of a hashed worker, without its source region.
-}
hashedE : Ctx.Context -> HashedSpine.Template -> Acc -> Acc
hashedE ctx template acc =
    acc |> exprE ctx template.func |> typeE ctx template.resultType |> callInfoE ctx template.callInfo


{-| Adds what a reference to an arity-0 spec emits. For a constant thunk that is its
body, so the specs the body refers to are collected.
-}
arity0E : Ctx.Context -> Ctx.Arity0Ref -> Acc -> Acc
arity0E ctx ref acc =
    case ref of
        Ctx.NullWordRef w ->
            acc |> tag 1 |> nullWordE w

        Ctx.NullConsRef t ->
            acc |> tag 2 |> intE t

        Ctx.ConstCtorRef ->
            tag 3 acc

        Ctx.ConstThunkRef body ->
            acc |> tag 4 |> exprE ctx body


{-| Adds the shape of a constructor.
-}
ctorShapeE : Ctx.Context -> Mono.CtorShape -> Acc -> Acc
ctorShapeE ctx sh acc =
    acc |> strE sh.name |> intE sh.tag |> listE (typeE ctx) sh.fieldTypes


{-| Adds the list template of a spec.
-}
listTemplateE : Ctx.Context -> ListTemplate.Info -> Acc -> Acc
listTemplateE ctx info acc =
    acc
        |> strE (listOpName info.op)
        |> maybeE (callbackStampE ctx) info.callee
        |> intE info.elemKind
        |> intE info.resultKind


{-| Returns a name for a list operation, different for each.
-}
listOpName : ListTemplate.Op -> String
listOpName op =
    case op of
        ListTemplate.TMap ->
            "map"

        ListTemplate.TIndexedMap ->
            "indexedMap"

        ListTemplate.TFilter ->
            "filter"

        ListTemplate.TFilterMap ->
            "filterMap"

        ListTemplate.TFoldl ->
            "foldl"

        ListTemplate.TFoldr ->
            "foldr"

        ListTemplate.TAny ->
            "any"

        ListTemplate.TAll ->
            "all"

        ListTemplate.TLength ->
            "length"

        ListTemplate.TReverse ->
            "reverse"

        ListTemplate.TAppend ->
            "append"

        ListTemplate.TConcat ->
            "concat"

        ListTemplate.TTake ->
            "take"

        ListTemplate.TDrop ->
            "drop"


{-| Adds the signature of `specId`, or a tag that it has none.
-}
signatureE : Ctx.Context -> Int -> Acc -> Acc
signatureE ctx specId =
    readE
        (\sig acc -> acc |> listE (typeE ctx) sig.paramTypes |> typeE ctx sig.returnType |> boolE sig.evaluatorBoxesAll)
        (Reads.ofSpec specId ctx.tables.signatures)



-- ====== NODES ======


{-| Adds a reference to a spec, by its symbol, and collects the spec. The global and the type of the spec are asked for as well,
since code generation looks at the global of a function that is called or named. The number at the end of the symbol is the hash
of the two.
-}
specE : Ctx.Context -> Int -> Acc -> Acc
specE ctx specId acc =
    let
        st =
            acc.st
    in
    symbolE ctx specId { acc | st = { st | specs = Set.insert specId st.specs, notes = ask (Reads.ofSpec specId ctx.tables.keys) st.notes } }


{-| Adds the symbol of a spec.
-}
symbolE : Ctx.Context -> Int -> Acc -> Acc
symbolE ctx specId acc =
    case Reads.ofSpec specId ctx.tables.symbols of
        Reads.Known symbol ->
            strE symbol acc

        Reads.Absent ->
            crash ("Slices.symbolE: MONO_005 no registry entry for SpecId " ++ String.fromInt specId)

        Reads.NotLoaded miss ->
            noteMiss miss acc


{-| Adds a closure's identity: its stable symbol, which is also collected, or its home
module and number when it has none.
-}
lambdaE : Ctx.Context -> Mono.LambdaId -> Acc -> Acc
lambdaE ctx (Mono.AnonymousLambda home uid) acc =
    let
        unnamed : Acc -> Acc
        unnamed a =
            a |> tag 2 |> canonicalE home |> intE uid
    in
    case ctx.tables.lambdaSymbols of
        Nothing ->
            unnamed acc

        Just symbols ->
            case Reads.ofLambda uid symbols of
                Reads.Known sym ->
                    let
                        st =
                            acc.st
                    in
                    { acc | st = { st | lambdas = sym :: st.lambdas } } |> tag 1 |> strE sym

                Reads.Absent ->
                    unnamed acc

                Reads.NotLoaded miss ->
                    noteMiss miss acc


{-| Adds the node of a spec.
-}
nodeE : Ctx.Context -> Mono.MonoNode -> Acc -> Acc
nodeE ctx node acc =
    case node of
        Mono.MonoDefine e t ->
            acc |> tag 1 |> exprE ctx e |> typeE ctx t

        Mono.MonoTailFunc params e t ->
            acc |> tag 2 |> listE (paramE ctx) params |> exprE ctx e |> typeE ctx t

        Mono.MonoCtor home shape t ->
            acc |> tag 3 |> canonicalE home |> ctorShapeE ctx shape |> typeE ctx t

        Mono.MonoEnum home name tg t ->
            acc |> tag 4 |> canonicalE home |> strE name |> intE tg |> typeE ctx t

        Mono.MonoExtern t ->
            acc |> tag 5 |> typeE ctx t

        Mono.MonoManagerLeaf home t ->
            acc |> tag 6 |> canonicalE home |> typeE ctx t

        Mono.MonoPortIncoming e t ->
            acc |> tag 7 |> exprE ctx e |> typeE ctx t

        Mono.MonoPortOutgoing e t ->
            acc |> tag 8 |> exprE ctx e |> typeE ctx t


{-| Adds a parameter, with its type.
-}
paramE : Ctx.Context -> ( String, Mono.MonoType ) -> Acc -> Acc
paramE ctx ( n, t ) acc =
    acc |> nameE n |> typeE ctx t


{-| Adds an expression, and collects the specs and closures in it and whether it calls
`Bytes.encode`. Source regions are left out.
-}
exprE : Ctx.Context -> Mono.MonoExpr -> Acc -> Acc
exprE ctx e acc =
    case e of
        Mono.MonoLiteral lit t ->
            acc |> tag 1 |> literalE lit |> typeE ctx t

        Mono.MonoVarLocal n t ->
            acc |> tag 2 |> nameE n |> typeE ctx t

        Mono.MonoVarGlobal _ specId t ->
            acc |> tag 3 |> specE ctx specId |> typeE ctx t

        Mono.MonoVarKernel _ prefix home name t ->
            acc |> tag 4 |> strE prefix |> strE home |> strE name |> typeE ctx t

        Mono.MonoList _ es t ->
            acc |> tag 5 |> listE (exprE ctx) es |> typeE ctx t

        Mono.MonoClosure info body t ->
            acc |> tag 6 |> closureInfoE ctx info |> exprE ctx body |> typeE ctx t

        Mono.MonoCall _ f args t info ->
            noteBytesEncode ctx f acc
                |> tag 7
                |> exprE ctx f
                |> listE (exprE ctx) args
                |> typeE ctx t
                |> callInfoE ctx info

        Mono.MonoTailCall n args t ->
            acc |> tag 8 |> nameE n |> listE (\( an, ae ) a -> a |> nameE an |> exprE ctx ae) args |> typeE ctx t

        Mono.MonoIf branches final t ->
            acc |> tag 9 |> listE (\( c, b ) a -> a |> exprE ctx c |> exprE ctx b) branches |> exprE ctx final |> typeE ctx t

        Mono.MonoLet d body t ->
            acc |> tag 10 |> defE ctx d |> exprE ctx body |> typeE ctx t

        Mono.MonoDestruct (Mono.MonoDestructor n path dt) body t ->
            acc |> tag 11 |> nameE n |> pathE ctx path |> typeE ctx dt |> exprE ctx body |> typeE ctx t

        Mono.MonoCase label root decider jumps t ->
            acc |> tag 12 |> nameE label |> nameE root |> deciderE ctx decider |> listE (\( i, j ) a -> a |> intE i |> exprE ctx j) jumps |> typeE ctx t

        Mono.MonoRecordCreate fields t ->
            acc |> tag 13 |> listE (\( n, fe ) a -> a |> strE n |> exprE ctx fe) fields |> typeE ctx t

        Mono.MonoRecordAccess rec n t ->
            acc |> tag 14 |> exprE ctx rec |> strE n |> typeE ctx t

        Mono.MonoRecordUpdate rec fields t ->
            acc |> tag 15 |> exprE ctx rec |> listE (\( n, fe ) a -> a |> strE n |> exprE ctx fe) fields |> typeE ctx t

        Mono.MonoTupleCreate _ shape t ->
            acc |> tag 16 |> listE (exprE ctx) (Mono.tupleToList shape) |> typeE ctx t

        Mono.MonoUnit ->
            tag 17 acc

        Mono.MonoAccessorValue _ n t ->
            acc |> tag 18 |> strE n |> typeE ctx t


{-| Records that `f` is called, if it is `Bytes.Encode.encode`, as the elm/bytes global or as
the kernel function it stands for.
-}
noteBytesEncode : Ctx.Context -> Mono.MonoExpr -> Acc -> Acc
noteBytesEncode ctx f acc =
    let
        st : St
        st =
            acc.st

        met : Acc
        met =
            { acc | st = { st | bytesEncode = True } }
    in
    case f of
        Mono.MonoVarKernel _ _ "Bytes" "encode" _ ->
            met

        Mono.MonoVarGlobal _ specId _ ->
            case Reads.ofSpec specId ctx.tables.keys of
                Reads.Known ( global, _ ) ->
                    case global of
                        Mono.Global (ModuleName.Canonical pkg moduleName) name ->
                            if pkg == Pkg.bytes && moduleName == "Bytes.Encode" && name == "encode" then
                                met

                            else
                                acc

                        Mono.Accessor _ ->
                            acc

                Reads.Absent ->
                    acc

                Reads.NotLoaded miss ->
                    noteMiss miss acc

        _ ->
            acc


{-| Adds a literal. A Float is written as its text.
-}
literalE : Mono.Literal -> Acc -> Acc
literalE lit acc =
    case lit of
        Mono.LBool b ->
            acc |> tag 1 |> boolE b

        Mono.LInt i ->
            acc |> tag 2 |> intE i

        Mono.LFloat f ->
            acc |> tag 3 |> put (BE.float64 Bytes.LE f)

        Mono.LChar s ->
            acc |> tag 4 |> strE s

        Mono.LStr s ->
            acc |> tag 5 |> strE s


{-| Adds a `let` definition.
-}
defE : Ctx.Context -> Mono.MonoDef -> Acc -> Acc
defE ctx d acc =
    case d of
        Mono.MonoDef n e ->
            acc |> tag 1 |> nameE n |> exprE ctx e

        Mono.MonoTailDef n params body ->
            acc |> tag 2 |> nameE n |> listE (paramE ctx) params |> exprE ctx body


{-| Adds a closure's `ClosureInfo`, without the source lambda and the lambda-set member.
-}
closureInfoE : Ctx.Context -> Mono.ClosureInfo -> Acc -> Acc
closureInfoE ctx info acc =
    acc
        |> lambdaE ctx info.lambdaId
        |> listE (\( n, ce, unboxed ) a -> a |> nameE n |> exprE ctx ce |> boolE unboxed) info.captures
        |> listE (paramE ctx) info.params
        |> maybeE closureKindE info.closureKind
        |> maybeE (captureAbiE ctx) info.captureAbi


{-| Adds a closure kind.
-}
closureKindE : Mono.ClosureKind -> Acc -> Acc
closureKindE (Mono.Known (Mono.ClosureKindId k)) =
    intE k


{-| Adds the types of a closure's captures, parameters and result.
-}
captureAbiE : Ctx.Context -> Mono.CaptureABI -> Acc -> Acc
captureAbiE ctx abi acc =
    acc |> listE (typeE ctx) abi.captureTypes |> listE (typeE ctx) abi.paramTypes |> typeE ctx abi.returnType


{-| Adds a call's `CallInfo`. The field `closureKind` is left out, because code generation
reads it on a closure (`ClosureInfo`) and not on a call.
-}
callInfoE : Ctx.Context -> Mono.CallInfo -> Acc -> Acc
callInfoE ctx info acc =
    acc
        |> tag
            (case info.callModel of
                Mono.FlattenedExternal ->
                    1

                Mono.StageCurried ->
                    2
            )
        |> listE intE info.stageArities
        |> boolE info.isSingleStageSaturated
        |> intE info.initialRemaining
        |> listE intE info.remainingStageArities
        |> maybeE (captureAbiE ctx) info.captureAbi
        |> maybeE (\lid a -> fastRefE ctx lid info.fastEvaluatorSpec a) info.fastEvaluator
        |> maybeE (specE ctx)
            (if info.fastEvaluator == Nothing then
                info.fastEvaluatorSpec

             else
                Nothing
            )
        |> maybeE intE info.fastPapPrefix
        |> tag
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
        |> typeE ctx info.evaluatorReturnType
        |> maybeE (typeE ctx) info.printType
        |> maybeE intE info.setArity
        |> maybeE (callbackStampE ctx) info.callbackStamp


{-| Adds a reference to a closure's code: by the spec when one is given, and otherwise by
the lambda. The lambda id is not written beside a spec, because code generation does not
read it then, and the lambda may have no symbol.
-}
fastRefE : Ctx.Context -> Mono.LambdaId -> Maybe Int -> Acc -> Acc
fastRefE ctx lid maybeSpec acc =
    case maybeSpec of
        Just specId ->
            acc |> tag 1 |> specE ctx specId

        Nothing ->
            acc |> tag 2 |> lambdaE ctx lid


{-| Adds what the optimizer proved about a callback.
-}
callbackStampE : Ctx.Context -> Mono.CallbackStamp -> Acc -> Acc
callbackStampE ctx stampV acc =
    case stampV of
        Mono.CallbackLambda lid mspec types ->
            acc |> tag 1 |> fastRefE ctx lid mspec |> listE (typeE ctx) types

        Mono.CallbackSpec specId ->
            acc |> tag 2 |> specE ctx specId

        Mono.CallbackPap specId types ->
            acc |> tag 3 |> specE ctx specId |> listE (typeE ctx) types


{-| Adds the kind of container a path step reads from.
-}
containerE : Mono.ContainerKind -> Acc -> Acc
containerE kind acc =
    case kind of
        Mono.ListContainer ->
            tag 1 acc

        Mono.Tuple2Container ->
            tag 2 acc

        Mono.Tuple3Container ->
            tag 3 acc

        Mono.CustomContainer n ->
            acc |> tag 4 |> strE n


{-| Adds the path of a destructuring.
-}
pathE : Ctx.Context -> Mono.MonoPath -> Acc -> Acc
pathE ctx path acc =
    case path of
        Mono.MonoIndex i kind t rest ->
            acc |> tag 1 |> intE i |> containerE kind |> typeE ctx t |> pathE ctx rest

        Mono.MonoField n t rest ->
            acc |> tag 2 |> strE n |> typeE ctx t |> pathE ctx rest

        Mono.MonoUnbox t rest ->
            acc |> tag 3 |> typeE ctx t |> pathE ctx rest

        Mono.MonoRoot n t ->
            acc |> tag 4 |> nameE n |> typeE ctx t


{-| Adds a path of a decision tree.
-}
dtPathE : Ctx.Context -> Mono.MonoDtPath -> Acc -> Acc
dtPathE ctx path acc =
    case path of
        Mono.DtRoot n t ->
            acc |> tag 1 |> nameE n |> typeE ctx t

        Mono.DtIndex i kind t rest ->
            acc |> tag 2 |> intE i |> containerE kind |> typeE ctx t |> dtPathE ctx rest

        Mono.DtUnbox t rest ->
            acc |> tag 3 |> typeE ctx t |> dtPathE ctx rest


{-| Adds how the constructors of a type are represented in patterns.
-}
ctorOptsE : Can.CtorOpts -> Acc -> Acc
ctorOptsE opts =
    tag
        (case opts of
            Can.Normal ->
                1

            Can.Enum ->
                2

            Can.Unbox ->
                3
        )


{-| Adds a test of a decision tree's chain.
-}
testE : DTest.Test -> Acc -> Acc
testE test acc =
    case test of
        DTest.IsCtor home n i numAlts opts ->
            acc |> tag 1 |> canonicalE home |> strE n |> intE (Index.toMachine i) |> intE numAlts |> ctorOptsE opts

        DTest.IsCons ->
            tag 2 acc

        DTest.IsNil ->
            tag 3 acc

        DTest.IsInt i ->
            acc |> tag 4 |> intE i

        DTest.IsChr s ->
            acc |> tag 5 |> strE s

        DTest.IsStr s ->
            acc |> tag 6 |> strE s

        DTest.IsBool b ->
            acc |> tag 7 |> boolE b


{-| Adds a test of a decision tree's fan-out.
-}
fanTestE : DTest.FanTest -> Acc -> Acc
fanTestE test acc =
    case test of
        DTest.FCtor home n i numAlts opts ->
            acc |> tag 1 |> canonicalE home |> strE n |> intE (Index.toMachine i) |> intE numAlts |> ctorOptsE opts

        DTest.FInt i ->
            acc |> tag 2 |> intE i

        DTest.FChr s ->
            acc |> tag 3 |> strE s

        DTest.FStr s ->
            acc |> tag 4 |> strE s


{-| Adds a decision tree, with the expressions in its leaves.
-}
deciderE : Ctx.Context -> Mono.Decider Mono.MonoChoice -> Acc -> Acc
deciderE ctx decider acc =
    case decider of
        Mono.Leaf choice ->
            case choice of
                Mono.Inline e ->
                    acc |> tag 1 |> exprE ctx e

                Mono.Jump i ->
                    acc |> tag 2 |> intE i

        Mono.Chain (NE.Nonempty t0 ts) yes no ->
            acc
                |> tag 3
                |> listE (\( p, t ) a -> a |> dtPathE ctx p |> testE t) (t0 :: ts)
                |> deciderE ctx yes
                |> deciderE ctx no

        Mono.FanOut p (NE.Nonempty e0 es) fallbackD ->
            acc
                |> tag 4
                |> dtPathE ctx p
                |> listE (\( t, d ) a -> a |> fanTestE t |> deciderE ctx d) (e0 :: es)
                |> deciderE ctx fallbackD
