module Compiler.MonoOpt.CafHoist exposing
    ( Config, Mode(..), Hoisted, Minted, hoistNode
    , Stats, emptyStats, addStats, renderStats
    , Dedupe, findMinted, recordMinted
    , zeroRegions, kindTagOf, typeTouchesBytes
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

The pass has two modes (`Mode`). Full hoisting takes computations as well as data.
_Data-only_ mode takes only constant data, and is described below. The setting
`cafMemo.hoist.enabled` selects the first and `cafMemo.hoist.constData`, while
the other is off, the second. `Compiler.Config.default` selects data-only mode.

`hoistNode` is the pass on one node. It looks inside the body and the capture expressions of each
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
`safeSpecs` of `CsePurityRun.analyze`, whose docstring says what that set misses.
Data-only mode does without that set:
the only globals in what it hoists are constructors, which are all in the set. Neither a result for whose
type `typeTouchesBytes` answers `True`, such as an `elm/bytes` encoder, nor a call
whose callee is a `Bytes` kernel is hoisted.

The second walk, top-down, replaces the subtrees it finds equal under `==` to one
of the body's candidates and does not look inside a subtree it has replaced, nor
where the first walk takes nothing (see data-only mode below). `==` compares
source positions too, but no choice may rest on them: a node read from the state
file has none (`Compiler.Monomorphize.Solver.SpecState`), so two equal
expressions there can differ in a build that translated it.

So what is hoisted from a node depends on
the node, and on which of the specs it refers to are constructors, functions of
`elm/bytes` or free of `Debug`. The hoists of a node are its own at first.
`Compiler.MonoOpt.CafHoistRun` runs the pass on a whole program, and gives equal hoists of
different nodes one spec.

A candidate that contains no closure is shared in the node: one
whose body, with every source region set to `A.zero`, equals that of a spec
already minted at the same type reuses that spec instead of minting another.
Only regions are erased, so two copies that differ only in the names of their
local variables are not shared. A candidate that contains a closure gets a
spec of its own at every site, because a closure carries a `lambdaId`
identifying it. `zeroRegions` and `kindTagOf`, which build the key for this
sharing, are exposed for the other passes that compare expressions the same
way.

In data-only mode a candidate must also be constant data: a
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

@docs Config, Mode, Hoisted, Minted, hoistNode
@docs Stats, emptyStats, addStats, renderStats
@docs Dedupe, findMinted, recordMinted
@docs zeroRegions, kindTagOf, typeTouchesBytes

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Set exposing (Set)
import System.Crash exposing (crash)


{-| Counts describing what the pass did, to one node or to a program.

`sites` is the number of subexpressions replaced, which is `hoisted` (specs
minted) plus `deduped` (sites given a spec minted earlier). `skippedBudget`
counts sites that `Compiler.MonoOpt.CafHoistRun` left in place because its limit had been reached.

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
kernel, or, in full hoisting, a global spec outside `debugFree`.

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
an equal body may share the spec, which one with a closure may not. `content` is its
content key (`dataContentKey`), if it has one.
-}
type alias Minted =
    { expr : Mono.MonoExpr
    , tipe : Mono.MonoType
    , size : Int
    , shared : Bool
    , content : Maybe String
    }


{-| Finds the spec minted for a closure-free body: by `kindTagOf` and then by type,
each region-zeroed body with its SpecId.
-}
type alias Dedupe =
    Dict String (Mono.SpecMap (List ( Mono.MonoExpr, Int )))


{-| What the pass may take, with what it asks about other specs.

`ConstantData` is data-only mode. `constructors` has the symbol of each constructor and each value
of an enumeration, and nothing for any other spec. `bytesFunctions` holds the specs of the
`elm/bytes` package.

`Everything` is full hoisting. `debugFree` is the set `safeSpecs` of `CsePurityRun.analyze`, and
`symbols` has the symbol of each spec. A build with it on does all of the work
(`Compiler.Config.CafHoistConfig`), since what is shared then depends on the whole program.

-}
type Mode
    = ConstantData { constructors : Reads.SpecTable String, bytesFunctions : Reads.SpecSet }
    | Everything { debugFree : Reads.SpecSet, symbols : Reads.SpecTable String }


{-| How to hoist: the least size, in nodes, of what is hoisted, the SpecId of a node's first hoist,
and the mode. Every node numbers its hoists from the same `firstHoist`, which must be more than any
SpecId of the program.
-}
type alias Config =
    { minNodes : Int
    , firstHoist : Mono.SpecId
    , mode : Mode
    }


{-| A node after the pass, with its hoists in the order of their numbers, and the counts.
-}
type alias Hoisted =
    { node : Mono.MonoNode
    , minted : List Minted
    , stats : Stats
    }


{-| The state carried through one node by `hoistNode`.

`nextId` is the SpecId the next minted spec receives. `minted` holds the
specs minted so far, the most recent first. `dedupe`
finds the spec already minted for a closure-free candidate. `notes` holds what was asked for and is
not loaded.

-}
type alias Ctx =
    { nextId : Mono.SpecId
    , minted : List Minted
    , dedupe : Dedupe
    , stats : Stats
    , notes : Reads.Notes
    }



-- ====== DEDUPE ======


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


{-| Returns the content key of a hoisted body: the name of its type's descriptor,
which only types of one layout share, and the body as `renderData` writes it.
It is `Absent` when what `renderData` returns is.

Constant data has a key, but having one is no proof of constant data: in full
hoisting a call of an ordinary function on such arguments has one as well.

-}
dataContentKey : Reads.SpecTable String -> Mono.MonoExpr -> Mono.MonoType -> Reads.Read String
dataContentKey symbols body ty =
    case renderData symbols body (Reads.Known []) of
        Reads.Known frags ->
            Reads.Known (String.concat (StableNames.typeDescSymbol (StableNames.typeKeyPair ty) :: "=" :: List.reverse frags))

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss


{-| Returns `sofar`, a list of text fragments with the last one first, with the
fragments for `expr` added, writing each global by its symbol in `symbols` instead of its SpecId.

It is `Absent` when `expr` holds anything but literals, unit, references to
globals, calls of globals, lists, tuples and record creations. The types in
`expr` are not written, nor is a call's `CallInfo`. Crashes for a global that has no symbol.

-}
renderData : Reads.SpecTable String -> Mono.MonoExpr -> Reads.Read (List String) -> Reads.Read (List String)
renderData symbols expr sofar =
    let
        write : String -> Reads.Read (List String) -> Reads.Read (List String)
        write frag before =
            case before of
                Reads.Known frags ->
                    Reads.Known (frag :: frags)

                Reads.Absent ->
                    Reads.Absent

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        writeSymbol : Mono.SpecId -> (String -> String) -> Reads.Read (List String) -> Reads.Read (List String)
        writeSymbol specId toFrag before =
            case Reads.ofSpec specId symbols of
                Reads.Known symbol ->
                    write (toFrag symbol) before

                Reads.Absent ->
                    crash ("CafHoist: spec " ++ String.fromInt specId ++ " has no symbol (NAME_001)")

                Reads.NotLoaded miss ->
                    alsoMissing miss before

        all : String -> List Mono.MonoExpr -> Reads.Read (List String) -> Reads.Read (List String)
        all close items before =
            write close (List.foldl (renderData symbols) before items)

        sized : String -> String -> String
        sized tag str =
            tag ++ String.fromInt (String.length str) ++ ":" ++ str
    in
    case expr of
        Mono.MonoLiteral lit _ ->
            write
                (case lit of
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
                sofar

        Mono.MonoUnit ->
            write "u;" sofar

        Mono.MonoVarGlobal _ id _ ->
            writeSymbol id (sized "g") sofar

        Mono.MonoCall _ (Mono.MonoVarGlobal _ id _) args _ _ ->
            all ")" args (writeSymbol id (\symbol -> sized "C" symbol ++ "(") sofar)

        Mono.MonoList _ items _ ->
            all "]" items (write "[" sofar)

        Mono.MonoTupleCreate _ items _ ->
            all ")" (Mono.tupleToList items) (write "(" sofar)

        Mono.MonoRecordCreate fields _ ->
            write "}" (List.foldl (\( f, e ) before -> renderData symbols e (write (sized "." f) before)) (write "{" sofar) fields)

        _ ->
            Reads.Absent


{-| Returns an answer that also needs what `miss` is about. `Absent` stays so: it was found without that.
-}
alsoMissing : Reads.Miss -> Reads.Read a -> Reads.Read a
alsoMissing miss answer =
    case answer of
        Reads.Known _ ->
            Reads.NotLoaded miss

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded another ->
            Reads.NotLoaded (Reads.both another miss)


{-| Returns `node` with candidates hoisted from the body and capture
expressions of a closure-valued `MonoDefine`, or from the body of a
`MonoTailFunc`. Any other node is returned unchanged; a `MonoDefine` whose body
is not a closure is already a CAF.
-}
hoistNode : Config -> Mono.MonoNode -> Reads.Noted Hoisted
hoistNode cfg node =
    let
        ( node1, end ) =
            hoistIn cfg { nextId = cfg.firstHoist, minted = [], dedupe = Dict.empty, stats = emptyStats, notes = Reads.noNotes } node
    in
    Reads.noted end.notes { node = node1, minted = List.reverse end.minted, stats = end.stats }


{-| Does what `hoistNode` says, from and to a state.
-}
hoistIn : Config -> Ctx -> Mono.MonoNode -> ( Mono.MonoNode, Ctx )
hoistIn cfg ctx node =
    case node of
        Mono.MonoDefine (Mono.MonoClosure info body cty) ty ->
            let
                ( body1, ctx1 ) =
                    hoistBody cfg ctx body

                ( capturesRev, ctx2 ) =
                    List.foldl
                        (\( n, ce, b ) ( acc, c ) ->
                            let
                                ( ce1, c1 ) =
                                    hoistBody cfg c ce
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
                    hoistBody cfg ctx body
            in
            ( Mono.MonoTailFunc params body1 ty, ctx1 )

        _ ->
            ( node, ctx )


{-| Returns `body` with its eligible-maximal candidates replaced by references
to specs, finding the candidates in one walk and replacing them in a second. A body with no
candidates is returned as it was.
-}
hoistBody : Config -> Ctx -> Mono.MonoExpr -> ( Mono.MonoExpr, Ctx )
hoistBody cfg ctx body =
    let
        ( _, cands, ctx1 ) =
            collectExpr cfg ctx body
    in
    if List.isEmpty cands then
        ( body, ctx1 )

    else
        replaceExpr cfg cands ctx1 body



-- ====== PHASE 1: COLLECT (pure analysis; Ctx only for skip counters) ======


{-| Returns the facts about `expr`, its eligible-maximal candidates, and `ctx`
with the skip counts raised for any closed subexpression an exclusion
rejected.

If `expr` itself is a candidate it is the only one returned; otherwise the
candidates are those `collectChildren` returns.

-}
collectExpr : Config -> Ctx -> Mono.MonoExpr -> ( Info, List Candidate, Ctx )
collectExpr cfg ctx expr =
    let
        ( innerInfo, childCands, ctx1 ) =
            collectChildren cfg ctx expr

        info =
            { innerInfo | size = innerInfo.size + 1 }
    in
    -- What is too small is not asked about.
    if not (Set.isEmpty info.free) || info.size < cfg.minNodes then
        ( info, childCands, ctx1 )

    else
        case candidateIn cfg.mode expr of
            Reads.Known () ->
                let
                    ty =
                        Mono.typeOf expr

                    bump f =
                        { ctx1 | stats = f ctx1.stats }
                in
                if not (valueAbi ty) then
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

            Reads.Absent ->
                ( info, childCands, ctx1 )

            Reads.NotLoaded miss ->
                ( info, childCands, { ctx1 | notes = Reads.note miss ctx1.notes } )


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
collectChildren : Config -> Ctx -> Mono.MonoExpr -> ( Info, List Candidate, Ctx )
collectChildren cfg ctx expr =
    let
        go =
            collectExpr cfg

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
            -- direct reference to one does. The only globals in constant data are constructors.
            case cfg.mode of
                ConstantData _ ->
                    ( leafInfo, [], ctx )

                Everything { debugFree } ->
                    case Reads.has sid debugFree of
                        Reads.Known () ->
                            ( leafInfo, [], ctx )

                        Reads.Absent ->
                            ( { leafInfo | hasDebug = True }, [], ctx )

                        Reads.NotLoaded miss ->
                            ( leafInfo, [], { ctx | notes = Reads.note miss ctx.notes } )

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
            let
                ( info, cands, ctx1 ) =
                    goList ctx (func :: args)
            in
            case callsBytesPackage cfg.mode func of
                Reads.Known () ->
                    -- Bytes fusion recognises some of these arguments by their form, such
                    -- as the initial state of Bytes.Decode.loop, so none is hoisted from.
                    ( info, [], ctx1 )

                Reads.Absent ->
                    ( info, cands, ctx1 )

                Reads.NotLoaded miss ->
                    ( info, cands, { ctx1 | notes = Reads.note miss ctx1.notes } )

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
                    collectDecider cfg ctx decider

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
collectDecider : Config -> Ctx -> Mono.Decider Mono.MonoChoice -> ( Info, List Candidate, Ctx )
collectDecider cfg ctx decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            collectExpr cfg ctx e

        Mono.Leaf (Mono.Jump _) ->
            ( leafInfo, [], ctx )

        Mono.Chain tests succ fail ->
            let
                ( si, scs, ctx1 ) =
                    collectDecider cfg ctx succ

                ( fi, fcs, ctx2 ) =
                    collectDecider cfg ctx1 fail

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
                                    collectDecider cfg c d
                            in
                            ( mergeInfo i di, cs ++ dcs, c1 )
                        )
                        ( leafInfo, [], ctx )
                        (NE.toList edges)

                ( fi, fcs, ctx2 ) =
                    collectDecider cfg ctx1 fallback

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
replaceExpr : Config -> List Candidate -> Ctx -> Mono.MonoExpr -> ( Mono.MonoExpr, Ctx )
replaceExpr cfg cands ctx expr =
    case List.filter (\c -> c.expr == expr) cands of
        c :: _ ->
            mintOrDedupe cfg ctx c

        [] ->
            replaceChildren cfg cands ctx expr


{-| Returns a reference to the spec that stands in place of `cand`.

A candidate with no closure reuses the spec minted earlier for a body equal to it
once regions are zeroed, at the same type and under the same `kindTagOf`;
otherwise, or if it contains a closure, a new spec is minted for it.

-}
mintOrDedupe : Config -> Ctx -> Candidate -> ( Mono.MonoExpr, Ctx )
mintOrDedupe cfg ctx cand =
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
            let
                mint : Maybe String -> Reads.Notes -> ( Mono.MonoExpr, Ctx )
                mint content notes =
                    ( Mono.MonoVarGlobal A.zero ctx.nextId ty
                    , { nextId = ctx.nextId + 1
                      , minted = { expr = cand.expr, tipe = ty, size = cand.size, shared = not cand.hasClosure, content = content } :: ctx.minted
                      , dedupe = recordMinted key ty ctx.nextId ctx.dedupe
                      , stats = { sited | hoisted = stats0.hoisted + 1 }
                      , notes = notes
                      }
                    )
            in
            case dataContentKey (symbolsOf cfg.mode) cand.expr ty of
                Reads.Known content ->
                    mint (Just content) ctx.notes

                Reads.Absent ->
                    mint Nothing ctx.notes

                Reads.NotLoaded miss ->
                    mint Nothing (Reads.note miss ctx.notes)


{-| Returns the table with the symbols of the specs that what is hoisted can mention.
-}
symbolsOf : Mode -> Reads.SpecTable String
symbolsOf mode =
    case mode of
        ConstantData { constructors } ->
            constructors

        Everything { symbols } ->
            symbols


{-| Returns `expr` with `replaceExpr` applied to its children, threading `ctx`
through them in order. The arguments of a call for which `callsBytesPackage`
holds are left as they are.
-}
replaceChildren : Config -> List Candidate -> Ctx -> Mono.MonoExpr -> ( Mono.MonoExpr, Ctx )
replaceChildren cfg cands ctx expr =
    let
        go =
            replaceExpr cfg cands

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
                    case callsBytesPackage cfg.mode func of
                        Reads.Known () ->
                            -- As in the first walk, which took no candidate from there: an argument
                            -- equal to a candidate elsewhere in the body stays as written.
                            ( args, ctx1 )

                        Reads.Absent ->
                            goList ctx1 args

                        Reads.NotLoaded miss ->
                            -- The first walk has asked the same.
                            ( args, { ctx1 | notes = Reads.note miss ctx1.notes } )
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
                    replaceDecider cfg cands ctx decider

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
replaceDecider : Config -> List Candidate -> Ctx -> Mono.Decider Mono.MonoChoice -> ( Mono.Decider Mono.MonoChoice, Ctx )
replaceDecider cfg cands ctx decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            let
                ( e1, ctx1 ) =
                    replaceExpr cfg cands ctx e
            in
            ( Mono.Leaf (Mono.Inline e1), ctx1 )

        Mono.Leaf (Mono.Jump j) ->
            ( Mono.Leaf (Mono.Jump j), ctx )

        Mono.Chain tests succ fail ->
            let
                ( succ1, ctx1 ) =
                    replaceDecider cfg cands ctx succ

                ( fail1, ctx2 ) =
                    replaceDecider cfg cands ctx1 fail
            in
            ( Mono.Chain tests succ1 fail1, ctx2 )

        Mono.FanOut dtPath edges fallback ->
            let
                ( ctx1, edges1 ) =
                    NE.mapAccuml
                        (\c ( t, d ) ->
                            let
                                ( d1, c1 ) =
                                    replaceDecider cfg cands c d
                            in
                            ( c1, ( t, d1 ) )
                        )
                        ctx
                        edges

                ( fallback1, ctx2 ) =
                    replaceDecider cfg cands ctx1 fallback
            in
            ( Mono.FanOut dtPath edges1 fallback1, ctx2 )



-- ====== ELIGIBILITY ======


{-| Tells whether `expr` is of a kind that the pass may hoist in this mode:
`isConstDataCandidate` in data-only mode, and `candidateKind` otherwise.
-}
candidateIn : Mode -> Mono.MonoExpr -> Reads.Read ()
candidateIn mode expr =
    case mode of
        ConstantData { constructors } ->
            isConstDataCandidate constructors expr

        Everything _ ->
            if candidateKind expr then
                Reads.Known ()

            else
                Reads.Absent


{-| Tells whether `expr` is a data-only candidate: a non-empty list, a tuple, a
record or a constructor application that is constant data (`isConstData`) and
holds at least one non-empty list, tuple or record (`hasContainer`).
-}
isConstDataCandidate : Reads.SpecTable String -> Mono.MonoExpr -> Reads.Read ()
isConstDataCandidate constructors expr =
    let
        ifContainer : () -> Reads.Read ()
        ifContainer () =
            if hasContainer expr then
                isConstData constructors expr (Reads.Known ())

            else
                Reads.Absent
    in
    case expr of
        Mono.MonoList _ _ _ ->
            ifContainer ()

        Mono.MonoTupleCreate _ _ _ ->
            ifContainer ()

        Mono.MonoRecordCreate _ _ ->
            ifContainer ()

        Mono.MonoCall _ (Mono.MonoVarGlobal _ _ _) _ _ _ ->
            ifContainer ()

        _ ->
            Reads.Absent


{-| Tells whether `expr` is built only from literals, unit, the specs in
`constructors`, applied or not, and lists, tuples and records of those. `sofar` is the answer for what was looked at
before, and the one returned is for both.
-}
isConstData : Reads.SpecTable String -> Mono.MonoExpr -> Reads.Read () -> Reads.Read ()
isConstData constructors expr sofar =
    let
        all : List Mono.MonoExpr -> Reads.Read () -> Reads.Read ()
        all items before =
            List.foldl (isConstData constructors) before items

        isConstructor : Mono.SpecId -> Reads.Read ()
        isConstructor specId =
            case Reads.ofSpec specId constructors of
                Reads.Known _ ->
                    Reads.Known ()

                Reads.Absent ->
                    Reads.Absent

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        alone : () -> Reads.Read ()
        alone () =
            case expr of
                Mono.MonoLiteral _ _ ->
                    Reads.Known ()

                Mono.MonoUnit ->
                    Reads.Known ()

                Mono.MonoVarGlobal _ id _ ->
                    isConstructor id

                Mono.MonoCall _ (Mono.MonoVarGlobal _ id _) args _ _ ->
                    all args (isConstructor id)

                Mono.MonoList _ items _ ->
                    all items (Reads.Known ())

                Mono.MonoTupleCreate _ items _ ->
                    all (Mono.tupleToList items) (Reads.Known ())

                Mono.MonoRecordCreate fields _ ->
                    List.foldl (\( _, field ) -> isConstData constructors field) (Reads.Known ()) fields

                _ ->
                    Reads.Absent
    in
    case sofar of
        Reads.Known () ->
            alone ()

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            -- What follows can still say no without what is missing.
            alsoMissing miss (alone ())


{-| Tells whether `expr`, if it is constant data, holds a non-empty list, a tuple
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


{-| Tells whether `func`, a call's callee, is a global of the `elm/bytes`
package, which only matters in data-only mode: in the other one the answer is always `Absent`.
-}
callsBytesPackage : Mode -> Mono.MonoExpr -> Reads.Read ()
callsBytesPackage mode func =
    case ( mode, func ) of
        ( ConstantData { bytesFunctions }, Mono.MonoVarGlobal _ sid _ ) ->
            Reads.has sid bytesFunctions

        _ ->
            Reads.Absent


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
