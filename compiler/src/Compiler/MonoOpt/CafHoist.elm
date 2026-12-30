module Compiler.MonoOpt.CafHoist exposing
    ( run, Stats, emptyStats, renderStats
    , hoistPrefix, homeOf, zeroRegions, kindTagOf, typeTouchesBytes
    )

{-| A function body that evaluates the same closed expression on every call
does the same work every time, and this pass moves such an expression out so
that it can be evaluated once.

A _closed_ subexpression is one that mentions no local variable bound outside
itself, so its value does not depend on where it sits. A _CAF_ (constant
applicative form) is a top-level value with no arguments. While
`cafMemo.enabled` is on, the back end can keep the value of one after its
first evaluation. To _hoist_ a closed subexpression is to mint a new CAF, a
`MonoDefine` spec whose body is that subexpression, verbatim, and to replace the
subexpression where it stood with a `MonoVarGlobal` referring to the new spec.
Everything attached to the moved nodes, such as a call's `CallInfo`, moves with
them unchanged.

The pass has two modes. Full hoisting takes computations as well as data.
_Data-only_ mode takes only constant data, and is described below. The setting
`cafMemo.hoist.enabled` selects the first and `cafMemo.hoist.constData`, while
the other is off, the second. `Compiler.Config.default` selects data-only mode.

`run` is the pass. It looks inside the body and the capture expressions of each
`MonoDefine` that is a closure, and inside the body of each `MonoTailFunc`; other
nodes are left alone. Each of these expressions is handled in two walks.

The first walk, bottom-up, finds the body's _eligible-maximal candidates_. A
node is a candidate when the walk finds it closed, it is one of the kinds worth
moving (a call, `let`, `if`, `case`, destructuring, record creation or update,
tuple, or non-empty list), it has at least `minNodes` nodes, and it passes the
exclusions below. A candidate is taken whole and nothing inside it is taken as
well. When a node fails a test, the candidates found inside it can still be taken.

The walk does not recognise every closed node. A `case`, for one, carries a
label beside the variable it matches, and the walk takes the label for a
variable that is mentioned.

The exclusions are these. A result of scalar type (`Int`, `Float`, `Char`, or
a `number` variable) is not hoisted. Neither is a result of function type,
because a call's `CallInfo` describes the shape of its callee expression, and
replacing that expression with a global would leave the `CallInfo` describing
a shape that is no longer there. A subtree found to use a `Debug` kernel is not
hoisted, because moving a call of one would change how many times, and when, it
logs. That is judged by the names in the subtree: it is refused when it
references a kernel whose home is `Debug`, or a global spec that is not in the
`safeSpecs` of `CsePurity.analyze`, whose docstring says what that set misses.
The set is computed once, on the graph `run` is given. Neither a result for whose
type `typeTouchesBytes` answers `True`, such as an `elm/bytes` encoder, nor a call
whose callee is a `Bytes` kernel is hoisted.

The second walk, top-down, replaces the subtrees it finds equal under `==` to one
of the body's candidates and does not look inside a subtree it has replaced, nor
where the first walk takes nothing (see data-only mode below). `==` compares
source positions too, but no choice may rest on them: a node read from the state
file has none (`Compiler.Monomorphize.Solver.SpecState`), so two equal
expressions there can differ in a build that translated it.

Every node is hoisted alone, with hoists of its own (`hoistNode`), and `mergeNode`
then gives equal ones one spec. So what is hoisted from a node depends on
the node, and on which of the specs it refers to are constructors, functions of
`elm/bytes` or free of `Debug`.

A hoisted spec belongs to the module of the spec that it was found in, which for
code that inlining has copied is the module it was copied to. One that has a
content key (`dataContentKey`), as all constant data has, is shared within that
module: its symbol is made from the module and the key alone, and one symbol is
one spec. So which constants another module has changes neither its name nor its
place, and two modules with the same constant have one each.

Other candidates that contain no closure are shared across the whole graph: one
whose body, with every source region set to `A.zero`, equals that of a spec
already minted at the same type reuses that spec instead of minting another.
Only regions are erased, so two copies that differ only in the names of their
local variables are not shared. A candidate that contains a closure gets a
spec of its own at every site, because a closure carries a `lambdaId`
identifying it. `zeroRegions` and `kindTagOf`, which build the key for this
sharing, are exposed for the other passes that compare expressions the same
way.

In data-only mode (`dataOnly`) a candidate must also be constant data: a
non-empty list, a tuple, a record or a constructor application, built only from
literals, unit, constructors and lists, tuples and records of those, that
contains at least one non-empty list, tuple or record. The only calls it moves
are applications of constructors, so it moves no computation, only the building
of the same data on every call. A constructor applied to literals alone is not
taken: its value may be a tagged word that allocates nothing, and a reference to
a CAF would then save nothing. Nothing inside the arguments of a call of an
`elm/bytes` function is taken either, because bytes fusion
(`Compiler.GenerateMlir.BytesFusion.Reify`) recognises some of those arguments
by their form, such as the literal initial state of `Bytes.Decode.loop`.

In full hoisting, once `maxHoists` specs have been minted, a candidate that would
need a new spec is left where it is and counted in `skippedBudget`; which
candidates those are depends on SpecId order, so the pipeline treats any such
count as an error (`Compiler.Pipeline.Steps.hoist`). Data-only mode has no limit:
the data that it moves is in the program in any case.

Minted specs are appended after the existing nodes in the order they were minted,
and registered in their modules as `hoist$0`, `hoist$1`, ... (`hoistPrefix`). When
the registry has stable symbols, a minted spec's symbol is not made from that
number but from its content key, or, without one, from the stable symbol of a
spec that refers to it, if that has one.

@docs run, Stats, emptyStats, renderStats
@docs hoistPrefix, homeOf, zeroRegions, kindTagOf, typeTouchesBytes

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.StableHash as StableHash
import Compiler.Core.Name as Name
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.MonoOpt.CsePurity as CsePurity
import Data.BitSet as BitSet exposing (BitSet)
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Set exposing (Set)
import System.Crash exposing (crash)


{-| Counts describing what one `run` did.

`sites` is the number of subexpressions replaced, which is `hoisted` (specs
minted) plus `deduped` (sites given a spec minted earlier). `skippedBudget`
counts sites left in place because `maxHoists` had been reached.

The other `skipped` counts are of closed subexpressions of a candidate kind and
of at least `minNodes` nodes that an exclusion rejected. A subexpression is
counted under the first exclusion that rejects it, tried in the order scalar,
function type, `Debug`, bytes, and one below the size floor is counted
nowhere.

-}
type alias Stats =
    { hoisted : Int
    , sites : Int
    , deduped : Int
    , skippedBudget : Int
    , skippedBytes : Int
    , skippedDebug : Int
    , skippedScalar : Int
    , skippedFnType : Int
    , origNodes : Int -- total size, in nodes, of the subexpressions replaced
    }


{-| Statistics with every count at zero.
-}
emptyStats : Stats
emptyStats =
    { hoisted = 0
    , sites = 0
    , deduped = 0
    , skippedBudget = 0
    , skippedBytes = 0
    , skippedDebug = 0
    , skippedScalar = 0
    , skippedFnType = 0
    , origNodes = 0
    }


{-| Returns `s` as one line of `name=value` pairs, beginning `caf-hoist:`.
-}
renderStats : Stats -> String
renderStats s =
    "caf-hoist: hoisted="
        ++ String.fromInt s.hoisted
        ++ " sites="
        ++ String.fromInt s.sites
        ++ " deduped="
        ++ String.fromInt s.deduped
        ++ " skippedBudget="
        ++ String.fromInt s.skippedBudget
        ++ " skippedBytes="
        ++ String.fromInt s.skippedBytes
        ++ " skippedDebug="
        ++ String.fromInt s.skippedDebug
        ++ " skippedScalar="
        ++ String.fromInt s.skippedScalar
        ++ " skippedFnType="
        ++ String.fromInt s.skippedFnType
        ++ " origNodes="
        ++ String.fromInt s.origNodes


{-| What the first walk has learned about one subtree.

`free` holds the local names that `collectChildren` counts as free in the
subtree, which is taken to be closed when there are none. `size` is the number of
expression nodes in the subtree. `hasDebug` is set when it references a `Debug`
kernel, or a global spec outside `Ctx.debugFree`.

-}
type alias Info =
    { free : Set Name.Name
    , size : Int
    , hasClosure : Bool
    , hasDebug : Bool
    }


{-| The facts for a subtree that uses no local name, has no nodes counted yet,
and contains no closure and no `Debug` kernel.
-}
leafInfo : Info
leafInfo =
    { free = Set.empty, size = 0, hasClosure = False, hasDebug = False }


{-| Combines the facts of two sibling subtrees: the union of their free names,
the sum of their sizes, and either one's flags.
-}
mergeInfo : Info -> Info -> Info
mergeInfo a b =
    { free = Set.union a.free b.free
    , size = a.size + b.size
    , hasClosure = a.hasClosure || b.hasClosure
    , hasDebug = a.hasDebug || b.hasDebug
    }


{-| A subexpression chosen for hoisting, with its size in nodes and whether it
contains a closure, which decides whether it may share a spec.
-}
type alias Candidate =
    { expr : Mono.MonoExpr
    , size : Int
    , hasClosure : Bool
    }


{-| A body hoisted into a spec of its own: its type, its size in nodes, and whether
an equal body may share the spec, which one with a closure may not.
-}
type alias Minted =
    { expr : Mono.MonoExpr
    , tipe : Mono.MonoType
    , size : Int
    , shared : Bool
    }


{-| Finds the spec minted for a closure-free body: by `kindTagOf` and then by type,
each region-zeroed body with its SpecId.
-}
type alias Dedupe =
    Dict String (Mono.SpecMap (List ( Mono.MonoExpr, Int )))


{-| The state carried through one node by `hoistNode`.

`nextId` is the SpecId the next minted spec receives. `minted` holds the
specs minted so far, the most recent first. `dedupe`
finds the spec already minted for a closure-free candidate. `debugFree` is
`CsePurity.analyze`'s `safeSpecs` for the input graph.
`ctorSpecs` holds the constructor specs and `bytesSpecs` the specs of `elm/bytes`
globals; both are filled in data-only mode and empty otherwise.

-}
type alias Ctx =
    { nextId : Int
    , minted : List Minted
    , dedupe : Dedupe
    , stats : Stats
    , debugFree : BitSet
    , dataOnly : Bool
    , ctorSpecs : BitSet
    , bytesSpecs : BitSet
    }



-- ====== PUBLIC ENTRY ======


{-| Returns the graph with its eligible-maximal candidates hoisted into new
CAF specs, as the module documentation describes, and counts of what was done.

The graph's registry must have `nextId` equal to the number of nodes and a
`reverseMapping` of the same length, because new specs are numbered from
`nextId` and appended to both; otherwise this crashes. The registry's `symbols`
are extended too unless they are empty. The forward `mapping`, `countByGlobal`
and `callEdges` are not extended.

-}
run : { minNodes : Int, maxHoists : Int, dataOnly : Bool } -> Mono.MonoGraph -> ( Mono.MonoGraph, Stats )
run cfg (Mono.MonoGraph g) =
    if Array.length g.nodes /= g.registry.nextId || Array.length g.registry.reverseMapping /= g.registry.nextId then
        crash
            ("CafHoist: "
                ++ String.fromInt g.registry.nextId
                ++ " specs, but "
                ++ String.fromInt (Array.length g.nodes)
                ++ " nodes and "
                ++ String.fromInt (Array.length g.registry.reverseMapping)
                ++ " registry entries"
            )

    else
        runAligned cfg (Mono.MonoGraph g)


{-| Does `run`, given that the arrays have one entry for each SpecId.
-}
runAligned : { minNodes : Int, maxHoists : Int, dataOnly : Bool } -> Mono.MonoGraph -> ( Mono.MonoGraph, Stats )
runAligned cfg (Mono.MonoGraph g) =
    let
        ctx0 : Ctx
        ctx0 =
            { nextId = g.registry.nextId
            , minted = []
            , dedupe = Dict.empty
            , stats = emptyStats
            , debugFree = (CsePurity.analyze (Mono.MonoGraph g)).safeSpecs
            , dataOnly = cfg.dataOnly
            , ctorSpecs =
                if cfg.dataOnly then
                    constructorSpecs g.nodes

                else
                    BitSet.empty
            , bytesSpecs =
                if cfg.dataOnly then
                    bytesPackageSpecs g.registry.reverseMapping

                else
                    BitSet.empty
            }

        -- What constant data is moved is in the program in any case, so it needs no limit.
        maxHoists : Maybe Int
        maxHoists =
            if cfg.dataOnly then
                Nothing

            else
                Just cfg.maxHoists

        -- Every node is hoisted alone, and numbers its own hoists from `nextId`.
        merged : Merge
        merged =
            Array.foldl
                (\maybeNode acc ->
                    case maybeNode of
                        Just node ->
                            mergeNode maxHoists g.registry (homeOf g.registry (Array.length acc.nodes)) (hoistNode cfg.minNodes ctx0 node) acc

                        Nothing ->
                            { acc | nodes = Array.push Nothing acc.nodes }
                )
                { nodes = Array.empty
                , nextId = g.registry.nextId
                , minted = []
                , dedupe = Dict.empty
                , bySymbol = Dict.empty
                , stats = emptyStats
                }
                g.nodes

        newNodes =
            merged.nodes

        mintedInOrder =
            List.reverse merged.minted

        nodesWithHoists =
            List.foldl
                (\h acc -> Array.push (Just (Mono.MonoDefine h.expr h.tipe)) acc)
                newNodes
                mintedInOrder

        ( reverseMappingWithHoists, _ ) =
            List.foldl
                (\h ( acc, ordinal ) ->
                    ( Array.push (Just ( Mono.Global h.home (hoistPrefix ++ String.fromInt ordinal), h.tipe )) acc
                    , ordinal + 1
                    )
                )
                ( g.registry.reverseMapping, 0 )
                mintedInOrder

        registry0 =
            g.registry

        registry1 =
            { registry0
                | nextId = merged.nextId
                , reverseMapping = reverseMappingWithHoists
                , symbols =
                    if List.isEmpty mintedInOrder || Array.isEmpty registry0.symbols then
                        registry0.symbols

                    else
                        hoistSymbols g.registry.nextId merged.nextId newNodes mintedInOrder registry0
            }
    in
    ( Mono.MonoGraph
        { g
            | nodes = nodesWithHoists
            , registry = registry1
        }
    , merged.stats
    )


{-| The state of `runAligned`: the nodes so far, the specs minted for the whole graph,
the most recent first, the SpecId of the next one, where to find one for an equal
body, and the counts. `bySymbol` has the SpecIds and content keys of those that
have a content key, and `dedupe` is for the others.
-}
type alias Merge =
    { nodes : Array.Array (Maybe Mono.MonoNode)
    , nextId : Int
    , minted : List Hoist
    , dedupe : Dedupe
    , bySymbol : Dict String ( Int, String )
    , stats : Stats
    }


{-| A hoisted body with its type and the module it belongs to. `content` is its
symbol and its content key, if it has one (`contentOf`).
-}
type alias Hoist =
    { home : ModuleName.Canonical
    , expr : Mono.MonoExpr
    , tipe : Mono.MonoType
    , content : Maybe ( String, String )
    }


{-| The start of the name of every hoisted spec in the registry. No name in Elm
source has a `$`.
-}
hoistPrefix : String
hoistPrefix =
    "hoist$"


{-| Returns the module that the code of a spec belongs to: the one in
`registry.unitModules` if there is one, and otherwise that of its global. A spec
without a module, such as a record accessor, counts as one of `elm/kernel`.
-}
homeOf : Mono.SpecializationRegistry -> Int -> ModuleName.Canonical
homeOf registry specId =
    case ( Dict.get specId registry.unitModules, Array.get specId registry.reverseMapping ) of
        ( Just home, _ ) ->
            home

        ( Nothing, Just (Just ( Mono.Global home _, _ )) ) ->
            home

        _ ->
            ModuleName.Canonical Pkg.kernel "CafHoist"


{-| Returns the symbol and the content key of a body hoisted in the module `home`,
or `Nothing` when it has no content key (`dataContentKey`). The key returned
starts with the module's package, which the symbol does not show.
-}
contentOf : Mono.SpecializationRegistry -> ModuleName.Canonical -> Mono.MonoExpr -> Mono.MonoType -> Maybe ( String, String )
contentOf registry ((ModuleName.Canonical pkg _) as home) body ty =
    dataContentKey registry body ty
        |> Maybe.map
            (\content ->
                let
                    key : String
                    key =
                        Pkg.toChars pkg ++ "=" ++ content
                in
                ( StableNames.specSymbol (Mono.Global home "hoist") (StableHash.finish (StableHash.string key StableHash.init)), key )
            )


{-| Returns the spec minted for the body with this symbol and content key. Crashes
when another key has the symbol.
-}
findContent : Dict String ( Int, String ) -> ( String, String ) -> Maybe Int
findContent bySymbol ( symbol, key ) =
    case Dict.get symbol bySymbol of
        Just ( sid, key2 ) ->
            if key2 == key then
                Just sid

            else
                crash ("CafHoist: hash clash on hoist symbol " ++ symbol ++ " (NAME_001)")

        Nothing ->
            Nothing


{-| Adds a node hoisted alone (`hoistNode`), whose own hoists are numbered from
the registry's `nextId`. `home` is the module of the node. Each hoist becomes the
spec that `run` shares it with, if there is one, and a new spec otherwise. Once
`maxHoists` specs have been minted, a body that would need a new one is put back
where it stood.
-}
mergeNode : Maybe Int -> Mono.SpecializationRegistry -> ModuleName.Canonical -> ( Mono.MonoNode, Ctx ) -> Merge -> Merge
mergeNode maxHoists registry home ( node, alone ) acc =
    let
        firstHoist : Int
        firstHoist =
            registry.nextId

        isFull : Merge -> Bool
        isFull m =
            case maxHoists of
                Just most ->
                    m.nextId - firstHoist >= most

                Nothing ->
                    False

        summed : Merge
        summed =
            { acc | stats = addStats alone.stats acc.stats }
    in
    if List.isEmpty alone.minted then
        { summed | nodes = Array.push (Just node) acc.nodes }

    else
        let
            -- What stands for each of the node's own hoists, at the type of the site.
            place : Minted -> ( Int, Dict Int (Mono.MonoType -> Mono.MonoExpr), Merge ) -> ( Int, Dict Int (Mono.MonoType -> Mono.MonoExpr), Merge )
            place hoist ( own, places, m ) =
                let
                    content : Maybe ( String, String )
                    content =
                        contentOf registry home hoist.expr hoist.tipe

                    key : Maybe ( String, Mono.MonoExpr )
                    key =
                        if hoist.shared && content == Nothing then
                            Just ( kindTagOf hoist.expr, zeroRegions hoist.expr )

                        else
                            Nothing

                    refTo : Int -> Mono.MonoType -> Mono.MonoExpr
                    refTo =
                        Mono.MonoVarGlobal A.zero

                    found : Maybe Int
                    found =
                        case content of
                            Just c ->
                                findContent m.bySymbol c

                            Nothing ->
                                Maybe.andThen (\k -> findMinted k hoist.tipe m.dedupe) key
                in
                case found of
                    Just sid ->
                        ( own + 1, Dict.insert own (refTo sid) places, m )

                    Nothing ->
                        if isFull m then
                            ( own + 1, Dict.insert own (\_ -> hoist.expr) places, { m | stats = skip (countRefs own node) hoist.size m.stats } )

                        else
                            ( own + 1
                            , Dict.insert own (refTo m.nextId) places
                            , { m
                                | nextId = m.nextId + 1
                                , minted = { home = home, expr = hoist.expr, tipe = hoist.tipe, content = content } :: m.minted
                                , bySymbol =
                                    case content of
                                        Just ( symbol, contentKey ) ->
                                            Dict.insert symbol ( m.nextId, contentKey ) m.bySymbol

                                        Nothing ->
                                            m.bySymbol
                                , dedupe = recordMinted key hoist.tipe m.nextId m.dedupe
                              }
                            )

            ( _, placeOf, done ) =
                List.foldr place ( firstHoist, Dict.empty, summed ) alone.minted

            replace : Mono.MonoExpr -> Maybe Mono.MonoExpr
            replace expr =
                case expr of
                    Mono.MonoVarGlobal _ specId ty ->
                        Dict.get specId placeOf |> Maybe.map (\at -> at ty)

                    _ ->
                        Nothing

            stats0 =
                done.stats

            hoisted =
                done.nextId - firstHoist
        in
        { done
            | nodes = Array.push (Just (mapNodeBody (MonoTraverse.mapExpr replace) node)) acc.nodes
            , stats = { stats0 | hoisted = hoisted, deduped = stats0.sites - hoisted }
        }


{-| Returns how often the body of a node refers to a spec.
-}
countRefs : Mono.SpecId -> Mono.MonoNode -> Int
countRefs wanted node =
    let
        count : Mono.MonoExpr -> Int -> Int
        count expr n =
            case expr of
                Mono.MonoVarGlobal _ specId _ ->
                    if specId == wanted then
                        n + 1

                    else
                        n

                _ ->
                    n
    in
    case nodeBody node of
        Just body ->
            MonoTraverse.foldExpr count 0 body

        Nothing ->
            0


{-| Returns the counts with `n` sites of a body of `size` nodes counted as left in
place for want of budget.
-}
skip : Int -> Int -> Stats -> Stats
skip n size stats =
    { stats
        | sites = stats.sites - n
        , origNodes = stats.origNodes - n * size
        , skippedBudget = stats.skippedBudget + n
    }


{-| Returns the sums of two nodes' counts.
-}
addStats : Stats -> Stats -> Stats
addStats a b =
    { hoisted = a.hoisted + b.hoisted
    , sites = a.sites + b.sites
    , deduped = a.deduped + b.deduped
    , skippedBudget = a.skippedBudget + b.skippedBudget
    , skippedBytes = a.skippedBytes + b.skippedBytes
    , skippedDebug = a.skippedDebug + b.skippedDebug
    , skippedScalar = a.skippedScalar + b.skippedScalar
    , skippedFnType = a.skippedFnType + b.skippedFnType
    , origNodes = a.origNodes + b.origNodes
    }


{-| Returns the node with `f` applied to its expression, if it has one.
-}
mapNodeBody : (Mono.MonoExpr -> Mono.MonoExpr) -> Mono.MonoNode -> Mono.MonoNode
mapNodeBody f node =
    case node of
        Mono.MonoDefine expr ty ->
            Mono.MonoDefine (f expr) ty

        Mono.MonoTailFunc params body ty ->
            Mono.MonoTailFunc params (f body) ty

        Mono.MonoPortIncoming expr ty ->
            Mono.MonoPortIncoming (f expr) ty

        Mono.MonoPortOutgoing expr ty ->
            Mono.MonoPortOutgoing (f expr) ty

        _ ->
            node


{-| Returns the spec minted for a body, given its kind tag and region-zeroed form,
at a type.
-}
findMinted : ( String, Mono.MonoExpr ) -> Mono.MonoType -> Dedupe -> Maybe Int
findMinted ( tag, zeroed ) ty dedupe =
    Dict.get tag dedupe
        |> Maybe.andThen (Mono.specMapGet ty)
        |> Maybe.withDefault []
        |> List.filter (\( z, _ ) -> z == zeroed)
        |> List.head
        |> Maybe.map Tuple.second


{-| Records the spec minted for a body that later ones may share, and nothing when
there is no key.
-}
recordMinted : Maybe ( String, Mono.MonoExpr ) -> Mono.MonoType -> Int -> Dedupe -> Dedupe
recordMinted key ty sid dedupe =
    case key of
        Just ( tag, zeroed ) ->
            let
                inner =
                    Maybe.withDefault Mono.specMapEmpty (Dict.get tag dedupe)

                prev =
                    Maybe.withDefault [] (Mono.specMapGet ty inner)
            in
            Dict.insert tag (Mono.specMapInsert ty (( zeroed, sid ) :: prev) inner) dedupe

        Nothing ->
            dedupe


{-| Returns the registry's symbols with those of the hoisted specs added. The
hoisted specs are those from `firstHoist` up to but not including `endHoist`.
`nodes` are the graph's nodes after hoisting, without the hoisted ones, and
`minted` the hoisted bodies with their types in SpecId order.

A hoisted body that has a content key, as every one minted in data-only mode has,
is named by its module and content (`contentOf`): `<Module>_hoist_$_<H>`, where `H`
is the `StableHash` of the key.

Any other body is named by its _owner_: the spec, among those referring to it,
with the least symbol (`StableNames.symbolOf`). Its symbol is
`<owner's symbol>_hoist_<k>`, where `k` counts, from 0, the hoisted specs the
owner owns, in the order `MonoTraverse.foldExpr` first meets them in the owner's
body; when the owner has no stable symbol, it has none either. Those named by
content are counted too, so the numbers can have gaps.

A hoisted body never refers to another hoisted spec, since nothing is replaced
inside a candidate. When some hoist has no content key, a hoisted spec that no spec
in `nodes` refers to crashes.

-}
hoistSymbols : Int -> Int -> Array.Array (Maybe Mono.MonoNode) -> List Hoist -> Mono.SpecializationRegistry -> Array.Array String
hoistSymbols firstHoist endHoist nodes minted registry =
    let
        byOwner : Array.Array String
        byOwner =
            if List.all (\h -> h.content /= Nothing) minted then
                registry.symbols

            else
                hoistSymbolsByOwnerAll firstHoist endHoist nodes registry

        withContent : Hoist -> ( Int, Array.Array String ) -> ( Int, Array.Array String )
        withContent h ( specId, symbols ) =
            ( specId + 1
            , case h.content of
                Just ( symbol, _ ) ->
                    StableNames.setSymbol specId symbol symbols

                Nothing ->
                    symbols
            )
    in
    Tuple.second (List.foldl withContent ( firstHoist, byOwner ) minted)


{-| Returns the content key of a hoisted body: the name of its type's descriptor,
which only types of one layout share, and the body as `renderData` writes it.
Returns `Nothing` when `renderData` does.

Constant data has a key, but having one is no proof of constant data: in full
hoisting a call of an ordinary function on such arguments has one as well.

-}
dataContentKey : Mono.SpecializationRegistry -> Mono.MonoExpr -> Mono.MonoType -> Maybe String
dataContentKey registry body ty =
    renderData registry body []
        |> Maybe.map (\frags -> String.concat (StableNames.typeDescSymbol (StableNames.typeKeyPair ty) :: "=" :: List.reverse frags))


{-| Returns `acc`, a list of text fragments with the last one first, with the
fragments for `expr` added, writing each global by its symbol
(`StableNames.symbolOf`) instead of its SpecId.

Returns `Nothing` when `expr` holds anything but literals, unit, references to
globals, calls of globals, lists, tuples and record creations. The types in
`expr` are not written, nor is a call's `CallInfo`.

-}
renderData : Mono.SpecializationRegistry -> Mono.MonoExpr -> List String -> Maybe (List String)
renderData registry expr acc =
    let
        all open close items =
            List.foldl (\e a -> Maybe.andThen (renderData registry e) a) (Just (open :: acc)) items
                |> Maybe.map ((::) close)

        sized tag str =
            tag ++ String.fromInt (String.length str) ++ ":" ++ str
    in
    case expr of
        Mono.MonoLiteral lit _ ->
            Just
                ((case lit of
                    Mono.LBool b ->
                        if b then
                            "T;"

                        else
                            "F;"

                    Mono.LInt i ->
                        "i" ++ String.fromInt i ++ ";"

                    Mono.LFloat f ->
                        "f" ++ String.fromFloat f ++ ";"

                    Mono.LChar c ->
                        sized "c" c

                    Mono.LStr str ->
                        sized "s" str
                 )
                    :: acc
                )

        Mono.MonoUnit ->
            Just ("u;" :: acc)

        Mono.MonoVarGlobal _ id _ ->
            Just (sized "g" (StableNames.symbolOf registry id) :: acc)

        Mono.MonoCall _ (Mono.MonoVarGlobal _ id _) args _ _ ->
            all (sized "C" (StableNames.symbolOf registry id) ++ "(") ")" args

        Mono.MonoList _ items _ ->
            all "[" "]" items

        Mono.MonoTupleCreate _ items _ ->
            all "(" ")" (Mono.tupleToList items)

        Mono.MonoRecordCreate fields _ ->
            List.foldl (\( f, e ) a -> Maybe.andThen (renderData registry e) (Maybe.map ((::) (sized "." f)) a)) (Just ("{" :: acc)) fields
                |> Maybe.map ((::) "}")

        _ ->
            Nothing


{-| Returns the registry's symbols with every hoist named by its owner, as
`hoistSymbols` describes, whether or not it has a content key. Crashes when no
spec in `nodes` refers to one of the hoists.
-}
hoistSymbolsByOwnerAll : Int -> Int -> Array.Array (Maybe Mono.MonoNode) -> Mono.SpecializationRegistry -> Array.Array String
hoistSymbolsByOwnerAll firstHoist endHoist nodes registry =
    let
        -- Each spec with the hoisted specs it refers to, in first-reference order.
        refsInOrder : List ( Int, List Int )
        refsInOrder =
            Array.foldl
                (\maybeNode ( i, acc ) ->
                    case maybeNode |> Maybe.andThen nodeBody of
                        Just body ->
                            let
                                hoists =
                                    MonoTraverse.foldExpr
                                        (\e hs ->
                                            case e of
                                                Mono.MonoVarGlobal _ h _ ->
                                                    if h >= firstHoist && not (List.member h hs) then
                                                        h :: hs

                                                    else
                                                        hs

                                                _ ->
                                                    hs
                                        )
                                        []
                                        body
                            in
                            if List.isEmpty hoists then
                                ( i + 1, acc )

                            else
                                ( i + 1, ( i, List.reverse hoists ) :: acc )

                        Nothing ->
                            ( i + 1, acc )
                )
                ( 0, [] )
                nodes
                |> Tuple.second
                |> List.reverse

        ownerOf : Dict Int ( String, Int )
        ownerOf =
            List.foldl
                (\( i, hs ) acc ->
                    let
                        sym =
                            StableNames.symbolOf registry i
                    in
                    List.foldl
                        (\h a ->
                            case Dict.get h a of
                                Just ( best, _ ) ->
                                    if sym < best then
                                        Dict.insert h ( sym, i ) a

                                    else
                                        a

                                Nothing ->
                                    Dict.insert h ( sym, i ) a
                        )
                        acc
                        hs
                )
                Dict.empty
                refsInOrder

        orphans =
            List.filter (\h -> not (Dict.member h ownerOf)) (List.range firstHoist (endHoist - 1))
    in
    case orphans of
        h :: _ ->
            crash ("CafHoist: orphan hoist " ++ String.fromInt h ++ ": no spec refers to it (NAME_001)")

        [] ->
            hoistSymbolsByOwner ownerOf refsInOrder registry


{-| Returns the registry's symbols with the hoists of each owner numbered and
named, as `hoistSymbols` describes. `ownerOf` gives each hoist its owner's symbol
and SpecId, and `refsInOrder` each spec's hoists in the order they are met.
-}
hoistSymbolsByOwner : Dict Int ( String, Int ) -> List ( Int, List Int ) -> Mono.SpecializationRegistry -> Array.Array String
hoistSymbolsByOwner ownerOf refsInOrder registry =
    List.foldl
        (\( i, hs ) symbols ->
            hs
                |> List.filter (\h -> Maybe.map Tuple.second (Dict.get h ownerOf) == Just i)
                |> List.indexedMap Tuple.pair
                |> List.foldl
                    (\( k, h ) acc ->
                        StableNames.setSymbol h (StableNames.derivedSymbol registry i (\sym -> sym ++ "_hoist_" ++ String.fromInt k)) acc
                    )
                    symbols
        )
        registry.symbols
        refsInOrder


{-| Returns the expression of a define, a tail function or a port, and `Nothing`
for any other node.
-}
nodeBody : Mono.MonoNode -> Maybe Mono.MonoExpr
nodeBody node =
    case node of
        Mono.MonoDefine e _ ->
            Just e

        Mono.MonoTailFunc _ e _ ->
            Just e

        Mono.MonoPortIncoming e _ ->
            Just e

        Mono.MonoPortOutgoing e _ ->
            Just e

        _ ->
            Nothing


{-| Returns `node` with candidates hoisted from the body and capture
expressions of a closure-valued `MonoDefine`, or from the body of a
`MonoTailFunc`. Any other node is returned unchanged; a `MonoDefine` whose body
is not a closure is already a CAF.
-}
hoistNode : Int -> Ctx -> Mono.MonoNode -> ( Mono.MonoNode, Ctx )
hoistNode minNodes ctx node =
    case node of
        Mono.MonoDefine (Mono.MonoClosure info body cty) ty ->
            let
                ( body1, ctx1 ) =
                    hoistBody minNodes ctx body

                ( capturesRev, ctx2 ) =
                    List.foldl
                        (\( n, ce, b ) ( acc, c ) ->
                            let
                                ( ce1, c1 ) =
                                    hoistBody minNodes c ce
                            in
                            ( ( n, ce1, b ) :: acc, c1 )
                        )
                        ( [], ctx1 )
                        info.captures
            in
            ( Mono.MonoDefine
                (Mono.MonoClosure { info | captures = List.reverse capturesRev } body1 cty)
                ty
            , ctx2
            )

        Mono.MonoDefine _ _ ->
            ( node, ctx )

        Mono.MonoTailFunc params body ty ->
            let
                ( body1, ctx1 ) =
                    hoistBody minNodes ctx body
            in
            ( Mono.MonoTailFunc params body1 ty, ctx1 )

        _ ->
            ( node, ctx )


{-| Returns `body` with its eligible-maximal candidates replaced by references
to specs, finding the candidates in one walk and replacing them in a second. A body with no
candidates is returned as it was.
-}
hoistBody : Int -> Ctx -> Mono.MonoExpr -> ( Mono.MonoExpr, Ctx )
hoistBody minNodes ctx body =
    let
        ( _, cands, ctx1 ) =
            collectExpr minNodes ctx body
    in
    if List.isEmpty cands then
        ( body, ctx1 )

    else
        replaceExpr cands ctx1 body



-- ====== PHASE 1: COLLECT (pure analysis; Ctx only for skip counters) ======


{-| Returns the facts about `expr`, its eligible-maximal candidates, and `ctx`
with the skip counts raised for any closed subexpression an exclusion
rejected.

If `expr` itself is a candidate it is the only one returned; otherwise the
candidates are those `collectChildren` returns.

-}
collectExpr : Int -> Ctx -> Mono.MonoExpr -> ( Info, List Candidate, Ctx )
collectExpr minNodes ctx expr =
    let
        ( innerInfo, childCands, ctx1 ) =
            collectChildren minNodes ctx expr

        info =
            { innerInfo | size = innerInfo.size + 1 }
    in
    if Set.isEmpty info.free && candidateIn ctx expr then
        let
            ty =
                Mono.typeOf expr

            bump f =
                { ctx1 | stats = f ctx1.stats }
        in
        if info.size < minNodes then
            ( info, childCands, ctx1 )

        else if not (valueAbi ty) then
            ( info, childCands, bump (\s -> { s | skippedScalar = s.skippedScalar + 1 }) )

        else if isFnType ty then
            ( info, childCands, bump (\s -> { s | skippedFnType = s.skippedFnType + 1 }) )

        else if info.hasDebug then
            ( info, childCands, bump (\s -> { s | skippedDebug = s.skippedDebug + 1 }) )

        else if typeTouchesBytes ty || bytesHeaded expr then
            ( info, childCands, bump (\s -> { s | skippedBytes = s.skippedBytes + 1 }) )

        else
            ( info
            , [ { expr = expr, size = info.size, hasClosure = info.hasClosure } ]
            , ctx1
            )

    else
        ( info, childCands, ctx1 )


{-| Returns the combined facts of the children of `expr`, not counting `expr`
itself in the size, and the candidates to take from them. There are none to take
from a call for which `callsBytesPackage` holds.

A name bound by `expr` (a closure's parameters and captures, a `let`, a
destructured name) is removed from the free names of the part it scopes over. The
name of a `MonoDef` is removed from the `let`'s body but not from its own
definition, so a `let` of a local function that refers to itself, other than a
`MonoTailDef`, is not closed. A tail call's function name, a destructuring's source
variable, and both names of a `case` are counted as free, so an expression
containing them is closed only if a binding inside it binds them.

-}
collectChildren : Int -> Ctx -> Mono.MonoExpr -> ( Info, List Candidate, Ctx )
collectChildren minNodes ctx expr =
    let
        go =
            collectExpr minNodes

        goList c exprs =
            List.foldl
                (\e ( i, cs, cx ) ->
                    let
                        ( ei, ecs, cx1 ) =
                            go cx e
                    in
                    ( mergeInfo i ei, cs ++ ecs, cx1 )
                )
                ( leafInfo, [], c )
                exprs
    in
    case expr of
        Mono.MonoLiteral _ _ ->
            ( leafInfo, [], ctx )

        Mono.MonoVarLocal n _ ->
            ( { leafInfo | free = Set.singleton n }, [], ctx )

        Mono.MonoVarGlobal _ sid _ ->
            -- A global that may reach a Debug kernel bars the subtree just as a
            -- direct reference to one does.
            ( { leafInfo | hasDebug = not (BitSet.member sid ctx.debugFree) }, [], ctx )

        Mono.MonoVarKernel _ _ home _ _ ->
            ( { leafInfo | hasDebug = home == "Debug" }, [], ctx )

        Mono.MonoUnit ->
            ( leafInfo, [], ctx )

        Mono.MonoAccessorValue _ _ _ ->
            ( leafInfo, [], ctx )

        Mono.MonoList _ items _ ->
            goList ctx items

        Mono.MonoClosure info body _ ->
            let
                ( capInfo, capCands, ctx1 ) =
                    goList ctx (List.map (\( _, ce, _ ) -> ce) info.captures)

                ( bodyInfo, bodyCands, ctx2 ) =
                    go ctx1 body

                bound =
                    Set.fromList
                        (List.map Tuple.first info.params
                            ++ List.map (\( n, _, _ ) -> n) info.captures
                        )

                merged =
                    mergeInfo capInfo { bodyInfo | free = Set.diff bodyInfo.free bound }
            in
            ( { merged | hasClosure = True }, capCands ++ bodyCands, ctx2 )

        Mono.MonoCall _ func args _ _ ->
            if callsBytesPackage ctx func then
                -- Bytes fusion recognises some of these arguments by their form, such
                -- as the initial state of Bytes.Decode.loop, so none is hoisted from.
                let
                    ( i, _, ctx1 ) =
                        goList ctx (func :: args)
                in
                ( i, [], ctx1 )

            else
                goList ctx (func :: args)

        Mono.MonoTailCall n args _ ->
            let
                ( i, cs, ctx1 ) =
                    goList ctx (List.map Tuple.second args)
            in
            ( { i | free = Set.insert n i.free }, cs, ctx1 )

        Mono.MonoIf branches final _ ->
            goList ctx
                (final :: List.concatMap (\( c, t ) -> [ c, t ]) branches)

        Mono.MonoLet def body _ ->
            case def of
                Mono.MonoDef n bound ->
                    let
                        ( bi, bcs, ctx1 ) =
                            go ctx bound

                        ( boi, bocs, ctx2 ) =
                            go ctx1 body
                    in
                    ( mergeInfo bi { boi | free = Set.remove n boi.free }
                    , bcs ++ bocs
                    , ctx2
                    )

                Mono.MonoTailDef n params bound ->
                    let
                        ( bi, bcs, ctx1 ) =
                            go ctx bound

                        paramSet =
                            Set.insert n (Set.fromList (List.map Tuple.first params))

                        ( boi, bocs, ctx2 ) =
                            go ctx1 body
                    in
                    ( mergeInfo { bi | free = Set.diff bi.free paramSet }
                        { boi | free = Set.remove n boi.free }
                    , bcs ++ bocs
                    , ctx2
                    )

        Mono.MonoDestruct (Mono.MonoDestructor n path _) body _ ->
            let
                ( bi, bcs, ctx1 ) =
                    go ctx body
            in
            ( { bi | free = Set.insert (MonoTraverse.pathRoot path) (Set.remove n bi.free) }
            , bcs
            , ctx1
            )

        Mono.MonoCase s1 s2 decider branches _ ->
            let
                ( di, dcs, ctx1 ) =
                    collectDecider minNodes ctx decider

                ( bi, bcs, ctx2 ) =
                    goList ctx1 (List.map Tuple.second branches)

                merged =
                    mergeInfo di bi
            in
            ( { merged | free = Set.insert s1 (Set.insert s2 merged.free) }
            , dcs ++ bcs
            , ctx2
            )

        Mono.MonoRecordCreate fields _ ->
            goList ctx (List.map Tuple.second fields)

        Mono.MonoRecordAccess rec _ _ ->
            go ctx rec

        Mono.MonoRecordUpdate rec updates _ ->
            goList ctx (rec :: List.map Tuple.second updates)

        Mono.MonoTupleCreate _ items _ ->
            goList ctx (Mono.tupleToList items)


{-| Returns the combined facts and candidates of a `case` decision tree: the
bodies held inline at its leaves, with the variable each test reads counted as
free. A `Jump` leaf contributes nothing, since the branch it names is walked
with the `case`'s branch list.
-}
collectDecider : Int -> Ctx -> Mono.Decider Mono.MonoChoice -> ( Info, List Candidate, Ctx )
collectDecider minNodes ctx decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            collectExpr minNodes ctx e

        Mono.Leaf (Mono.Jump _) ->
            ( leafInfo, [], ctx )

        Mono.Chain tests succ fail ->
            let
                ( si, scs, ctx1 ) =
                    collectDecider minNodes ctx succ

                ( fi, fcs, ctx2 ) =
                    collectDecider minNodes ctx1 fail

                testFree =
                    List.foldl (\( dtPath, _ ) acc -> Set.insert (dtRoot dtPath) acc)
                        Set.empty
                        (NE.toList tests)

                merged =
                    mergeInfo si fi
            in
            ( { merged | free = Set.union testFree merged.free }, scs ++ fcs, ctx2 )

        Mono.FanOut dtPath edges fallback ->
            let
                ( ei, ecs, ctx1 ) =
                    List.foldl
                        (\( _, d ) ( i, cs, c ) ->
                            let
                                ( di, dcs, c1 ) =
                                    collectDecider minNodes c d
                            in
                            ( mergeInfo i di, cs ++ dcs, c1 )
                        )
                        ( leafInfo, [], ctx )
                        (NE.toList edges)

                ( fi, fcs, ctx2 ) =
                    collectDecider minNodes ctx1 fallback

                merged =
                    mergeInfo ei fi
            in
            ( { merged | free = Set.insert (dtRoot dtPath) merged.free }
            , ecs ++ fcs
            , ctx2
            )



-- ====== PHASE 2: REPLACE (top-down; stop at a replaced site) ======


{-| Returns `expr` with the subtrees found equal to one of `cands` replaced by
references to specs, and `ctx` updated with any new spec. A matching subtree is not looked inside,
and neither are the arguments of a call for which `callsBytesPackage` holds.
-}
replaceExpr : List Candidate -> Ctx -> Mono.MonoExpr -> ( Mono.MonoExpr, Ctx )
replaceExpr cands ctx expr =
    case List.filter (\c -> c.expr == expr) cands of
        c :: _ ->
            mintOrDedupe ctx c

        [] ->
            replaceChildren cands ctx expr


{-| Returns a reference to the spec that stands in place of `cand`.

A candidate with no closure reuses the spec minted earlier for a body equal to it
once regions are zeroed, at the same type and under the same `kindTagOf`;
otherwise, or if it contains a closure, a new spec is minted for it.

-}
mintOrDedupe : Ctx -> Candidate -> ( Mono.MonoExpr, Ctx )
mintOrDedupe ctx cand =
    let
        ty =
            Mono.typeOf cand.expr

        key : Maybe ( String, Mono.MonoExpr )
        key =
            if cand.hasClosure then
                Nothing

            else
                Just ( kindTagOf cand.expr, zeroRegions cand.expr )

        stats0 =
            ctx.stats

        sited =
            { stats0 | sites = stats0.sites + 1, origNodes = stats0.origNodes + cand.size }
    in
    case Maybe.andThen (\k -> findMinted k ty ctx.dedupe) key of
        Just sid ->
            ( Mono.MonoVarGlobal A.zero sid ty, { ctx | stats = { sited | deduped = stats0.deduped + 1 } } )

        Nothing ->
            ( Mono.MonoVarGlobal A.zero ctx.nextId ty
            , { ctx
                | nextId = ctx.nextId + 1
                , minted = { expr = cand.expr, tipe = ty, size = cand.size, shared = not cand.hasClosure } :: ctx.minted
                , dedupe = recordMinted key ty ctx.nextId ctx.dedupe
                , stats = { sited | hoisted = stats0.hoisted + 1 }
              }
            )


{-| Returns `expr` with `replaceExpr` applied to its children, threading `ctx`
through them in order. The arguments of a call for which `callsBytesPackage`
holds are left as they are.
-}
replaceChildren : List Candidate -> Ctx -> Mono.MonoExpr -> ( Mono.MonoExpr, Ctx )
replaceChildren cands ctx expr =
    let
        go =
            replaceExpr cands

        goList c exprs =
            let
                ( rev, c1 ) =
                    List.foldl
                        (\e ( acc, cx ) ->
                            let
                                ( e1, cx1 ) =
                                    go cx e
                            in
                            ( e1 :: acc, cx1 )
                        )
                        ( [], c )
                        exprs
            in
            ( List.reverse rev, c1 )
    in
    case expr of
        Mono.MonoLiteral _ _ ->
            ( expr, ctx )

        Mono.MonoVarLocal _ _ ->
            ( expr, ctx )

        Mono.MonoVarGlobal _ _ _ ->
            ( expr, ctx )

        Mono.MonoVarKernel _ _ _ _ _ ->
            ( expr, ctx )

        Mono.MonoUnit ->
            ( expr, ctx )

        Mono.MonoAccessorValue _ _ _ ->
            ( expr, ctx )

        Mono.MonoList region items ty ->
            let
                ( items1, ctx1 ) =
                    goList ctx items
            in
            ( Mono.MonoList region items1 ty, ctx1 )

        Mono.MonoClosure info body ty ->
            let
                ( capturesRev, ctx1 ) =
                    List.foldl
                        (\( n, ce, b ) ( acc, c ) ->
                            let
                                ( ce1, c1 ) =
                                    go c ce
                            in
                            ( ( n, ce1, b ) :: acc, c1 )
                        )
                        ( [], ctx )
                        info.captures

                ( body1, ctx2 ) =
                    go ctx1 body
            in
            ( Mono.MonoClosure { info | captures = List.reverse capturesRev } body1 ty
            , ctx2
            )

        Mono.MonoCall region func args ty callInfo ->
            let
                ( func1, ctx1 ) =
                    go ctx func

                ( args1, ctx2 ) =
                    if callsBytesPackage ctx func then
                        -- As in the first walk, which took no candidate from there: an argument
                        -- equal to a candidate elsewhere in the body stays as written.
                        ( args, ctx1 )

                    else
                        goList ctx1 args
            in
            ( Mono.MonoCall region func1 args1 ty callInfo, ctx2 )

        Mono.MonoTailCall n args ty ->
            let
                ( argsRev, ctx1 ) =
                    List.foldl
                        (\( an, ae ) ( acc, c ) ->
                            let
                                ( ae1, c1 ) =
                                    go c ae
                            in
                            ( ( an, ae1 ) :: acc, c1 )
                        )
                        ( [], ctx )
                        args
            in
            ( Mono.MonoTailCall n (List.reverse argsRev) ty, ctx1 )

        Mono.MonoIf branches final ty ->
            let
                ( branchesRev, ctx1 ) =
                    List.foldl
                        (\( c, t ) ( acc, cx ) ->
                            let
                                ( c1, cx1 ) =
                                    go cx c

                                ( t1, cx2 ) =
                                    go cx1 t
                            in
                            ( ( c1, t1 ) :: acc, cx2 )
                        )
                        ( [], ctx )
                        branches

                ( final1, ctx2 ) =
                    go ctx1 final
            in
            ( Mono.MonoIf (List.reverse branchesRev) final1 ty, ctx2 )

        Mono.MonoLet def body ty ->
            let
                ( def1, ctx1 ) =
                    case def of
                        Mono.MonoDef n bound ->
                            let
                                ( bound1, c1 ) =
                                    go ctx bound
                            in
                            ( Mono.MonoDef n bound1, c1 )

                        Mono.MonoTailDef n params bound ->
                            let
                                ( bound1, c1 ) =
                                    go ctx bound
                            in
                            ( Mono.MonoTailDef n params bound1, c1 )

                ( body1, ctx2 ) =
                    go ctx1 body
            in
            ( Mono.MonoLet def1 body1 ty, ctx2 )

        Mono.MonoDestruct d body ty ->
            let
                ( body1, ctx1 ) =
                    go ctx body
            in
            ( Mono.MonoDestruct d body1 ty, ctx1 )

        Mono.MonoCase s1 s2 decider branches ty ->
            let
                ( decider1, ctx1 ) =
                    replaceDecider cands ctx decider

                ( branchesRev, ctx2 ) =
                    List.foldl
                        (\( idx, e ) ( acc, c ) ->
                            let
                                ( e1, c1 ) =
                                    go c e
                            in
                            ( ( idx, e1 ) :: acc, c1 )
                        )
                        ( [], ctx1 )
                        branches
            in
            ( Mono.MonoCase s1 s2 decider1 (List.reverse branchesRev) ty, ctx2 )

        Mono.MonoRecordCreate fields ty ->
            let
                ( fieldsRev, ctx1 ) =
                    List.foldl
                        (\( n, e ) ( acc, c ) ->
                            let
                                ( e1, c1 ) =
                                    go c e
                            in
                            ( ( n, e1 ) :: acc, c1 )
                        )
                        ( [], ctx )
                        fields
            in
            ( Mono.MonoRecordCreate (List.reverse fieldsRev) ty, ctx1 )

        Mono.MonoRecordAccess rec field ty ->
            let
                ( rec1, ctx1 ) =
                    go ctx rec
            in
            ( Mono.MonoRecordAccess rec1 field ty, ctx1 )

        Mono.MonoRecordUpdate rec updates ty ->
            let
                ( rec1, ctx1 ) =
                    go ctx rec

                ( updatesRev, ctx2 ) =
                    List.foldl
                        (\( n, e ) ( acc, c ) ->
                            let
                                ( e1, c1 ) =
                                    go c e
                            in
                            ( ( n, e1 ) :: acc, c1 )
                        )
                        ( [], ctx1 )
                        updates
            in
            ( Mono.MonoRecordUpdate rec1 (List.reverse updatesRev) ty, ctx2 )

        Mono.MonoTupleCreate region items ty ->
            let
                ( items1, ctx1 ) =
                    Mono.tupleMapAccum (\e c -> go c e) ctx items
            in
            ( Mono.MonoTupleCreate region items1 ty, ctx1 )


{-| Returns a `case` decision tree with `replaceExpr` applied to the bodies held
inline at its leaves.
-}
replaceDecider : List Candidate -> Ctx -> Mono.Decider Mono.MonoChoice -> ( Mono.Decider Mono.MonoChoice, Ctx )
replaceDecider cands ctx decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            let
                ( e1, ctx1 ) =
                    replaceExpr cands ctx e
            in
            ( Mono.Leaf (Mono.Inline e1), ctx1 )

        Mono.Leaf (Mono.Jump j) ->
            ( Mono.Leaf (Mono.Jump j), ctx )

        Mono.Chain tests succ fail ->
            let
                ( succ1, ctx1 ) =
                    replaceDecider cands ctx succ

                ( fail1, ctx2 ) =
                    replaceDecider cands ctx1 fail
            in
            ( Mono.Chain tests succ1 fail1, ctx2 )

        Mono.FanOut dtPath edges fallback ->
            let
                ( ctx1, edges1 ) =
                    NE.mapAccuml
                        (\c ( t, d ) ->
                            let
                                ( d1, c1 ) =
                                    replaceDecider cands c d
                            in
                            ( c1, ( t, d1 ) )
                        )
                        ctx
                        edges

                ( fallback1, ctx2 ) =
                    replaceDecider cands ctx1 fallback
            in
            ( Mono.FanOut dtPath edges1 fallback1, ctx2 )



-- ====== ELIGIBILITY ======


{-| Tells whether `expr` is of a kind `run` may hoist in the mode of `ctx`:
`isConstDataCandidate` in data-only mode, and `candidateKind` otherwise.
-}
candidateIn : Ctx -> Mono.MonoExpr -> Bool
candidateIn ctx expr =
    if ctx.dataOnly then
        isConstDataCandidate ctx.ctorSpecs expr

    else
        candidateKind expr


{-| Returns the SpecIds of the constructor nodes, `MonoCtor` and `MonoEnum`. A
call of one builds data and computes nothing else.
-}
constructorSpecs : Array.Array (Maybe Mono.MonoNode) -> BitSet
constructorSpecs nodes =
    Array.foldl
        (\maybeNode ( acc, i ) ->
            case maybeNode of
                Just (Mono.MonoCtor _ _ _) ->
                    ( BitSet.insert i acc, i + 1 )

                Just (Mono.MonoEnum _ _ _ _) ->
                    ( BitSet.insert i acc, i + 1 )

                _ ->
                    ( acc, i + 1 )
        )
        ( BitSet.emptyWithSize (Array.length nodes), 0 )
        nodes
        |> Tuple.first


{-| Tells whether `expr` is a data-only candidate: a non-empty list, a tuple, a
record or a constructor application that is constant data (`isConstData`) and
holds at least one non-empty list, tuple or record (`hasContainer`).
-}
isConstDataCandidate : BitSet -> Mono.MonoExpr -> Bool
isConstDataCandidate ctors expr =
    let
        rootKind =
            case expr of
                Mono.MonoList _ items _ ->
                    not (List.isEmpty items)

                Mono.MonoTupleCreate _ _ _ ->
                    True

                Mono.MonoRecordCreate _ _ ->
                    True

                Mono.MonoCall _ (Mono.MonoVarGlobal _ id _) _ _ _ ->
                    BitSet.member id ctors

                _ ->
                    False
    in
    rootKind && isConstData ctors expr && hasContainer expr


{-| Tells whether `expr` is built only from literals, unit, the constructors in
`ctors`, applied or not, and lists, tuples and records of those.
-}
isConstData : BitSet -> Mono.MonoExpr -> Bool
isConstData ctors expr =
    case expr of
        Mono.MonoLiteral _ _ ->
            True

        Mono.MonoUnit ->
            True

        Mono.MonoVarGlobal _ id _ ->
            BitSet.member id ctors

        Mono.MonoCall _ (Mono.MonoVarGlobal _ id _) args _ _ ->
            BitSet.member id ctors && List.all (isConstData ctors) args

        Mono.MonoList _ items _ ->
            List.all (isConstData ctors) items

        Mono.MonoTupleCreate _ items _ ->
            List.all (isConstData ctors) (Mono.tupleToList items)

        Mono.MonoRecordCreate fields _ ->
            List.all (isConstData ctors << Tuple.second) fields

        _ ->
            False


{-| Tells whether `expr`, which is constant data, holds a non-empty list, a tuple
or a record.
-}
hasContainer : Mono.MonoExpr -> Bool
hasContainer expr =
    case expr of
        Mono.MonoList _ items _ ->
            not (List.isEmpty items)

        Mono.MonoTupleCreate _ _ _ ->
            True

        Mono.MonoRecordCreate _ _ ->
            True

        Mono.MonoCall _ _ args _ _ ->
            List.any hasContainer args

        _ ->
            False


{-| Tells whether `expr` is of a kind worth hoisting: a call, `let`, `if`,
`case`, destructuring, record creation or update, tuple, or non-empty list.
-}
candidateKind : Mono.MonoExpr -> Bool
candidateKind expr =
    case expr of
        Mono.MonoCall _ _ _ _ _ ->
            True

        Mono.MonoLet _ _ _ ->
            True

        Mono.MonoIf _ _ _ ->
            True

        Mono.MonoCase _ _ _ _ _ ->
            True

        Mono.MonoDestruct _ _ _ ->
            True

        Mono.MonoRecordCreate _ _ ->
            True

        Mono.MonoRecordUpdate _ _ _ ->
            True

        Mono.MonoTupleCreate _ _ _ ->
            True

        Mono.MonoList _ items _ ->
            not (List.isEmpty items)

        _ ->
            False


{-| Tells whether a value of type `t` is not a scalar: false for `Int`,
`Float`, `Char` and a `number` type variable, true for every other type.
-}
valueAbi : Mono.MonoType -> Bool
valueAbi t =
    case t of
        Mono.MInt ->
            False

        Mono.MFloat ->
            False

        Mono.MChar ->
            False

        Mono.MVar _ Mono.CNumber ->
            False

        _ ->
            True


{-| Tells whether `t` is a function type. Only an `MFunction` counts, so a
type variable is never treated as a function type, whatever it stands for.
-}
isFnType : Mono.MonoType -> Bool
isFnType t =
    case t of
        Mono.MFunction _ _ _ ->
            True

        _ ->
            False


{-| Returns the specs of `reverseMapping` that are globals of the `elm/bytes`
package, as a set of spec ids.
-}
bytesPackageSpecs : Array.Array (Maybe ( Mono.Global, Mono.MonoType )) -> BitSet
bytesPackageSpecs reverseMapping =
    Array.foldl
        (\entry ( i, acc ) ->
            case entry of
                Just ( Mono.Global (ModuleName.Canonical pkg _) _, _ ) ->
                    if pkg == ( "elm", "bytes" ) then
                        ( i + 1, BitSet.insert i acc )

                    else
                        ( i + 1, acc )

                _ ->
                    ( i + 1, acc )
        )
        ( 0, BitSet.emptyWithSize (Array.length reverseMapping) )
        reverseMapping
        |> Tuple.second


{-| Tells whether `func`, a call's callee, is a global of the `elm/bytes`
package in data-only mode (`ctx.bytesSpecs` is empty otherwise).
-}
callsBytesPackage : Ctx -> Mono.MonoExpr -> Bool
callsBytesPackage ctx func =
    case func of
        Mono.MonoVarGlobal _ sid _ ->
            BitSet.member sid ctx.bytesSpecs

        _ ->
            False


{-| Tells whether `t` contains a custom type from the `elm/bytes` package,
looking through custom type arguments, lists, tuples and records, but not into
function types: a function returning an encoder does not count. Neither does a
custom type that has a value of such a type only in a constructor's field.
-}
typeTouchesBytes : Mono.MonoType -> Bool
typeTouchesBytes t =
    case t of
        Mono.MCustom (ModuleName.Canonical pkg _) _ args ->
            pkg == ( "elm", "bytes" ) || List.any (\child -> typeTouchesBytes (Hash.value child)) args

        Mono.MList inner ->
            typeTouchesBytes (Hash.value inner)

        Mono.MTuple items ->
            List.any (\child -> typeTouchesBytes (Hash.value child)) (Mono.tupleToList items)

        Mono.MRecord fields ->
            Dict.foldl (\_ ft acc -> acc || typeTouchesBytes (Hash.value ft)) False fields

        Mono.MFunction _ _ _ ->
            False

        _ ->
            False


{-| Tells whether `expr` is a call whose callee is a kernel with home `Bytes`.
-}
bytesHeaded : Mono.MonoExpr -> Bool
bytesHeaded expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarKernel _ _ "Bytes" _ _) _ _ _ ->
            True

        _ ->
            False


