module Compiler.IR.Typed.FreeLocals exposing
    ( freeLocals, children
    , lambdaTable, lambdaHolders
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
`lambdaHolders` holds these names.

@docs freeLocals, children
@docs lambdaTable, lambdaHolders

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

The path is the names of the `let` definitions whose bound expression or loop
body encloses the lambda, outermost first, joined by `/`. It is empty for a
lambda that no such definition encloses, the holder's own lambda included. A
name that starts with `_` adds no step to the path. No name in Elm source does;
`_v3`, which the compiler makes, is one that does.

`k` is the lambda's position, from 0, among the holder's lambdas with an id and
the same path, a lambda coming before those inside it and the parts of an
expression in the order of `children`. So if a holder has one definition
`let go x = ...`, inside no other `let` definition and a `Def`, its function is
`#go:0`, and a lambda in its body that no inner definition encloses is `#go:1`
or higher. A `TailDef` is not a lambda and takes no position.

A lambda's name is thus unaffected by an edit of its own body, by a lambda added
after it, or by one added on another path. A lambda added before it on the same
path changes it, and so does renaming the holder or a definition on the path.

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


{-| Returns `acc` with the lambdas of `exprs`, walked in order, named after
`prefix` with their paths and positions.
-}
holdersOf : String -> List (TOpt.Expr TypeIds.MVarId) -> CoreDict.Dict Int String -> CoreDict.Dict Int String
holdersOf prefix exprs acc =
    Tuple.second (List.foldl (holderExpr prefix "") ( CoreDict.empty, acc ) exprs)


{-| Returns the count of lambdas with an id met so far per path, and `acc` with
those in `expr`, `expr` included, named in pre-order, `path` being the path of
`expr`'s position.
-}
holderExpr : String -> String -> TOpt.Expr TypeIds.MVarId -> ( CoreDict.Dict String Int, CoreDict.Dict Int String ) -> ( CoreDict.Dict String Int, CoreDict.Dict Int String )
holderExpr prefix path expr ( counts, acc ) =
    let
        named lam =
            let
                raw =
                    Id.toComparable lam

                k =
                    Maybe.withDefault 0 (CoreDict.get path counts)
            in
            ( CoreDict.insert path (k + 1) counts
            , if CoreDict.member raw acc then
                acc

              else
                CoreDict.insert raw (prefix ++ path ++ ":" ++ String.fromInt k) acc
            )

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
        TOpt.Let def body _ ->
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
                            holderExpr prefix (inner n) bound next

                        TOpt.TailDef _ n _ loopBody _ _ ->
                            holderExpr prefix (inner n) loopBody next
            in
            holderExpr prefix path body afterDef

        _ ->
            List.foldl (holderExpr prefix path) next (children expr)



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

        TOpt.Let def body _ ->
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

        TOpt.Let def body _ ->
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
