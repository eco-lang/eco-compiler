module Compiler.GenerateMlir.ParamSplit exposing
    ( Facts, noFacts, factsOf
    , promoted
    )

{-| A function that is given a tuple, or another value with a few fields, and only takes
it apart can have the fields passed instead, so that a caller that has them need not
allocate the value. Such a function gets a second entry point, its `$psplit` worker, and
is then _promoted_. This module decides which functions are, and which of their
parameters are split.

Whether a function is promoted depends on its own body, on its callers, and on the other
promoted functions: a parameter may be passed on to another function whole if that one
splits it too. So the decision is made in two parts. `factsOf` says what one node adds
to it, from that node alone, with everything about another function left open, and
`promoted` decides from the facts of all the nodes, without seeing one. The facts of a
node can therefore be kept from an earlier build.

@docs Facts, noFacts, factsOf
@docs promoted

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Kv exposing (Kv)
import Set exposing (Set)
import System.Crash exposing (crash)



-- ====== FACTS ======


{-| What a node adds to the decision.

`params` has an entry for each parameter of a definition that is a function, and is
empty when none of them could be split and for any other node. `sites` are the calls in
the node that may be a reason to split a parameter of the callee.

-}
type alias Facts =
    { params : List (Maybe Param)
    , sites : List Site
    }


{-| A parameter that can be split if what its uses ask of other functions holds
(`Expr.paramSplitNeeds`), and how it would be.
-}
type alias Param =
    { kind : Mono.ContainerKind
    , plan : Ctx.SlotPlan
    , needs : Expr.SplitNeeds
    }


{-| A direct call of `callee`, with the arguments that may be in pieces already: the
position of each, and what it may be, the likeliest first. The first of these that turns
out to have a shape is the one that counts.
-}
type alias Site =
    { callee : Int
    , args : List ( Int, List Pieces )
    }


{-| Why the fields of a value may be at hand where it is used.

`Built` is a tuple literal. `Returned` is the result of a direct call to a spec with a
number of arguments: the spec may be a constructor or have a `$sret` worker. `OwnParam`
is the parameter with that index of the node itself, which its worker may be given in
pieces.

-}
type Pieces
    = Built Shape
    | Returned Int Int
    | OwnParam Int


{-| The shape of a value: `"t"` for a tuple, or `"c:"` followed by the constructor name,
and the number of fields.
-}
type alias Shape =
    ( String, Int )


{-| The facts of a node that adds nothing.
-}
noFacts : Facts
noFacts =
    { params = [], sites = [] }


{-| Returns the facts of a node. `ctorShapes` gives the constructors of the parameters'
and arguments' types. There are no facts with `psplitParams` off.
-}
factsOf : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoNode -> Facts
factsOf config ctorShapes node =
    if not config.psplitParams then
        noFacts

    else
        case node of
            Mono.MonoDefine expr _ ->
                let
                    params : List (Maybe Param)
                    params =
                        case expr of
                            Mono.MonoClosure closureInfo body _ ->
                                List.map (paramOf ctorShapes body) closureInfo.params

                            _ ->
                                []

                    names : Dict Name.Name (List Pieces)
                    names =
                        case expr of
                            Mono.MonoClosure closureInfo _ _ ->
                                List.map2 Tuple.pair closureInfo.params params
                                    |> List.indexedMap Tuple.pair
                                    |> List.foldl
                                        (\( i, ( ( name, _ ), param ) ) acc ->
                                            if param == Nothing then
                                                acc

                                            else
                                                Dict.insert name [ OwnParam i ] acc
                                        )
                                        Dict.empty

                            _ ->
                                Dict.empty
                in
                { params =
                    if List.any ((/=) Nothing) params then
                        params

                    else
                        []
                , sites = (scan ctorShapes expr { names = names, sites = [] }).sites
                }

            Mono.MonoTailFunc _ body _ ->
                { params = [], sites = (scan ctorShapes body { names = Dict.empty, sites = [] }).sites }

            _ ->
                noFacts


{-| Returns how the parameter could be split: a tuple into its elements, and a custom
type with one constructor of 2 to 6 fields into those. Returns `Nothing` for another type
and for a parameter whose uses in `body` rule it out.
-}
paramOf : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoExpr -> ( Name.Name, Mono.MonoType ) -> Maybe Param
paramOf ctorShapes body ( name, monoType ) =
    let
        with : Mono.ContainerKind -> (() -> Ctx.SlotPlan) -> Maybe Param
        with kind plan =
            Expr.paramSplitNeeds kind name body
                |> Maybe.map (\needs -> { kind = kind, plan = plan (), needs = needs })
    in
    case monoType of
        Mono.MTuple ts ->
            with (Mono.tupleContainerKind ts)
                (\() ->
                    let
                        layout =
                            Types.computeTupleLayout (Mono.tupleMap Hash.value ts)
                    in
                    { spec = Ctx.SplitTuple layout, slotTypes = Mono.tupleToList (Types.tupleSlotTypes layout) }
                )

        _ ->
            splittableCtor ctorShapes monoType
                |> Maybe.andThen
                    (\shape ->
                        with (Mono.CustomContainer shape.name)
                            (\() ->
                                let
                                    layout =
                                        Types.computeCtorLayout shape
                                in
                                { spec = Ctx.SplitCtor layout, slotTypes = Types.ctorSlotTypes layout }
                            )
                    )


{-| Returns the one constructor of a custom type if it has 2 to 6 fields.
-}
splittableCtor : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoType -> Maybe Mono.CtorShape
splittableCtor ctorShapes monoType =
    case monoType of
        Mono.MCustom _ _ _ ->
            case Mono.layoutMapGet monoType ctorShapes of
                Just [ shape ] ->
                    if List.length shape.fieldTypes >= 2 && List.length shape.fieldTypes <= 6 then
                        Just shape

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing



-- ====== CALL SITES ======


{-| The state of `scan`: what each local name met so far may be, and the sites.
-}
type alias Scan =
    { names : Dict Name.Name (List Pieces)
    , sites : List Site
    }


{-| Adds the sites in `expr`.

The walk is pre-order: a `let`'s value is scanned first, then its name is
recorded, then its body is scanned, so the calls in the body see the binding.
Scope is not followed exactly: a binding recorded in one branch stays visible after
it. A site too many is safe, because it only decides whether a worker is worth
having; each call is checked exactly when it is generated.

-}
scan : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoExpr -> Scan -> Scan
scan ctorShapes expr acc =
    let
        go : Mono.MonoExpr -> Scan -> Scan
        go =
            scan ctorShapes

        goList : List Mono.MonoExpr -> Scan -> Scan
        goList es a =
            List.foldl go a es
    in
    case expr of
        Mono.MonoLet (Mono.MonoDef name rhs) body _ ->
            let
                afterRhs : Scan
                afterRhs =
                    go rhs acc

                names : Dict Name.Name (List Pieces)
                names =
                    case piecesOf rhs of
                        Just ((Built _) as built) ->
                            Dict.insert name [ built ] acc.names

                        Just pieces ->
                            -- A call that gives nothing in pieces leaves an earlier
                            -- binding of the name standing.
                            Dict.insert name (pieces :: List.filter ((/=) pieces) (Maybe.withDefault [] (Dict.get name acc.names))) acc.names

                        Nothing ->
                            acc.names
            in
            go body { names = names, sites = afterRhs.sites }

        Mono.MonoLet (Mono.MonoTailDef _ _ rhs) body _ ->
            go body (go rhs acc)

        Mono.MonoCall _ func args _ _ ->
            goList args (go func { acc | sites = siteOf ctorShapes acc.names func args acc.sites })

        Mono.MonoClosure info body _ ->
            go body (goList (List.map (\( _, e, _ ) -> e) info.captures) acc)

        Mono.MonoTailCall _ args _ ->
            goList (List.map Tuple.second args) acc

        Mono.MonoIf branches final _ ->
            go final (List.foldl (\( c, b ) a -> go b (go c a)) acc branches)

        Mono.MonoDestruct _ inner _ ->
            go inner acc

        Mono.MonoCase _ _ decider jumps _ ->
            goList (List.map Tuple.second jumps) (scanDecider ctorShapes decider acc)

        Mono.MonoList _ items _ ->
            goList items acc

        Mono.MonoRecordCreate fields _ ->
            goList (List.map Tuple.second fields) acc

        Mono.MonoRecordAccess inner _ _ ->
            go inner acc

        Mono.MonoRecordUpdate base updates _ ->
            goList (List.map Tuple.second updates) (go base acc)

        Mono.MonoTupleCreate _ elements _ ->
            goList (Mono.tupleToList elements) acc

        Mono.MonoLiteral _ _ ->
            acc

        Mono.MonoVarLocal _ _ ->
            acc

        Mono.MonoVarGlobal _ _ _ ->
            acc

        Mono.MonoVarKernel _ _ _ _ _ ->
            acc

        Mono.MonoUnit ->
            acc

        Mono.MonoAccessorValue _ _ _ ->
            acc


{-| Applies `scan` to every inline leaf of a `case` decision tree.
-}
scanDecider : Mono.LayoutMap (List Mono.CtorShape) -> Mono.Decider Mono.MonoChoice -> Scan -> Scan
scanDecider ctorShapes decider acc =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            scan ctorShapes e acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            scanDecider ctorShapes failure (scanDecider ctorShapes success acc)

        Mono.FanOut _ edges fallback ->
            scanDecider ctorShapes
                fallback
                (List.foldl (\( _, d ) a -> scanDecider ctorShapes d a) acc (NE.toList edges))


{-| Adds the site a call is, if it calls a global and has an argument that may be in
pieces and is of a type that a parameter can be split at.
-}
siteOf :
    Mono.LayoutMap (List Mono.CtorShape)
    -> Dict Name.Name (List Pieces)
    -> Mono.MonoExpr
    -> List Mono.MonoExpr
    -> List Site
    -> List Site
siteOf ctorShapes names func args sites =
    case func of
        Mono.MonoVarGlobal _ callee _ ->
            let
                candidates : Mono.MonoExpr -> List Pieces
                candidates arg =
                    case arg of
                        Mono.MonoVarLocal name _ ->
                            Maybe.withDefault [] (Dict.get name names)

                        _ ->
                            case piecesOf arg of
                                Just pieces ->
                                    [ pieces ]

                                Nothing ->
                                    []

                splittable : Mono.MonoType -> Bool
                splittable t =
                    case t of
                        Mono.MTuple _ ->
                            True

                        _ ->
                            splittableCtor ctorShapes t /= Nothing

                collect : Int -> List Mono.MonoExpr -> List ( Int, List Pieces )
                collect i rest =
                    case rest of
                        [] ->
                            []

                        arg :: more ->
                            case candidates arg of
                                [] ->
                                    collect (i + 1) more

                                pieces ->
                                    if splittable (Mono.typeOf arg) then
                                        ( i, pieces ) :: collect (i + 1) more

                                    else
                                        collect (i + 1) more
            in
            case collect 0 args of
                [] ->
                    sites

                inPieces ->
                    { callee = callee, args = inPieces } :: sites

        _ ->
            sites


{-| Returns why the fields of the value of `expr` may be at hand, when it is a tuple
literal or a direct call.
-}
piecesOf : Mono.MonoExpr -> Maybe Pieces
piecesOf expr =
    case expr of
        Mono.MonoTupleCreate _ elements _ ->
            Just (Built ( "t", Mono.tupleArity elements ))

        Mono.MonoCall _ (Mono.MonoVarGlobal _ callee _) args _ _ ->
            Just (Returned callee (List.length args))

        _ ->
            Nothing



-- ====== THE DECISION ======


{-| What `promoted` looks up besides the facts: the constructor of each constructor
spec, and the specs that return their result in pieces (`$sret` workers).
-}
type alias Env =
    { ctorBySpec : Kv Int Mono.CtorShape
    , sretPromoted : Kv Int Ctx.SretInfo
    }


{-| Returns the promoted specs by SpecId, each with the plans of the parameters it
splits, from the facts of the nodes, by SpecId.

A spec is promoted when all of these hold:

  - it is a definition (not a tail-recursive function) with at least one
    parameter, and is not in `sretPromoted`;
  - at least one parameter can be split (`Param`), given the specs promoted;
  - in some definition or tail-recursive function, a direct call to it passes, at such a
    position, an argument already in pieces: a matching tuple literal or constructor
    call, a variable `let`-bound to one, one of the caller's own split parameters, or,
    at a tuple position, a call to a result-promoted function of the same
    arity or a variable `let`-bound to such a call.
    Without such a call the worker would only add a hop.

The table is computed by `fixpoint`.

-}
promoted : Kv Int Mono.CtorShape -> Kv Int Ctx.SretInfo -> Array (Maybe Facts) -> Dict Int Ctx.PsplitInfo
promoted ctorBySpec sretPromoted facts =
    let
        listed : List ( Int, Facts )
        listed =
            Array.foldr
                (\maybeFacts ( specId, acc ) ->
                    case maybeFacts of
                        Just f ->
                            if List.isEmpty f.params && List.isEmpty f.sites then
                                ( specId - 1, acc )

                            else
                                ( specId - 1, ( specId, f ) :: acc )

                        Nothing ->
                            ( specId - 1, acc )
                )
                ( Array.length facts - 1, [] )
                facts
                |> Tuple.second

        -- Every pass that changes the table adds a split parameter, so no
        -- more passes than parameters can change it.
        maxPasses : Int
        maxPasses =
            List.foldl (\( _, f ) n -> n + List.length f.params) 1 listed
    in
    fixpoint { ctorBySpec = ctorBySpec, sretPromoted = sretPromoted }
        (List.filter (\( specId, f ) -> not (List.isEmpty f.params) && not (Kv.member specId sretPromoted)) listed)
        (List.filter (\( _, f ) -> not (List.isEmpty f.sites)) listed)
        maxPasses
        0
        Dict.empty


{-| Returns the promotion table, by repeating `onePass` from `prev` until a pass returns
its input unchanged. Each pass judges the whole program against the table of the pass
before it, so the result does not depend on the order specs are visited in.

Judging against a table lets a parameter be passed whole to a member's split position
without disqualifying it, and lets a call made inside a member's body, with one of the
member's own split parameters, justify its callee. A larger previous table only admits
more, so the table grows from pass to pass: every pass that changes it adds a member or
a split parameter, so it ends. Code generation consults the same table, so it needs
every member to qualify against the final one.

`maxPasses` is one more than the number of parameters that could be split at most, and
`iter` counts the passes so far. Going past `maxPasses` could only come from a table that
does not grow monotonically, a compiler bug, and is a crash.

-}
fixpoint :
    Env
    -> List ( Int, Facts )
    -> List ( Int, Facts )
    -> Int
    -> Int
    -> Dict Int Ctx.PsplitInfo
    -> Dict Int Ctx.PsplitInfo
fixpoint env candidates callers maxPasses iter prev =
    let
        next : Dict Int Ctx.PsplitInfo
        next =
            onePass env candidates callers prev
    in
    if next == prev then
        next

    else if iter > maxPasses then
        crash "psplit: the parameter-promotion table did not settle (non-monotone pass; plans/incremental-front-end-03-order-free-output.md B5)"

    else
        fixpoint env candidates callers maxPasses (iter + 1) next


{-| Returns the members chosen by one pass, judged against `prev`, the table from the
pass before. `candidates` have a parameter that could be split, and `callers` have sites.
-}
onePass : Env -> List ( Int, Facts ) -> List ( Int, Facts ) -> Dict Int Ctx.PsplitInfo -> Dict Int Ctx.PsplitInfo
onePass env candidates callers prev =
    let
        planOf : Param -> Maybe Ctx.SlotPlan
        planOf param =
            if Expr.splitNeedsMet param.kind prev (Just param.needs) then
                Just param.plan

            else
                Nothing

        admitted : Dict Int Ctx.PsplitInfo
        admitted =
            List.foldl
                (\( specId, f ) acc ->
                    let
                        plans : List (Maybe Ctx.SlotPlan)
                        plans =
                            List.map (Maybe.andThen planOf) f.params
                    in
                    if List.any ((/=) Nothing) plans then
                        Dict.insert specId { paramPlans = plans } acc

                    else
                        acc
                )
                Dict.empty
                candidates

        justified : Set Int
        justified =
            List.foldl
                (\( specId, f ) acc ->
                    let
                        own : List (Maybe Ctx.SlotPlan)
                        own =
                            Dict.get specId prev |> Maybe.map .paramPlans |> Maybe.withDefault []
                    in
                    List.foldl
                        (\site acc1 ->
                            case Dict.get site.callee admitted of
                                Just info ->
                                    if siteHits env own info site then
                                        Set.insert site.callee acc1

                                    else
                                        acc1

                                Nothing ->
                                    acc1
                        )
                        acc
                        f.sites
                )
                Set.empty
                callers
    in
    Dict.filter (\specId _ -> Set.member specId justified) admitted


{-| Tells whether a site passes, at a position that `info` splits, a value in pieces of
the shape the plan splits. `own` are the plans of the calling node's own parameters.
-}
siteHits : Env -> List (Maybe Ctx.SlotPlan) -> Ctx.PsplitInfo -> Site -> Bool
siteHits env own info site =
    let
        planAt : Int -> List (Maybe Ctx.SlotPlan) -> Maybe Ctx.SlotPlan
        planAt i plans =
            List.head (List.drop i plans) |> Maybe.andThen identity

        shapeOf : Pieces -> Maybe Shape
        shapeOf pieces =
            case pieces of
                Built shape ->
                    Just shape

                Returned callee argCount ->
                    case ctorCallShape env.ctorBySpec callee argCount of
                        Just shape ->
                            Just shape

                        Nothing ->
                            Kv.get callee env.sretPromoted
                                |> Maybe.map (\sret -> ( "t", Mono.tupleArity sret.layout.elements ))

                OwnParam i ->
                    Maybe.map planShape (planAt i own)

        firstShape : List Pieces -> Maybe Shape
        firstShape candidates =
            case candidates of
                [] ->
                    Nothing

                pieces :: rest ->
                    case shapeOf pieces of
                        Just shape ->
                            Just shape

                        Nothing ->
                            firstShape rest
    in
    List.any
        (\( i, candidates ) ->
            case planAt i info.paramPlans of
                Just plan ->
                    firstShape candidates == Just (planShape plan)

                Nothing ->
                    False
        )
        site.args


{-| Returns the shape a call of `callee` with `argCount` arguments builds, when it is a
constructor in `ctorBySpec` given all its fields.
-}
ctorCallShape : Kv Int Mono.CtorShape -> Int -> Int -> Maybe Shape
ctorCallShape ctorBySpec callee argCount =
    case Kv.get callee ctorBySpec of
        Just shape ->
            if argCount == List.length shape.fieldTypes then
                Just ( "c:" ++ shape.name, argCount )

            else
                Nothing

        Nothing ->
            Nothing


{-| Returns the shape of the value a plan splits.
-}
planShape : Ctx.SlotPlan -> Shape
planShape plan =
    case plan.spec of
        Ctx.SplitTuple layout ->
            ( "t", Mono.tupleArity layout.elements )

        Ctx.SplitCtor layout ->
            ( "c:" ++ layout.name, List.length layout.fields )