{-| Returns the variable a decision-tree path starts from.
-}
dtRoot : Mono.MonoDtPath -> Name.Name
dtRoot path =
    case path of
        Mono.DtRoot n _ ->
            n

        Mono.DtIndex _ _ _ rest ->
            dtRoot rest

        Mono.DtUnbox _ rest ->
            dtRoot rest



-- ====== DEDUPE MACHINERY ======


{-| Returns `expr` with every source region in it set to `A.zero`, so that two
copies of an expression from different places compare equal under `==`.

Nothing else is changed: local names, closure `lambdaId`s and `CallInfo`s are
kept, so expressions that differ in any of them still compare unequal.

-}
zeroRegions : Mono.MonoExpr -> Mono.MonoExpr
zeroRegions expr =
    case expr of
        Mono.MonoLiteral l ty ->
            Mono.MonoLiteral l ty

        Mono.MonoVarLocal n ty ->
            Mono.MonoVarLocal n ty

        Mono.MonoVarGlobal _ sid ty ->
            Mono.MonoVarGlobal A.zero sid ty

        Mono.MonoVarKernel _ p h n ty ->
            Mono.MonoVarKernel A.zero p h n ty

        Mono.MonoUnit ->
            Mono.MonoUnit

        Mono.MonoAccessorValue _ n ty ->
            Mono.MonoAccessorValue A.zero n ty

        Mono.MonoList _ items ty ->
            Mono.MonoList A.zero (List.map zeroRegions items) ty

        Mono.MonoClosure info body ty ->
            Mono.MonoClosure
                { info | captures = List.map (\( n, ce, b ) -> ( n, zeroRegions ce, b )) info.captures }
                (zeroRegions body)
                ty

        Mono.MonoCall _ func args ty callInfo ->
            Mono.MonoCall A.zero (zeroRegions func) (List.map zeroRegions args) ty callInfo

        Mono.MonoTailCall n args ty ->
            Mono.MonoTailCall n (List.map (\( an, ae ) -> ( an, zeroRegions ae )) args) ty

        Mono.MonoIf branches final ty ->
            Mono.MonoIf
                (List.map (\( c, t ) -> ( zeroRegions c, zeroRegions t )) branches)
                (zeroRegions final)
                ty

        Mono.MonoLet def body ty ->
            Mono.MonoLet (zeroRegionsDef def) (zeroRegions body) ty

        Mono.MonoDestruct d body ty ->
            Mono.MonoDestruct d (zeroRegions body) ty

        Mono.MonoCase s1 s2 decider branches ty ->
            Mono.MonoCase s1
                s2
                (zeroRegionsDecider decider)
                (List.map (\( i, e ) -> ( i, zeroRegions e )) branches)
                ty

        Mono.MonoRecordCreate fields ty ->
            Mono.MonoRecordCreate (List.map (\( n, e ) -> ( n, zeroRegions e )) fields) ty

        Mono.MonoRecordAccess rec field ty ->
            Mono.MonoRecordAccess (zeroRegions rec) field ty

        Mono.MonoRecordUpdate rec updates ty ->
            Mono.MonoRecordUpdate (zeroRegions rec)
                (List.map (\( n, e ) -> ( n, zeroRegions e )) updates)
                ty

        Mono.MonoTupleCreate _ items ty ->
            Mono.MonoTupleCreate A.zero (Mono.tupleMap zeroRegions items) ty


