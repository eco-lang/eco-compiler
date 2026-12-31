module Compiler.IR.Typed.FreeLocals exposing
    ( freeLocals, children
    , lambdaTable, lambdaHolders, holderGlobalName
    , LambdaSite, lambdaSitesOf
    )

{-| A lambda in the typed optimized tree (`Compiler.IR.Typed.Optimized`) can
carry an id, its _source lambda id_, which says neither what the lambda takes
from its surroundings nor where it is in the program. This module works out
both, in tables keyed by that id.

What a lambda takes from its surroundings is its _free locals_, the local names
it uses that are bound outside it. `freeLocals` gives those of any one
expression, by a walk that keeps track of the names in scope. The binders are
lambda parameters, the names of `let` definitions, the parameters of a `TailDef`
and the names `Destruct` binds. The uses are local variables, the variable a
destructuring starts from, the label of a `TailCall` and the variable a `Case`
inspects. `lambdaTable` holds the free locals of each lambda that has an id.

Where a lambda is, is given by a name made from the definitions around it and its
position among their lambdas. The ids are handed out by one counter for the whole
program, so an edit in one place can change them elsewhere, while the name depends
only on the top-level definition, as the graph holds it, that contains the lambda.
`lambdaHolders` holds these names. `lambdaSitesOf` gives, for each lambda of a node, the
definition that contains it and the locals in scope there.

@docs freeLocals, children
@docs lambdaTable, lambdaHolders, holderGlobalName
@docs LambdaSite, lambdaSitesOf

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Typed.Optimized as TOpt
import Data.Map as Dict
import Data.NonEmptyList as NE
import Dict as CoreDict
import Maybe.Extra as Maybe



-- ============================================================================
-- ====== LAMBDA TABLE ======
-- ============================================================================


{-| Returns, for every `Function` and `TrackedFunction` with a source-lambda id
in the bodies of `nodes`, the id (as `Id.toComparable`) mapped to the lambda's
free locals, as `freeLocals` gives them, in ascending order. Lambdas nested in
other lambdas get entries too. Nodes without a body, such as constructors and
ports, add nothing.
-}
lambdaTable : Dict.Dict comparable TOpt.Global (TOpt.Node TypeIds.MVarId) -> CoreDict.Dict Int (List Name)
lambdaTable nodes =
    Dict.foldl (\_ node acc -> tableNode node acc) CoreDict.empty nodes


{-| Returns `acc` with the lambdas in the body or bodies of `node` added.
-}
tableNode : TOpt.Node TypeIds.MVarId -> CoreDict.Dict Int (List Name) -> CoreDict.Dict Int (List Name)
tableNode node acc =
    case node of
        TOpt.Define body _ _ ->
            tableExpr body acc

        TOpt.TrackedDefine _ body _ _ ->
            tableExpr body acc

        TOpt.Cycle _ valueDefs funcDefs _ ->
            List.foldl (\d a -> List.foldl tableExpr a (defChildren d))
                (List.foldl (\( _, e ) a -> tableExpr e a) acc valueDefs)
                funcDefs

        _ ->
            acc


{-| Returns `acc` with the lambdas in `expr` that have an id, `expr` included,
added.
-}
tableExpr : TOpt.Expr TypeIds.MVarId -> CoreDict.Dict Int (List Name) -> CoreDict.Dict Int (List Name)
tableExpr expr acc =
    let
        acc1 =
            case expr of
                TOpt.Function (Just lam) _ _ _ ->
                    CoreDict.insert (Id.toComparable lam) (CoreDict.keys (freeLocals expr)) acc

                TOpt.TrackedFunction (Just lam) _ _ _ ->
                    CoreDict.insert (Id.toComparable lam) (CoreDict.keys (freeLocals expr)) acc

                _ ->
                    acc
    in
    List.foldl tableExpr acc1 (children expr)


{-| Returns, for every `Function` and `TrackedFunction` with a source-lambda id
in the bodies of `nodes`, the id (as `Id.toComparable`) mapped to a name that
says where the lambda is: `<author>/<project>/<Module>.<holder>#<path>:<k>`.

The holder is the global whose node contains the lambda; in a `Cycle`, it is the
cycle's own definition (value or function) that contains it, named by the
definition's name in the module of the cycle's key.

The path is the names of the local functions, defined by a `let`, whose definition
encloses the lambda, outermost first, joined by `/`. It is empty for a
lambda that no such definition encloses, the holder's own lambda included. The
name of any other `let` is no step, so putting a call in a `let` leaves the names
of the lambdas in it alone. A name that starts with `_` adds no step to the path.
No name in Elm source does; `_v3`, which the compiler makes, is one that does.

A lambda that is an argument of a call has a _place_: the name of the function
that is called, `@`, the index of the argument and `~`. Its name has the place
before `k`, as in `#go:List.map@0~0`. The value of a field of a record has the
place `.<field>~`. Any other lambda has none.
What is inside a lambda with a place has that place and `k` as a step of its path.

`k` is the lambda's position, from 0, among the holder's lambdas with an id, the
same path and the same place, a lambda coming before those inside it and the
parts of an expression in the order of `children`. So if a holder has one
definition `let go x = ...`, inside no other local function and a `Def`, its
function is `#go:0`, and a lambda in its body that no inner function encloses
and that has no place is `#go:1` or higher. A `TailDef` is not a lambda and
takes no position.

A lambda's name is thus unaffected by an edit of its own body, by a lambda added
after it, or by one added on another path or at another place. A lambda added
before it on the same path and at the same place changes it, and so does renaming
the holder or a function on the path.

Within a holder no two lambdas get the same name: two definitions of one name in
different branches share a path, but their lambdas share its count too. If an id
occurs twice, the name of its first occurrence is kept.

-}
lambdaHolders : Dict.Dict comparable TOpt.Global (TOpt.Node TypeIds.MVarId) -> CoreDict.Dict Int String
lambdaHolders nodes =
    Dict.foldl
        (\(TOpt.Global home name) node acc ->
            case node of
                TOpt.Define body _ _ ->
                    holdersOf (holderPrefix home name) [ body ] acc

                TOpt.TrackedDefine _ body _ _ ->
                    holdersOf (holderPrefix home name) [ body ] acc

                TOpt.Cycle _ valueDefs funcDefs _ ->
                    List.foldl
                        (\def a ->
                            case def of
                                TOpt.Def _ n _ _ ->
                                    holdersOf (holderPrefix home n) (defChildren def) a

                                TOpt.TailDef _ n _ _ _ _ ->
                                    holdersOf (holderPrefix home n) (defChildren def) a
                        )
                        (List.foldl (\( n, e ) a -> holdersOf (holderPrefix home n) [ e ] a) acc valueDefs)
                        funcDefs

                _ ->
                    acc
        )
        CoreDict.empty
        nodes


{-| Returns `<author>/<project>/<Module>.<name>#`, the part of a lambda's holder
name before its path.
-}
holderPrefix : ModuleName.Canonical -> Name -> String
holderPrefix (ModuleName.Canonical ( author, project ) moduleName) name =
    author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name ++ "#"


{-| Returns the name of the global that a lambda's holder name starts with
(`BodyHash.globalName`): what is before its last `#`.
-}
holderGlobalName : String -> String
holderGlobalName holder =
    case List.reverse (String.indexes "#" holder) of
        i :: _ ->
            String.left i holder

        [] ->
            holder


{-| Returns `acc` with the lambdas of `exprs`, walked in order, named after
`prefix` with their paths and positions.
-}
holdersOf : String -> List (TOpt.Expr TypeIds.MVarId) -> CoreDict.Dict Int String -> CoreDict.Dict Int String
holdersOf prefix exprs acc =
    Tuple.second (List.foldl (holderExpr prefix "" "") ( CoreDict.empty, acc ) exprs)


{-| Returns the place of argument `i` of a call of `func`, as `lambdaHolders`
describes it. A function that is not a name, such as the result of another
call, is written as `?`.
-}
placeOf : TOpt.Expr TypeIds.MVarId -> Int -> String
placeOf func i =
    let
        ofGlobal : TOpt.Global -> String
        ofGlobal (TOpt.Global (ModuleName.Canonical _ moduleName) name) =
            moduleName ++ "." ++ name

        callee : String
        callee =
            case func of
                TOpt.VarGlobal _ global _ ->
                    ofGlobal global

                TOpt.VarBox _ global _ ->
                    ofGlobal global

                TOpt.VarCycle _ home name _ ->
                    ofGlobal (TOpt.Global home name)

                TOpt.VarKernel _ _ home name _ ->
                    home ++ "." ++ name

                TOpt.VarLocal name _ ->
                    name

                TOpt.TrackedVarLocal _ name _ ->
                    name

                _ ->
                    "?"
    in
    callee ++ "@" ++ String.fromInt i ++ "~"


{-| Returns the count of lambdas with an id met so far per path and place, and
`acc` with those in `expr`, `expr` included, named in pre-order. `path` and
`place` are those of `expr`'s position; `place` is empty where `expr` is neither an
argument nor the value of a field.
-}
holderExpr : String -> String -> String -> TOpt.Expr TypeIds.MVarId -> ( CoreDict.Dict String Int, CoreDict.Dict Int String ) -> ( CoreDict.Dict String Int, CoreDict.Dict Int String )
holderExpr prefix path place expr ( counts, acc ) =
    let
        slot =
            path ++ ":" ++ place

        k =
            Maybe.withDefault 0 (CoreDict.get slot counts)

        named lam =
            let
                raw =
                    Id.toComparable lam
            in
            ( CoreDict.insert slot (k + 1) counts
            , if CoreDict.member raw acc then
                acc

              else
                CoreDict.insert raw (prefix ++ slot ++ String.fromInt k) acc
            )

        -- The path of what is inside `expr` when it is a lambda.
        within =
            if String.isEmpty place then
                path

            else
                path ++ "/" ++ place ++ String.fromInt k

        next =
            case expr of
                TOpt.Function (Just lam) _ _ _ ->
                    named lam

                TOpt.TrackedFunction (Just lam) _ _ _ ->
                    named lam

                _ ->
                    ( counts, acc )
    in
    case expr of
        TOpt.Let _ def body _ ->
            let
                inner n =
                    if String.startsWith "_" n then
                        path

                    else if String.isEmpty path then
                        n

                    else
                        path ++ "/" ++ n

                afterDef =
                    case def of
                        TOpt.Def _ n bound _ ->
                            if isFunction bound then
                                holderExpr prefix (inner n) "" bound next

                            else
                                holderExpr prefix path "" bound next

                        TOpt.TailDef _ n _ loopBody _ _ ->
                            holderExpr prefix (inner n) "" loopBody next
            in
            holderExpr prefix path "" body afterDef

        TOpt.Function (Just _) _ body _ ->
            holderExpr prefix within "" body next

        TOpt.TrackedFunction (Just _) _ body _ ->
            holderExpr prefix within "" body next

        TOpt.Call _ func args _ ->
            List.foldl
                (\( i, arg ) st -> holderExpr prefix path (placeOf func i) arg st)
                (holderExpr prefix path "" func next)
                (List.indexedMap Tuple.pair args)

        TOpt.Record fields _ ->
            CoreDict.foldl (\field value st -> holderExpr prefix path (fieldPlace field) value st) next fields

        TOpt.TrackedRecord _ fields _ ->
            Dict.foldl (\field value st -> holderExpr prefix path (fieldPlace (A.toValue field)) value st) next fields

        _ ->
            List.foldl (holderExpr prefix path "") next (children expr)


{-| Returns the place of the value of a record's field, as `lambdaHolders`
describes it.
-}
fieldPlace : Name -> String
fieldPlace field =
    "." ++ field ++ "~"


{-| Tells whether an expression is a lambda, as the bound expression of a local
function is.
-}
isFunction : TOpt.Expr TypeIds.MVarId -> Bool
isFunction expr =
    case expr of
        TOpt.Function _ _ _ _ ->
            True

        TOpt.TrackedFunction _ _ _ _ ->
            True

        _ ->
            False



-- ============================================================================
-- ====== LAMBDA SITES ======
-- ============================================================================


{-| Where a lambda is. `holder` is the definition that contains it, the one that
`lambdaHolders` names it after. `depths` has every local in scope at the lambda, each
with its _depth_: how many binders in the holder enclose its own.

Of two locals in scope the one with the smaller depth was bound first. So the
depths order the locals of a lambda by where they are bound, which neither a new
name for one of them nor an edit of the lambda's body changes.

`copied` tells whether the lambda is in what a `let` binds. Monomorphization can
translate that several times for one use of the holder, at different types.

-}
type alias LambdaSite =
    { holder : TOpt.Global
    , depths : CoreDict.Dict Name Int
    , copied : Bool
    }


{-| The locals in scope at a place in a definition: the depth of each, and the
depth of the next one to be bound. `copied` is that of the lambdas there.
-}
type alias Scope =
    { depths : CoreDict.Dict Name Int
    , next : Int
    , copied : Bool
    }


{-| The scope at the start of a definition.
-}
noLocals : Scope
noLocals =
    { depths = CoreDict.empty, next = 0, copied = False }


{-| Returns the site of every source lambda in a node, by its id. `home` is the module that
the node belongs to and `name` the definition it is, which a `Cycle` does not use: each of its
definitions holds its own lambdas.

A lambda that is in the node more than once has the site that is met first.

-}
lambdaSitesOf : TOpt.Global -> TOpt.Node TypeIds.MVarId -> CoreDict.Dict Int LambdaSite
lambdaSitesOf (TOpt.Global home name) node =
    let
        sitesOf : Name -> TOpt.Expr TypeIds.MVarId -> CoreDict.Dict Int LambdaSite -> CoreDict.Dict Int LambdaSite
        sitesOf n body acc =
            siteExpr (TOpt.Global home n) noLocals body acc
    in
    case node of
        TOpt.Define body _ _ ->
            sitesOf name body CoreDict.empty

        TOpt.TrackedDefine _ body _ _ ->
            sitesOf name body CoreDict.empty

        TOpt.Cycle _ valueDefs funcDefs _ ->
            List.foldl
                (\def a ->
                    case def of
                        TOpt.Def _ n bound _ ->
                            sitesOf n bound a

                        TOpt.TailDef _ n args loopBody _ _ ->
                            siteExpr (TOpt.Global home n) (bindAll (List.map (Tuple.first >> A.toValue) args) noLocals) loopBody a
                )
                (List.foldl (\( n, e ) a -> sitesOf n e a) CoreDict.empty valueDefs)
                funcDefs

        _ ->
            CoreDict.empty


{-| Returns `scope` with `names` bound in it, in order.
-}
bindAll : List Name -> Scope -> Scope
bindAll names scope =
    List.foldl (\name acc -> { acc | depths = CoreDict.insert name acc.next acc.depths, next = acc.next + 1 }) scope names


{-| Returns `acc` with the sites of the lambdas in `expr`, `expr` included. `holder`
is the definition that `expr` is part of, and `scope` has the locals in scope at it.

The binders are those of `freeGo`. A `Def`'s name counts as in scope in its own
definition too, where a function that calls itself uses it. So do the names of the
functions that belong with it and are bound further in (`TOpt.Grouping`).

-}
siteExpr : TOpt.Global -> Scope -> TOpt.Expr TypeIds.MVarId -> CoreDict.Dict Int LambdaSite -> CoreDict.Dict Int LambdaSite
siteExpr holder scope expr acc =
    let
        under : List Name -> TOpt.Expr TypeIds.MVarId -> CoreDict.Dict Int LambdaSite -> CoreDict.Dict Int LambdaSite
        under names body a =
            siteExpr holder (bindAll names scope) body a

        -- Looks at what a `let` binds, with the names `names` in scope there.
        bound : List Name -> TOpt.Expr TypeIds.MVarId -> CoreDict.Dict Int LambdaSite
        bound names value =
            let
                inside : Scope
                inside =
                    bindAll names scope
            in
            siteExpr holder { inside | copied = True } value acc

        withSite : Maybe TypeIds.SrcLambdaId -> CoreDict.Dict Int LambdaSite
        withSite maybeLam =
            case maybeLam of
                Just lam ->
                    if CoreDict.member (Id.toComparable lam) acc then
                        acc

                    else
                        CoreDict.insert (Id.toComparable lam) { holder = holder, depths = scope.depths, copied = scope.copied } acc

                Nothing ->
                    acc
    in
    case expr of
        TOpt.Function maybeLam params body _ ->
            under (List.map Tuple.first params) body (withSite maybeLam)

        TOpt.TrackedFunction maybeLam params body _ ->
            under (List.map (Tuple.first >> A.toValue) params) body (withSite maybeLam)

        TOpt.Let grouping def body _ ->
            case def of
                TOpt.Def _ n value _ ->
                    under [ n ] body (bound (n :: restOfGroup grouping body) value)

                TOpt.TailDef _ n args loopBody _ _ ->
                    under [ n ] body (bound (n :: List.map (Tuple.first >> A.toValue) args) loopBody)

        TOpt.Destruct (TOpt.Destructor n _ _) body _ ->
            under [ n ] body acc

        _ ->
            List.foldl (siteExpr holder scope) acc (children expr)


{-| Returns the names of the functions that belong with that of a `Let` and are bound
further in: `body` is the body of that `Let` and `grouping` its mark.
-}
restOfGroup : TOpt.Grouping -> TOpt.Expr TypeIds.MVarId -> List Name
restOfGroup grouping body =
    case ( grouping, body ) of
        ( TOpt.WithNext, TOpt.Let next (TOpt.Def _ n _ _) inner _ ) ->
            n :: restOfGroup next inner

        _ ->
            []



-- ============================================================================
-- ====== FREE LOCALS ======
-- ============================================================================


{-| Returns the local names that `expr` uses outside the scope of any binding of
them in `expr`. References to globals, kernels, cycle values and constructors are
not local and never appear.

A `let` definition that is a `Def` does not bind its own name in what it
defines, so the function of a `Def` that refers to itself has its own name among
its free locals.

-}
freeLocals : TOpt.Expr TypeIds.MVarId -> CoreDict.Dict String ()
freeLocals expr =
    freeGo CoreDict.empty expr CoreDict.empty


{-| Returns `acc` with the free locals of `expr` added, leaving out those in
`bound`.

A `Def`'s name is bound in the `let` body only, not in its own definition. A
`TailDef`'s label is bound in its loop body and in the `let` body, its arguments
only in the loop body. A `Case`'s root is a use; its label is neither a use nor
a binder.

-}
freeGo : CoreDict.Dict String () -> TOpt.Expr TypeIds.MVarId -> CoreDict.Dict String () -> CoreDict.Dict String ()
freeGo bound expr acc =
    case expr of
        TOpt.VarLocal n _ ->
            use bound n acc

        TOpt.TrackedVarLocal _ n _ ->
            use bound n acc

        TOpt.Function _ params body _ ->
            freeGo (List.foldl (\( n, _ ) b -> CoreDict.insert n () b) bound params) body acc

        TOpt.TrackedFunction _ params body _ ->
            freeGo (List.foldl (\( n, _ ) b -> CoreDict.insert (A.toValue n) () b) bound params) body acc

        TOpt.Let _ def body _ ->
            case def of
                TOpt.Def _ n bound1 _ ->
                    freeGo (CoreDict.insert n () bound) body (freeGo bound bound1 acc)

                TOpt.TailDef _ n args tailBody _ _ ->
                    let
                        inner =
                            List.foldl (\( a, _ ) b -> CoreDict.insert (A.toValue a) () b)
                                (CoreDict.insert n () bound)
                                args
                    in
                    freeGo (CoreDict.insert n () bound) body (freeGo inner tailBody acc)

        TOpt.Destruct (TOpt.Destructor n path _) body _ ->
            freeGo (CoreDict.insert n () bound) body (use bound (pathRoot path) acc)

        TOpt.Case _ root decider jumps _ ->
            List.foldl (\( _, e ) a -> freeGo bound e a)
                (freeDecider bound decider (use bound root acc))
                jumps

        TOpt.TailCall label args _ ->
            List.foldl (\( _, e ) a -> freeGo bound e a) (use bound label acc) args

        _ ->
            List.foldl (\e a -> freeGo bound e a) acc (children expr)


{-| Returns `acc` with the free locals of every `Inline` choice in `decider` added.
`Jump` choices add nothing here; their bodies are the `Case`'s jumps.
-}
freeDecider : CoreDict.Dict String () -> TOpt.Decider (TOpt.Choice TypeIds.MVarId) -> CoreDict.Dict String () -> CoreDict.Dict String ()
freeDecider bound decider acc =
    case decider of
        TOpt.Leaf (TOpt.Inline e) ->
            freeGo bound e acc

        TOpt.Leaf (TOpt.Jump _) ->
            acc

        TOpt.Chain _ ok ko ->
            freeDecider bound ko (freeDecider bound ok acc)

        TOpt.FanOut _ branches fallback ->
            freeDecider bound fallback (List.foldl (\( _, d ) a -> freeDecider bound d a) acc (NE.toList branches))


{-| Returns `acc` with `n` added, unless `n` is in `bound`.
-}
use : CoreDict.Dict String () -> Name -> CoreDict.Dict String () -> CoreDict.Dict String ()
use bound n acc =
    if CoreDict.member n bound then
        acc

    else
        CoreDict.insert n () acc


{-| Returns the local name a destructuring path starts from.
-}
pathRoot : TOpt.Path -> Name
pathRoot path =
    case path of
        TOpt.Root n ->
            n

        TOpt.Index _ _ inner ->
            pathRoot inner

        TOpt.Field _ inner ->
            pathRoot inner

        TOpt.Unbox inner ->
            pathRoot inner



-- ============================================================================
-- ====== CHILDREN ======
-- ============================================================================


{-| Returns the immediate sub-expressions of `expr`, including a `Case`'s
`Inline` choices and jump bodies and a `let` definition's body.
-}
children : TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId)
children expr =
    case expr of
        TOpt.List _ items _ ->
            items

        TOpt.Function _ _ body _ ->
            [ body ]

        TOpt.TrackedFunction _ _ body _ ->
            [ body ]

        TOpt.Call _ f args _ ->
            f :: args

        TOpt.TailCall _ args _ ->
            List.map Tuple.second args

        TOpt.If branches final _ ->
            List.concatMap (\( c, t ) -> [ c, t ]) branches ++ [ final ]

        TOpt.Let _ def body _ ->
            defChildren def ++ [ body ]

        TOpt.Destruct _ body _ ->
            [ body ]

        TOpt.Case _ _ decider jumps _ ->
            deciderChildren decider ++ List.map Tuple.second jumps

        TOpt.Access inner _ _ _ ->
            [ inner ]

        TOpt.Update _ record fields _ ->
            record :: Dict.values fields

        TOpt.Record fields _ ->
            CoreDict.values fields

        TOpt.TrackedRecord _ fields _ ->
            Dict.values fields

        TOpt.Tuple _ a b rest _ ->
            a :: b :: Maybe.toList rest

        _ ->
            []


{-| Returns the expression a `let` definition binds, or a `TailDef`'s loop body.
-}
defChildren : TOpt.Def TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId)
defChildren def =
    case def of
        TOpt.Def _ _ bound _ ->
            [ bound ]

        TOpt.TailDef _ _ _ body _ _ ->
            [ body ]


{-| Returns the expressions of every `Inline` choice in `decider`.
-}
deciderChildren : TOpt.Decider (TOpt.Choice TypeIds.MVarId) -> List (TOpt.Expr TypeIds.MVarId)
deciderChildren decider =
    case decider of
        TOpt.Leaf (TOpt.Inline e) ->
            [ e ]

        TOpt.Leaf (TOpt.Jump _) ->
            []

        TOpt.Chain _ ok ko ->
            deciderChildren ok ++ deciderChildren ko

        TOpt.FanOut _ branches fallback ->
            List.concatMap (\( _, d ) -> deciderChildren d) (NE.toList branches)
                ++ deciderChildren fallback
