module Compiler.GenerateMlir.Slices exposing
    ( Stamp, stamp, cacheFormatVersion
    , Memo, emptyMemo
    , UnitSlices, unitSlices, contentUnitKey
    , opHash, hashBytes
    )

{-| Fingerprints and slices for the fragment cache
(plans/incremental-front-end-04-mlir-fragment-cache.md, "The reuse check:
slices", step C3). They key the fragment cache (`Compiler.GenerateMlir.Store`),
which is off by default, and are written to the slice dump
(`names.slicesDump`), to see what an edit regenerates and why.

A spec's **slice hash** is a hash of everything its code generation can read,
in the plan's components:

1.  its optimized node, with every SpecId written as the spec's stable symbol,
    every closure by its stable lambda symbol, and no source position (code
    generation passes regions through but never writes them), no lambda-set
    annotation, type-variable id, source-lambda id or LSS member id (code
    generation reads none of them);
2.  its identity: symbol, unit, and whether it is the program's `main`;
3.  its own rows in the code-generation tables: struct-return, parameter-split,
    hashed worker, arity-0 constant (which kind, and its payload: a constant
    thunk's body), constructor, list template;
4.  for every spec its node or rows reference, its "shallow" entry: symbol,
    signature and the same rows (`Shallow`);
5.  the bodies code generation copies into it, transitively: the shallow
    entries of the specs referenced by the rows of the specs in 4 (a constant
    thunk's body is emitted at each reference), and so on; and, when the node
    calls `Bytes.encode` (bytes encoder fusion), the inlinable bodies
    (`Ctx.inlineBodies`) of every spec reached, likewise;
    5b. the stable symbols of the closures in 1, 3, 4 and 5 (a closure's symbol
    comes from its owner's final body). The kernel declarations a unit emits
    are a function of its nodes and of the compiler (gc-leaf is a function of
    the symbol since C2), so 1 and the stamp cover them;
6.  the layout of every custom type: constructor shapes, constructors before
    erasure, erasure, nullable and tagged representation. It is part of each
    type's digest (`typeDigest`), so every mention of a type in 1, 3, 4 and 5
    carries it. The descriptors themselves are in the descriptor pool's
    units, which are content-keyed;
7.  the stamp (`stamp`).

The **unit key** is the hash of the stamp, the unit's label and the sorted list
of (symbol, slice hash) of its specs. A slice hash is an action key, a hash of
inputs: two slices that generate the same code only cost a missed reuse. The
type descriptor pool's units and the link unit are regenerated on every build
and keyed by their content (`contentUnitKey`).

Each component is encoded with `Bytes.Encode` and hashed with
`Eco.Hash.bytes128` (128 bits; D4). The encoder is one-way: it only has to
write different bytes for different inputs, which the tags before every
constructor and the lengths before every list and string ensure. A type is
written as its digest, a hash of its children's digests, computed once per
distinct type and build (`Memo`); a referenced spec's entry likewise.

@docs Stamp, stamp, cacheFormatVersion
@docs Memo, emptyMemo
@docs UnitSlices, unitSlices, contentUnitKey
@docs opHash, hashBytes

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.Core.Index as Index
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.Types as Types
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DTest
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Eco.Hash
import Hash
import Kv exposing (Kv)
import Mlir.Mlir exposing (MlirOp, MlirType)
import Mlir.Pretty as Pretty
import Set exposing (Set)



-- ====== THE STAMP ======


{-| The version of the cache's key format: bump it whenever what a slice
covers or how it is encoded changes.
-}
cacheFormatVersion : Int
cacheFormatVersion =
    1


{-| Component 7: the compiler's build id (`Eco.Hash.executableHash`, empty on
the JS and JVM hosts, where the cache is off), `Config.hash` (which covers the
mode and every artifact-affecting setting), and the cache format version. The
seeds of the order-shuffle gate are left out of it: the output must not depend
on them (MONO\_039), so a unit stored under one is the unit under another, and
the gate can check just that.
-}
type alias Stamp =
    String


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


{-| The 128-bit hash of some bytes, as 32 hex digits. -}
hashBytes : Bytes -> String
hashBytes =
    Eco.Hash.bytes128


hashEncoders : List BE.Encoder -> String
hashEncoders encs =
    hashBytes (BE.encode (BE.sequence encs))


{-| The hash of one top-level op, for the key record: the hash of its printed
text.
-}
opHash : MlirOp -> String
opHash op =
    hashBytes (BE.encode (BE.string (Pretty.ppTopLevelOp op)))


{-| The key of a unit that is regenerated on every build, from the hashes of
its ops: the type descriptor pool's units and the link unit.
-}
contentUnitKey : Stamp -> Units.UnitId -> List String -> String
contentUnitKey stampHash unit opHashes =
    hashEncoders (str stampHash :: str (Units.unitLabel unit) :: List.map str opHashes)



-- ====== THE UNIT ======


{-| What is remembered across specs and units, so that each is computed once
per build: the digest of every type met (`typeDigest`), and the "shallow" and
inline entries of every referenced spec (`Shallow`).
-}
type alias Memo =
    { types : Kv Mono.MonoType String
    , shapes : Kv Mono.MonoType String
    , shallow : Dict Int Shallow
    , inline : Dict Int Shallow
    }


emptyMemo : Memo
emptyMemo =
    { types = Kv.empty, shapes = Kv.empty, shallow = Dict.empty, inline = Dict.empty }


{-| What a spec contributes to the slices of the specs that reference it: the
hash of its symbol, signature and table rows (component 4), the specs those
rows' expressions reference (a constant thunk's body is copied into every
referencing spec, so its references are followed, component 5), and its
closures' symbols.
-}
type alias Shallow =
    { hash : String
    , refs : List Int
    , lambdas : List String
    }


{-| One unit's slices: its key and the dump rows of its specs, each
`spec <unit> <symbol> <slice> <c1> <c2> <c3> <c4> <c5> <c5b> <bodies>`
(component 6 is part of every type's digest, so of 1, 3, 4 and 5). `bodies` is
the symbols of the specs whose bodies code generation copies into this one:
constant thunks it reaches and, with a `Bytes.encode` call, inlinable bodies.
-}
type alias UnitSlices =
    { key : String
    , rows : List String
    }


{-| The slices of the specs `specs` of the unit `unit`, from the code
generation context `ctx` as the tables left it. Without `withRows`, `rows` is
empty.
-}
unitSlices : Bool -> Stamp -> Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> Memo -> ( UnitSlices, Memo )
unitSlices withRows stampHash ctx unit specs memo0 =
    let
        label =
            Units.unitLabel unit

        ( revPairs, revRows, memoOut ) =
            List.foldl
                (\( specId, node ) ( accPairs, rows, memo ) ->
                    let
                        ( s, memo1 ) =
                            specSlice stampHash ctx label specId node memo
                    in
                    ( ( s.symbol, s.slice ) :: accPairs
                    , if withRows then
                        String.join "\t" [ "spec", label, s.symbol, s.slice, s.c1, s.c2, s.c3, s.c4, s.c5, s.c5b, String.join "," (List.map (StableNames.symbolOf ctx.registry) s.bodies) ] :: rows

                      else
                        rows
                    , memo1
                    )
                )
                ( [], [], memo0 )
                specs

        pairs =
            List.sortBy Tuple.first revPairs

        key =
            hashEncoders
                (str stampHash
                    :: str label
                    :: int (List.length pairs)
                    :: List.concatMap (\( sym, sl ) -> [ str sym, str sl ]) pairs
                )
    in
    ( { key = key, rows = List.reverse revRows }, memoOut )


type alias SpecSlice =
    { symbol : String
    , slice : String
    , c1 : String
    , c2 : String
    , c3 : String
    , c4 : String
    , c5 : String
    , c5b : String
    , bodies : List Int
    }


specSlice : Stamp -> Ctx.Context -> String -> Int -> Mono.MonoNode -> Memo -> ( SpecSlice, Memo )
specSlice stampHash ctx label specId node memo0 =
    let
        symbol =
            StableNames.symbolOf ctx.registry specId

        nodeAcc =
            nodeE ctx node (emptyAcc memo0)

        c1 =
            hashEncoders (List.reverse nodeAcc.enc)

        c2 =
            hashEncoders
                [ str symbol
                , str label
                , bool (ctx.entryMainSpec == Just specId)
                ]

        rowsAcc =
            rowsE ctx specId (emptyAcc nodeAcc.st.memo)

        c3 =
            hashEncoders (List.reverse rowsAcc.enc)

        direct =
            Set.remove specId (Set.union nodeAcc.st.specs rowsAcc.st.specs)

        -- Component 4: the direct references. Component 5: the specs reached
        -- through the bodies code generation copies in (constant thunks,
        -- and with a `Bytes.encode` call the inlinable bodies), transitively.
        cl =
            closure ctx nodeAcc.st.bytesEncode direct rowsAcc.st.memo

        c4 =
            hashEncoders (List.map str cl.direct)

        c5 =
            hashEncoders (List.map str cl.copied)

        c5b =
            hashEncoders (List.map str (List.sort (nodeAcc.st.lambdas ++ rowsAcc.st.lambdas ++ cl.lambdas)))

        slice =
            hashEncoders (List.map str [ c1, c2, c3, c4, c5, c5b, stampHash ])
    in
    ( { symbol = symbol, slice = slice, c1 = c1, c2 = c2, c3 = c3, c4 = c4, c5 = c5, c5b = c5b, bodies = cl.bodies }, cl.memo )


type alias Closure =
    { direct : List String
    , copied : List String
    , lambdas : List String
    , bodies : List Int
    , memo : Memo
    }


{-| Components 4 and 5 of a spec whose node and rows reference `direct`: the
sorted shallow hashes of the direct references, and the sorted shallow hashes
of every other spec reached through the references of their rows (the bodies
of constant thunks), and, with `bytesEncode`, through inlinable bodies (their
inline entries, `ctx.inlineBodies`), transitively.
-}
closure : Ctx.Context -> Bool -> Set Int -> Memo -> Closure
closure ctx bytesEncode direct memo0 =
    let
        visit ref ( seen, acc ) =
            if Set.member ref seen then
                ( seen, acc )

            else
                let
                    ( sh, memo1 ) =
                        shallowOf ctx ref acc.memo

                    ( inl, memo2 ) =
                        if bytesEncode then
                            inlineOf ctx ref memo1

                        else
                            ( Nothing, memo1 )

                    isDirect =
                        Set.member ref direct

                    acc1 =
                        { acc
                            | memo = memo2
                            , direct =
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
                            , bodies =
                                if inl /= Nothing || isConstThunk ctx ref then
                                    ref :: acc.bodies

                                else
                                    acc.bodies
                            , lambdas = sh.lambdas ++ Maybe.withDefault [] (Maybe.map .lambdas inl) ++ acc.lambdas
                        }

                    next =
                        sh.refs ++ Maybe.withDefault [] (Maybe.map .refs inl)
                in
                List.foldl visit ( Set.insert ref seen, acc1 ) next

        ( _, result ) =
            Set.foldl visit ( Set.empty, { direct = [], copied = [], lambdas = [], bodies = [], memo = memo0 } ) direct
    in
    { result | direct = List.sort result.direct, copied = List.sort result.copied }


{-| Whether code generation emits the body of `ref` at each reference.
-}
isConstThunk : Ctx.Context -> Int -> Bool
isConstThunk ctx ref =
    case Kv.get ref ctx.arity0BySpec of
        Just (Ctx.ConstThunkRef _) ->
            True

        _ ->
            False


{-| The shallow entry of `ref`, from the memo or computed: its symbol,
signature and rows. -}
shallowOf : Ctx.Context -> Int -> Memo -> ( Shallow, Memo )
shallowOf ctx ref memo =
    case Dict.get ref memo.shallow of
        Just sh ->
            ( sh, memo )

        Nothing ->
            let
                acc =
                    emptyAcc memo
                        |> strE (StableNames.symbolOf ctx.registry ref)
                        |> signatureE ctx ref
                        |> rowsE ctx ref

                sh =
                    accShallow ref acc
            in
            ( sh, { memo | shallow = Dict.insert ref sh acc.st.memo.shallow, types = acc.st.memo.types, shapes = acc.st.memo.shapes } )


{-| The inline entry of `ref`: its inlinable body, when it has one. -}
inlineOf : Ctx.Context -> Int -> Memo -> ( Maybe Shallow, Memo )
inlineOf ctx ref memo =
    case Dict.get ref ctx.inlineBodies of
        Nothing ->
            ( Nothing, memo )

        Just ( params, body ) ->
            case Dict.get ref memo.inline of
                Just sh ->
                    ( Just sh, memo )

                Nothing ->
                    let
                        acc =
                            emptyAcc memo
                                |> strE (StableNames.symbolOf ctx.registry ref)
                                |> listE (paramE ctx) params
                                |> exprE ctx body

                        sh =
                            accShallow ref acc
                    in
                    ( Just sh, { memo | inline = Dict.insert ref sh acc.st.memo.inline, types = acc.st.memo.types, shapes = acc.st.memo.shapes } )


accShallow : Int -> Acc -> Shallow
accShallow ref acc =
    { hash = hashEncoders (List.reverse acc.enc)
    , refs = Set.toList (Set.remove ref acc.st.specs)
    , lambdas = acc.st.lambdas
    }



-- ====== THE ACCUMULATOR ======


{-| What a walk collects: the encoders written so far (newest first), and the
rest of its state (`St`), apart so that writing an encoder copies a record of
two fields.
-}
type alias Acc =
    { enc : List BE.Encoder
    , st : St
    }


{-| The specs referenced, the counter-generated local names met (see `nameE`),
the closures' stable symbols, whether a call of
`Bytes.encode` was met, and the memo.
-}
type alias St =
    { specs : Set Int
    , counterNames : Dict String Int
    , lambdas : List String
    , bytesEncode : Bool
    , memo : Memo
    }


emptyAcc : Memo -> Acc
emptyAcc memo =
    { enc = [], st = { specs = Set.empty, counterNames = Dict.empty, lambdas = [], bytesEncode = False, memo = memo } }


put : BE.Encoder -> Acc -> Acc
put e acc =
    { acc | enc = e :: acc.enc }


str : String -> BE.Encoder
str s =
    BE.sequence [ BE.unsignedInt32 Bytes.LE (String.length s), BE.string s ]


int : Int -> BE.Encoder
int n =
    BE.float64 Bytes.LE (toFloat n)


bool : Bool -> BE.Encoder
bool b =
    BE.unsignedInt8
        (if b then
            1

         else
            0
        )


tag : Int -> Acc -> Acc
tag n =
    put (BE.unsignedInt8 n)


strE : String -> Acc -> Acc
strE s acc =
    { acc | enc = BE.string s :: BE.unsignedInt32 Bytes.LE (String.length s) :: acc.enc }


intE : Int -> Acc -> Acc
intE n =
    put (int n)


boolE : Bool -> Acc -> Acc
boolE b =
    put (bool b)


listE : (a -> Acc -> Acc) -> List a -> Acc -> Acc
listE f xs acc =
    List.foldl f (intE (List.length xs) acc) xs


{-| A local name. A name made by a counter that runs over the whole program
(`$ka<n>`, the solver's eta-expanded kernel arguments; `mono_cse_<n>`, common
subexpression elimination's bindings) is written as its ordinal among such
names in this walk, so that an edit elsewhere that shifts the counter does not
change the slice: code generation never writes a local name into the bytecode.
-}
nameE : String -> Acc -> Acc
nameE n acc =
    case counterName n of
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


counterName : String -> Maybe Int
counterName n =
    if String.startsWith "$ka" n then
        String.toInt (String.dropLeft 3 n)

    else if String.startsWith "mono_cse_" n then
        String.toInt (String.dropLeft 9 n)

    else
        Nothing


maybeE : (a -> Acc -> Acc) -> Maybe a -> Acc -> Acc
maybeE f m acc =
    case m of
        Just x ->
            f x (tag 1 acc)

        Nothing ->
            tag 0 acc



-- ====== TYPES ======


{-| A type, by its digest (`typeDigest`). -}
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


{-| The digest of `t`, from the memo or computed from its children's: the hash
of its structure (custom types by home and name, type variables by constraint,
function types without their lambda set), and for a custom type also its
layout (`layoutHash`, component 6), so every mention of a type carries the
layouts of the custom types in it.
-}
typeDigest : Ctx.Context -> Mono.MonoType -> Memo -> ( String, Memo )
typeDigest ctx t memo =
    digestWith (Just ctx) t memo


{-| The digest of `t` without layouts (`Nothing` for the context): the
structure alone, which `layoutHash` uses for constructor fields (a recursive
type's fields hold the type itself).
-}
shapeDigest : Mono.MonoType -> Memo -> ( String, Memo )
shapeDigest t memo =
    digestWith Nothing t memo


digestWith : Maybe Ctx.Context -> Mono.MonoType -> Memo -> ( String, Memo )
digestWith maybeCtx t memo =
    let
        table m =
            case maybeCtx of
                Just _ ->
                    m.types

                Nothing ->
                    m.shapes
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
                        children ts m0 =
                            List.foldr
                                (\c ( ds, m ) ->
                                    let
                                        ( d, m1 ) =
                                            digestWith maybeCtx (Hash.value c) m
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
                                    Tuple.mapFirst ((::) (BE.unsignedInt8 7)) (withCount (children [ e ] memo))

                                Mono.MTuple shape ->
                                    Tuple.mapFirst ((::) (BE.unsignedInt8 8)) (withCount (children (Mono.tupleToList shape) memo))

                                Mono.MRecord fields ->
                                    Tuple.mapFirst (\ds -> BE.unsignedInt8 9 :: List.map str (Dict.keys fields) ++ ds) (withCount (children (Dict.values fields) memo))

                                Mono.MCustom (ModuleName.Canonical ( author, project ) moduleName) name args ->
                                    let
                                        ( ds, m1 ) =
                                            withCount (children args memo)

                                        ( lay, m2 ) =
                                            case maybeCtx of
                                                Just ctx ->
                                                    layoutHash ctx t m1

                                                Nothing ->
                                                    ( "", m1 )
                                    in
                                    ( BE.unsignedInt8 10 :: str author :: str project :: str moduleName :: str name :: str lay :: ds, m2 )

                                Mono.MFunction _ args result ->
                                    Tuple.mapFirst ((::) (BE.unsignedInt8 11)) (withCount (children (args ++ [ result ]) memo))

                                _ ->
                                    ( [ BE.unsignedInt8 0 ], memo )

                        digest =
                            hashEncoders encs
                    in
                    case maybeCtx of
                        Just _ ->
                            ( digest, { memo1 | types = Kv.insert t digest memo1.types } )

                        Nothing ->
                            ( digest, { memo1 | shapes = Kv.insert t digest memo1.shapes } )


canonicalE : ModuleName.Canonical -> Acc -> Acc
canonicalE (ModuleName.Canonical ( author, project ) moduleName) acc =
    acc |> strE author |> strE project |> strE moduleName


{-| Component 6 for one custom type: its constructor shapes, its constructors
before erasure, whether it was erased, and its nullable and tagged
representation.
-}
layoutHash : Ctx.Context -> Mono.MonoType -> Memo -> ( String, Memo )
layoutHash ctx t memo0 =
    let
        reg =
            ctx.typeRegistry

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
            emptyAcc memo0
                |> maybeE shapesE (Mono.layoutMapGet t reg.ctorShapes)
                |> maybeE shapesE (Mono.layoutMapGet t reg.printShapes)
                |> boolE (Mono.layoutMapMember t reg.erasedKeys)
                |> maybeE (\n a -> a |> strE n.nullCtor |> strE n.valueCtor |> nullWordE n.nullWord) (Mono.layoutMapGet t ctx.nullable)
                |> maybeE (listE (\( n, form ) a -> a |> strE n |> tagFormE form)) (Mono.layoutMapGet t ctx.tagged)
    in
    ( hashEncoders (List.reverse laid.enc), laid.st.memo )


nullWordE : Mono.NullWord -> Acc -> Acc
nullWordE w acc =
    acc |> boolE w.nullCons |> intE w.index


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


{-| Component 3 for `specId` (and part of its shallow entry when referenced):
its rows in the code-generation tables.
-}
rowsE : Ctx.Context -> Int -> Acc -> Acc
rowsE ctx specId acc =
    acc
        |> maybeE (sretE ctx) (Kv.get specId ctx.sretPromoted)
        |> maybeE (\p a -> listE (maybeE (slotPlanE ctx)) p.paramPlans a) (Dict.get specId ctx.psplitPromoted)
        |> maybeE (hashedE ctx) (Kv.get specId ctx.hashedPromoted)
        |> maybeE (arity0E ctx) (Kv.get specId ctx.arity0BySpec)
        |> maybeE (ctorShapeE ctx) (Kv.get specId ctx.ctorBySpec)
        |> maybeE (listTemplateE ctx) (Dict.get specId ctx.listTemplates.bySpec)


sretE : Ctx.Context -> Ctx.SretInfo -> Acc -> Acc
sretE ctx info acc =
    acc
        |> tupleLayoutE ctx info.layout
        |> listE mlirTypeE (Mono.tupleToList info.slotTypes)
        |> maybeE (ctorShapeE ctx) info.ctor


tupleLayoutE : Ctx.Context -> Types.TupleLayout -> Acc -> Acc
tupleLayoutE ctx layout acc =
    acc
        |> intE layout.unboxedBitmap
        |> listE (\( t, unboxed ) a -> a |> typeE ctx t |> boolE unboxed) (Mono.tupleToList layout.elements)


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


mlirTypeE : MlirType -> Acc -> Acc
mlirTypeE t =
    strE (Types.mlirTypeToString t)


hashedE : Ctx.Context -> HashedSpine.Template -> Acc -> Acc
hashedE ctx template acc =
    acc |> exprE ctx template.func |> typeE ctx template.resultType |> callInfoE ctx template.callInfo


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


ctorShapeE : Ctx.Context -> Mono.CtorShape -> Acc -> Acc
ctorShapeE ctx sh acc =
    acc |> strE sh.name |> intE sh.tag |> listE (typeE ctx) sh.fieldTypes


listTemplateE : Ctx.Context -> ListTemplate.Info -> Acc -> Acc
listTemplateE ctx info acc =
    acc
        |> strE (listOpName info.op)
        |> maybeE (callbackStampE ctx) info.callee
        |> intE info.elemKind
        |> intE info.resultKind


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


{-| A referenced spec's signature (component 4). -}
signatureE : Ctx.Context -> Int -> Acc -> Acc
signatureE ctx specId acc =
    case Array.get specId ctx.signatures of
        Just (Just sig) ->
            acc |> tag 1 |> listE (typeE ctx) sig.paramTypes |> typeE ctx sig.returnType |> boolE sig.evaluatorBoxesAll

        _ ->
            tag 0 acc



-- ====== NODES ======


{-| A spec reference: its stable symbol, collected for component 4. -}
specE : Ctx.Context -> Int -> Acc -> Acc
specE ctx specId acc =
    let
        st =
            acc.st
    in
    strE (StableNames.symbolOf ctx.registry specId) { acc | st = { st | specs = Set.insert specId st.specs } }


{-| A closure's identity: its stable lambda symbol (NAME\_001), or its home
and number when it has none.
-}
lambdaE : Ctx.Context -> Mono.LambdaId -> Acc -> Acc
lambdaE ctx (Mono.AnonymousLambda home uid) acc =
    case Dict.get uid ctx.lambdaSymbols of
        Just sym ->
            let
                st =
                    acc.st
            in
            { acc | st = { st | lambdas = sym :: st.lambdas } } |> tag 1 |> strE sym

        Nothing ->
            acc |> tag 2 |> canonicalE home |> intE uid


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


paramE : Ctx.Context -> ( String, Mono.MonoType ) -> Acc -> Acc
paramE ctx ( n, t ) acc =
    acc |> nameE n |> typeE ctx t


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
            (if isBytesEncode ctx f then
                let
                    st =
                        acc.st
                in
                { acc | st = { st | bytesEncode = True } }

             else
                acc
            )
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


{-| Whether `f` is `Bytes.Encode.encode` (the kernel, or the elm/bytes
global), the call bytes encoder fusion rewrites (`Expr.tryBytesEncodeFusion`).
-}
isBytesEncode : Ctx.Context -> Mono.MonoExpr -> Bool
isBytesEncode ctx f =
    case f of
        Mono.MonoVarKernel _ _ "Bytes" "encode" _ ->
            True

        Mono.MonoVarGlobal _ specId _ ->
            case Registry.lookupSpecKey specId ctx.registry of
                Just ( Mono.Global (ModuleName.Canonical pkg moduleName) name, _ ) ->
                    pkg == Pkg.bytes && moduleName == "Bytes.Encode" && name == "encode"

                _ ->
                    False

        _ ->
            False


literalE : Mono.Literal -> Acc -> Acc
literalE lit acc =
    case lit of
        Mono.LBool b ->
            acc |> tag 1 |> boolE b

        Mono.LInt i ->
            acc |> tag 2 |> intE i

        Mono.LFloat f ->
            acc |> tag 3 |> strE (String.fromFloat f)

        Mono.LChar s ->
            acc |> tag 4 |> strE s

        Mono.LStr s ->
            acc |> tag 5 |> strE s


defE : Ctx.Context -> Mono.MonoDef -> Acc -> Acc
defE ctx d acc =
    case d of
        Mono.MonoDef n e ->
            acc |> tag 1 |> nameE n |> exprE ctx e

        Mono.MonoTailDef n params body ->
            acc |> tag 2 |> nameE n |> listE (paramE ctx) params |> exprE ctx body


closureInfoE : Ctx.Context -> Mono.ClosureInfo -> Acc -> Acc
closureInfoE ctx info acc =
    acc
        |> lambdaE ctx info.lambdaId
        |> listE (\( n, ce, unboxed ) a -> a |> nameE n |> exprE ctx ce |> boolE unboxed) info.captures
        |> listE (paramE ctx) info.params
        |> maybeE closureKindE info.closureKind
        |> maybeE (captureAbiE ctx) info.captureAbi


closureKindE : Mono.ClosureKind -> Acc -> Acc
closureKindE (Mono.Known (Mono.ClosureKindId k)) =
    intE k


captureAbiE : Ctx.Context -> Mono.CaptureABI -> Acc -> Acc
captureAbiE ctx abi acc =
    acc |> listE (typeE ctx) abi.captureTypes |> listE (typeE ctx) abi.paramTypes |> typeE ctx abi.returnType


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
        -- closureKind: not read on a call, only on a closure (`ClosureInfo`)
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


{-| A reference to a closure's code (`Expr.fastRefBaseName`): by the spec
when it has one, and only then by the lambda's symbol (the lambda id is not
read when the spec is set, and a lambda that is gone has no stable symbol).
-}
fastRefE : Ctx.Context -> Mono.LambdaId -> Maybe Int -> Acc -> Acc
fastRefE ctx lid maybeSpec acc =
    case maybeSpec of
        Just specId ->
            acc |> tag 1 |> specE ctx specId

        Nothing ->
            acc |> tag 2 |> lambdaE ctx lid


callbackStampE : Ctx.Context -> Mono.CallbackStamp -> Acc -> Acc
callbackStampE ctx stampV acc =
    case stampV of
        Mono.CallbackLambda lid mspec types ->
            acc |> tag 1 |> fastRefE ctx lid mspec |> listE (typeE ctx) types

        Mono.CallbackSpec specId ->
            acc |> tag 2 |> specE ctx specId

        Mono.CallbackPap specId types ->
            acc |> tag 3 |> specE ctx specId |> listE (typeE ctx) types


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


dtPathE : Ctx.Context -> Mono.MonoDtPath -> Acc -> Acc
dtPathE ctx path acc =
    case path of
        Mono.DtRoot n t ->
            acc |> tag 1 |> nameE n |> typeE ctx t

        Mono.DtIndex i kind t rest ->
            acc |> tag 2 |> intE i |> containerE kind |> typeE ctx t |> dtPathE ctx rest

        Mono.DtUnbox t rest ->
            acc |> tag 3 |> typeE ctx t |> dtPathE ctx rest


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