{-| Returns a local definition with `zeroRegions` applied to its body.
-}
zeroRegionsDef : Mono.MonoDef -> Mono.MonoDef
zeroRegionsDef def =
    case def of
        Mono.MonoDef n e ->
            Mono.MonoDef n (zeroRegions e)

        Mono.MonoTailDef n params e ->
            Mono.MonoTailDef n params (zeroRegions e)


{-| Returns a `case` decision tree with `zeroRegions` applied to the bodies held
inline at its leaves.
-}
zeroRegionsDecider : Mono.Decider Mono.MonoChoice -> Mono.Decider Mono.MonoChoice
zeroRegionsDecider decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            Mono.Leaf (Mono.Inline (zeroRegions e))

        Mono.Leaf (Mono.Jump j) ->
            Mono.Leaf (Mono.Jump j)

        Mono.Chain tests succ fail ->
            Mono.Chain tests (zeroRegionsDecider succ) (zeroRegionsDecider fail)

        Mono.FanOut path edges fallback ->
            Mono.FanOut path
                (NE.map (\( t, d ) -> ( t, zeroRegionsDecider d )) edges)
                (zeroRegionsDecider fallback)


{-| Returns a short tag for the kind of `expr`'s top node, used to divide
expressions into buckets before comparing them in full.

A call's tag also names its callee when the callee is a global (by SpecId) or a
kernel (by home and name), and a list's tag includes its length. Two
expressions with different tags are never equal, so the tag decides only how
large each bucket is, never which expressions are found equal.

-}
kindTagOf : Mono.MonoExpr -> String
kindTagOf expr =
    let
        headTag func =
            case func of
                Mono.MonoVarGlobal _ sid _ ->
                    "g" ++ String.fromInt sid

                Mono.MonoVarKernel _ _ home name _ ->
                    "k" ++ home ++ "." ++ name

                _ ->
                    "dyn"
    in
    case expr of
        Mono.MonoCall _ func _ _ _ ->
            "c:" ++ headTag func

        Mono.MonoLet _ _ _ ->
            "l"

        Mono.MonoIf _ _ _ ->
            "i"

        Mono.MonoCase _ _ _ _ _ ->
            "k"

        Mono.MonoDestruct _ _ _ ->
            "d"

        Mono.MonoRecordCreate _ _ ->
            "r"

        Mono.MonoRecordUpdate _ _ _ ->
            "u"

        Mono.MonoTupleCreate _ _ _ ->
            "t"

        Mono.MonoList _ items _ ->
            "s" ++ String.fromInt (List.length items)

        _ ->
            "x"
