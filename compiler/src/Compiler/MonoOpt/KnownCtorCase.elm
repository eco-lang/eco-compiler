module Compiler.MonoOpt.KnownCtorCase exposing
    ( KnownCtor, knownCtorOf, rewriteNode
    , Stats, emptyStats, renderStats
    )

{-| Inlining often leaves a `case` on a value that was built just above it, in the same function.
This pass picks the branch of such a `case` at compile time, and lets the branch read the
constructor's arguments directly instead of the value's fields where it can. That saves the test,
and also building the value when nothing uses it any more.

A _known_ local is one that a `let` binds to a constructor given all its arguments, `C a b`, or to a
constructor that takes none, where the constructor has a `MonoCtor` or `MonoEnum` node in the graph.
A local that a `let` binds to a known local is known too. A `case` on a local that is used at another
type than it is bound at has such a second name for its value.
A _site_ is a `case` on a known local, in the scope of its `let` and not inside a closure that the
scope contains. A site is folded, which means replaced by the branch it takes, when these hold:

  - Each argument of the constructor is a local variable, a global, a literal or unit, which can be
    used in place of a field read.
  - The constructor alone decides the branch. A `case` whose branch also depends on a test of a
    field, such as `Just (Just _)`, is left alone.
  - Nothing between the `let` and the `case` rebinds the local or a variable among the arguments.
    After such a binding, a `case` is not counted as a site of this `let` either.

Inlining a function that builds a value can leave the constructor at the end of a chain of `let`s,
as in `x = (let a = e in C a)`. `floatOut` moves such a chain out in front of `x` where it can, so
that `x` is bound to `C a` itself.

The pass can also be run only to count the sites and how many meet each of the first two
conditions.

All that this module can ask about another specialization is which constructor it is, through the table
of `Env` (`Compiler.IR.Mono.Reads`). What it asked for and was not loaded comes back with the node.
`Compiler.MonoOpt.KnownCtorRun` makes the table and runs the pass over the whole program.

@docs KnownCtor, knownCtorOf, rewriteNode
@docs Stats, emptyStats, renderStats

-}

import Compiler.IR.DecisionTree.Test as Test
import Compiler.IR.Mono as Mono exposing (MonoExpr(..))
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Set
import System.Crash


{-| Counts of the sites met and of what was done with them.

`trivialArgs` counts the sites whose constructor arguments are all local variables, globals, literals
or unit, and `rootOnly` those whose branch the constructor alone decides. A site can be in both, and
is folded only if it is. `bindingsDropped` counts the `let`s of known locals that were removed
because nothing used them any more.

-}
type alias Stats =
    { sites : Int
    , trivialArgs : Int
    , rootOnly : Int
    , folded : Int
    , bindingsDropped : Int
    }


{-| The counts before any site has been met.
-}
emptyStats : Stats
emptyStats =
    { sites = 0, trivialArgs = 0, rootOnly = 0, folded = 0, bindingsDropped = 0 }


{-| Renders the counts as one line.
-}
renderStats : Stats -> String
renderStats s =
    "known-ctor-case: sites="
        ++ String.fromInt s.sites
        ++ " trivialArgs="
        ++ String.fromInt s.trivialArgs
        ++ " rootOnly="
        ++ String.fromInt s.rootOnly
        ++ " folded="
        ++ String.fromInt s.folded
        ++ " bindingsDropped="
        ++ String.fromInt s.bindingsDropped


{-| A constructor that has a node in the graph. `arity` is its number of fields.
-}
type alias KnownCtor =
    { name : String, arity : Int }


{-| The value of a known local: the name of the constructor that built it, and the constructor's
arguments.
-}
type alias Known =
    { ctor : String, args : List MonoExpr }


{-| Returns the constructor a node is, if it is one. This is all that the folding in
another node reads of it.
-}
knownCtorOf : Mono.MonoNode -> Maybe KnownCtor
knownCtorOf node =
    case node of
        Mono.MonoCtor _ shape _ ->
            Just { name = shape.name, arity = List.length shape.fieldTypes }

        Mono.MonoEnum _ name _ _ ->
            Just { name = name, arity = 0 }

        _ ->
            Nothing


{-| What stays the same during the pass: the constructors by the SpecId of their node, and whether
to fold.
-}
type alias Env =
    { ctors : Reads.SpecTable KnownCtor, fold : Bool }


{-| What the walk carries along: the counts, and what it asked for and was not loaded.
-}
type alias State =
    { stats : Stats, notes : Reads.Notes }


{-| Returns `st` with a miss written down.
-}
noteMiss : Reads.Miss -> State -> State
noteMiss miss st =
    { st | notes = Reads.note miss st.notes }


{-| Runs `walk` on the body of a `MonoDefine` or `MonoTailFunc` that can hold a site, and returns
any other node unchanged, with what was asked for and not loaded. The counts are added to `stats`.
-}
rewriteNode : Env -> Mono.MonoNode -> Stats -> Reads.Noted ( Mono.MonoNode, Stats )
rewriteNode env node stats =
    case node of
        Mono.MonoDefine expr t ->
            rewriteBody env node expr (\e -> Mono.MonoDefine e t) stats

        Mono.MonoTailFunc params expr t ->
            rewriteBody env node expr (\e -> Mono.MonoTailFunc params e t) stats

        _ ->
            Reads.noted Reads.noNotes ( node, stats )


{-| Does what `rewriteNode` says for `node` with the body `expr`. `rebuild` gives the node with another
body.
-}
rewriteBody : Env -> Mono.MonoNode -> MonoExpr -> (MonoExpr -> Mono.MonoNode) -> Stats -> Reads.Noted ( Mono.MonoNode, Stats )
rewriteBody env node expr rebuild stats =
    let
        { found, notes } =
            candidates env expr
    in
    if found then
        let
            ( expr1, st1 ) =
                walk env Dict.empty expr { stats = stats, notes = notes }
        in
        Reads.noted st1.notes ( rebuild expr1, st1.stats )

    else
        Reads.noted notes ( node, stats )


{-| Tells whether `expr` has a `let` that binds a local to a known constructor's value, directly or
at the end of a chain of `let`s. Without one it holds no site. This only reads `expr`, so it is a
cheap test to make before `walk`, which rebuilds what it visits. `notes` has what was asked for and
not loaded.
-}
candidates : Env -> MonoExpr -> { found : Bool, notes : Reads.Notes }
candidates env expr =
    Traverse.foldExpr
        (\sub acc ->
            if acc.found then
                acc

            else
                case sub of
                    MonoLet (Mono.MonoDef _ bound) _ _ ->
                        case knownOf env (chainEnd bound) of
                            Reads.Known _ ->
                                { acc | found = True }

                            Reads.Absent ->
                                acc

                            Reads.NotLoaded miss ->
                                { acc | notes = Reads.note miss acc.notes }

                    _ ->
                        acc
        )
        { found = False, notes = Reads.noNotes }
        expr


{-| Tells whether `e` is a local variable, a global, a literal or unit, which can be repeated in
place of a field read.
-}
isTrivial : MonoExpr -> Bool
isTrivial e =
    case e of
        MonoVarLocal _ _ ->
            True

        MonoVarGlobal _ _ _ ->
            True

        MonoLiteral _ _ ->
            True

        MonoUnit ->
            True

        _ ->
            False


{-| Returns the constructor and arguments of the value `e` builds, when `e` is a call that gives a
constructor in `env.ctors` all its arguments, or is a constructor there that takes none. Any other `e`
gives `Absent`.
-}
knownOf : Env -> MonoExpr -> Reads.Read Known
knownOf env e =
    case e of
        MonoCall _ (MonoVarGlobal _ specId _) args _ _ ->
            case Reads.ofSpec specId env.ctors of
                Reads.Known c ->
                    if c.arity == List.length args && c.arity > 0 then
                        Reads.Known { ctor = c.name, args = args }

                    else
                        Reads.Absent

                Reads.Absent ->
                    Reads.Absent

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        MonoVarGlobal _ specId _ ->
            case Reads.ofSpec specId env.ctors of
                Reads.Known c ->
                    if c.arity == 0 then
                        Reads.Known { ctor = c.name, args = [] }

                    else
                        Reads.Absent

                Reads.Absent ->
                    Reads.Absent

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        _ ->
            Reads.Absent


{-| Returns what is known of the value of the local `name`, bound to `e`, where `knowns` are the known
locals in scope: as `knownOf`, and for a reference to one of `knowns` what is known of that one. It is
`Absent` when `name` is also among the arguments, since they mean another local where `name` is in scope.
-}
knownBinding : Env -> Dict String Known -> String -> MonoExpr -> Reads.Read Known
knownBinding env knowns name e =
    let
        value : Reads.Read Known
        value =
            case e of
                MonoVarLocal n _ ->
                    case Dict.get n knowns of
                        Just k ->
                            Reads.Known k

                        Nothing ->
                            Reads.Absent

                _ ->
                    knownOf env e
    in
    case value of
        Reads.Known k ->
            if List.member name (argNames k) then
                Reads.Absent

            else
                value

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss


{-| Returns the names of the local variables among the arguments of `known`.
-}
argNames : Known -> List String
argNames known =
    List.filterMap
        (\a ->
            case a of
                MonoVarLocal n _ ->
                    Just n

                _ ->
                    Nothing
        )
        known.args


{-| Returns `knowns` without the entries that a new binding of `names` makes wrong: the entries for
those names, and those with one of them among their arguments.
-}
shadow : List String -> Dict String Known -> Dict String Known
shadow names knowns =
    if List.isEmpty names || Dict.isEmpty knowns then
        knowns

    else
        let
            ns =
                Set.fromList names
        in
        Dict.filter (\x k -> not (Set.member x ns) && not (List.any (\a -> Set.member a ns) (argNames k))) knowns


{-| Returns `let name = (let inner = e in rest) in body`, given as its parts, in the form
`let inner = e in let name = rest in body`. The three expressions are evaluated in the same order in
both.

It returns `Absent` when `bound` is not such a `let`, when `rest` does not end in a known
constructor's value, or when moving `inner` out could change what a name means: `inner` is `name`,
or `body` uses `inner`. The definitions of a chain can also refer to later ones, as functions that call each other do. If `inner` leads
to one that cannot be moved out, it stays too, since the later one would be out of its scope.

-}
floatOut : Env -> String -> MonoExpr -> MonoExpr -> Mono.MonoType -> Reads.Read MonoExpr
floatOut env name bound body t =
    case bound of
        MonoLet (Mono.MonoDef inner innerBound) rest _ ->
            if inner == name then
                Reads.Absent

            else
                case knownOf env (chainEnd rest) of
                    Reads.Known _ ->
                        if usesName inner body || leadsToOneThatStays name body innerBound rest then
                            Reads.Absent

                        else
                            Reads.Known (MonoLet (Mono.MonoDef inner innerBound) (MonoLet (Mono.MonoDef name rest) body t) t)

                    Reads.Absent ->
                        Reads.Absent

                    Reads.NotLoaded miss ->
                        Reads.NotLoaded miss

        _ ->
            Reads.Absent


{-| Returns whether `bound`, a definition in front of the chain of `let`s at the head of `rest`, uses a definition of the chain
that `floatOut` leaves where it is, itself or through other definitions of the chain. It leaves one that is called `name` or that `body` uses.
Such a definition is the first of its name in the chain.
-}
leadsToOneThatStays : String -> MonoExpr -> MonoExpr -> MonoExpr -> Bool
leadsToOneThatStays name body bound rest =
    let
        definitions : MonoExpr -> Dict String MonoExpr -> Dict String MonoExpr
        definitions e acc =
            case e of
                MonoLet (Mono.MonoDef n b) more _ ->
                    if Dict.member n acc then
                        acc

                    else
                        definitions more (Dict.insert n b acc)

                _ ->
                    acc

        follow : List MonoExpr -> Dict String MonoExpr -> Bool
        follow exprs left =
            case exprs of
                [] ->
                    False

                e :: more ->
                    let
                        ( used, unused ) =
                            Dict.partition (\n _ -> usesName n e) left
                    in
                    List.any (\n -> n == name || usesName n body) (Dict.keys used) || follow (Dict.values used ++ more) unused
    in
    follow [ bound ] (definitions rest Dict.empty)


{-| Returns the expression under the chain of `let`s at the head of `e`, or `e` itself when there is
none. A `let` that binds a tail-recursive function ends the chain.
-}
chainEnd : MonoExpr -> MonoExpr
chainEnd e =
    case e of
        MonoLet (Mono.MonoDef _ _) rest _ ->
            chainEnd rest

        _ ->
            e


{-| Counts the sites in `expr`, and with `env.fold` folds those it can. `knowns` holds, by name, the
known locals bound outside `expr` on which a `case` in `expr` can be a site.

When folding, the `let` of a known local is dropped if a site in its body was folded and nothing in
the resulting body uses the local.

-}
walk : Env -> Dict String Known -> MonoExpr -> State -> ( MonoExpr, State )
walk env knowns expr st =
    case expr of
        MonoLet (Mono.MonoDef name bound) body t ->
            case floatOut env name bound body t of
                Reads.Known floated ->
                    walk env knowns floated st

                Reads.Absent ->
                    walkLet env knowns name bound body t st

                Reads.NotLoaded miss ->
                    walkLet env knowns name bound body t (noteMiss miss st)

        MonoLet (Mono.MonoTailDef name params bound) body t ->
            let
                inner =
                    shadow (name :: List.map Tuple.first params) knowns

                ( bound1, st1 ) =
                    walk env inner bound st

                ( body1, st2 ) =
                    walk env (shadow [ name ] knowns) body st1
            in
            ( MonoLet (Mono.MonoTailDef name params bound1) body1 t, st2 )

        MonoDestruct ((Mono.MonoDestructor name _ _) as d) inner t ->
            let
                ( inner1, st1 ) =
                    walk env (shadow [ name ] knowns) inner st
            in
            ( MonoDestruct d inner1 t, st1 )

        MonoClosure info body t ->
            -- A closure body runs later, with its own bindings; nothing is assumed inside it.
            let
                ( captures1, st1 ) =
                    List.foldr
                        (\( n, e, b ) ( acc, s ) ->
                            let
                                ( e1, s1 ) =
                                    walk env knowns e s
                            in
                            ( ( n, e1, b ) :: acc, s1 )
                        )
                        ( [], st )
                        info.captures

                ( body1, st2 ) =
                    walk env Dict.empty body st1
            in
            ( MonoClosure { info | captures = captures1 } body1 t, st2 )

        MonoCase label scrut decider jumps t ->
            case Dict.get scrut knowns of
                Just known ->
                    let
                        trivial =
                            List.all isTrivial known.args

                        decided =
                            evalDecider scrut known.ctor decider

                        stats : Stats
                        stats =
                            st.stats

                        stats1 : Stats
                        stats1 =
                            { stats
                                | sites = stats.sites + 1
                                , trivialArgs =
                                    if trivial then
                                        stats.trivialArgs + 1

                                    else
                                        stats.trivialArgs
                                , rootOnly =
                                    if decided /= Nothing then
                                        stats.rootOnly + 1

                                    else
                                        stats.rootOnly
                            }

                        st1 : State
                        st1 =
                            { st | stats = stats1 }
                    in
                    case ( env.fold && trivial, decided ) of
                        ( True, Just choice ) ->
                            let
                                chosen =
                                    case choice of
                                        Mono.Inline e ->
                                            Just e

                                        Mono.Jump i ->
                                            List.filter (\( j, _ ) -> j == i) jumps |> List.head |> Maybe.map Tuple.second
                            in
                            case chosen of
                                Just e ->
                                    walk env knowns (bindFields scrut known e) { st | stats = { stats1 | folded = stats1.folded + 1 } }

                                Nothing ->
                                    walkCaseChildren env knowns label scrut decider jumps t st1

                        _ ->
                            walkCaseChildren env knowns label scrut decider jumps t st1

                Nothing ->
                    walkCaseChildren env knowns label scrut decider jumps t st

        _ ->
            walkChildren env knowns expr st


{-| Walks `let name = bound in body` as it stands, where `floatOut` moves nothing out of `bound`.
-}
walkLet : Env -> Dict String Known -> String -> MonoExpr -> MonoExpr -> Mono.MonoType -> State -> ( MonoExpr, State )
walkLet env knowns name bound body t st =
    let
        ( bound1, st1 ) =
            walk env knowns bound st

        shadowed : Dict String Known
        shadowed =
            shadow [ name ] knowns

        ( isKnown, knowns1, st1a ) =
            case knownBinding env knowns name bound1 of
                Reads.Known k ->
                    ( True, Dict.insert name k shadowed, st1 )

                Reads.Absent ->
                    ( False, shadowed, st1 )

                Reads.NotLoaded miss ->
                    ( False, shadowed, noteMiss miss st1 )

        ( body1, st2 ) =
            walk env knowns1 body st1a

        stats2 : Stats
        stats2 =
            st2.stats
    in
    if env.fold && isKnown && stats2.folded > st1.stats.folded && not (usesName name body1) then
        ( body1, { st2 | stats = { stats2 | bindingsDropped = stats2.bindingsDropped + 1 } } )

    else
        ( MonoLet (Mono.MonoDef name bound1) body1 t, st2 )


{-| Walks the branches of a `case` that is not folded, both those inside its decision tree and those
in its jump list.
-}
walkCaseChildren : Env -> Dict String Known -> String -> String -> Mono.Decider Mono.MonoChoice -> List ( Int, MonoExpr ) -> Mono.MonoType -> State -> ( MonoExpr, State )
walkCaseChildren env knowns label scrut decider jumps t st =
    let
        ( decider1, st1 ) =
            walkDecider env knowns decider st

        ( jumps1, st2 ) =
            List.foldr
                (\( i, e ) ( acc, s ) ->
                    let
                        ( e1, s1 ) =
                            walk env knowns e s
                    in
                    ( ( i, e1 ) :: acc, s1 )
                )
                ( [], st1 )
                jumps
    in
    ( MonoCase label scrut decider1 jumps1 t, st2 )


{-| Walks the branches held in the leaves of a decision tree, leaving its tests as they are.
-}
walkDecider : Env -> Dict String Known -> Mono.Decider Mono.MonoChoice -> State -> ( Mono.Decider Mono.MonoChoice, State )
walkDecider env knowns decider st =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            Tuple.mapFirst (\e1 -> Mono.Leaf (Mono.Inline e1)) (walk env knowns e st)

        Mono.Leaf (Mono.Jump _) ->
            ( decider, st )

        Mono.Chain tests s f ->
            let
                ( s1, st1 ) =
                    walkDecider env knowns s st

                ( f1, st2 ) =
                    walkDecider env knowns f st1
            in
            ( Mono.Chain tests s1 f1, st2 )

        Mono.FanOut path edges fallback ->
            let
                ( edges1, st1 ) =
                    NE.foldr
                        (\( test, d ) ( acc, s ) ->
                            let
                                ( d1, s1 ) =
                                    walkDecider env knowns d s
                            in
                            ( ( test, d1 ) :: acc, s1 )
                        )
                        ( [], st )
                        edges

                ( fallback1, st2 ) =
                    walkDecider env knowns fallback st1
            in
            case edges1 of
                first :: rest ->
                    ( Mono.FanOut path (NE.Nonempty first rest) fallback1, st2 )

                [] ->
                    ( decider, st )


{-| Walks the children of `expr` as `walkShallow` does.
-}
walkChildren : Env -> Dict String Known -> MonoExpr -> State -> ( MonoExpr, State )
walkChildren =
    walkShallow


{-| Walks the direct sub-expressions of `expr`, each with the same known locals. This is right only
for an expression that binds no names. `walk` handles the forms that do, and `case`, itself; given
one of those, this returns it unchanged.
-}
walkShallow : Env -> Dict String Known -> MonoExpr -> State -> ( MonoExpr, State )
walkShallow env knowns expr st =
    case expr of
        MonoCall r f args t ci ->
            let
                ( f1, s1 ) =
                    walk env knowns f st

                ( args1, s2 ) =
                    walkList env knowns args s1
            in
            ( MonoCall r f1 args1 t ci, s2 )

        MonoTailCall n args t ->
            let
                ( es, s1 ) =
                    walkList env knowns (List.map Tuple.second args) st
            in
            ( MonoTailCall n (List.map2 (\( an, _ ) e -> ( an, e )) args es) t, s1 )

        MonoIf branches final t ->
            let
                ( conds, s1 ) =
                    walkList env knowns (List.map Tuple.first branches) st

                ( thens, s2 ) =
                    walkList env knowns (List.map Tuple.second branches) s1

                ( final1, s3 ) =
                    walk env knowns final s2
            in
            ( MonoIf (List.map2 Tuple.pair conds thens) final1 t, s3 )

        MonoList r items t ->
            Tuple.mapFirst (\es -> MonoList r es t) (walkList env knowns items st)

        MonoRecordCreate fields t ->
            let
                ( es, s1 ) =
                    walkList env knowns (List.map Tuple.second fields) st
            in
            ( MonoRecordCreate (List.map2 (\( n, _ ) e -> ( n, e )) fields es) t, s1 )

        MonoRecordAccess inner n t ->
            Tuple.mapFirst (\e -> MonoRecordAccess e n t) (walk env knowns inner st)

        MonoRecordUpdate record updates t ->
            let
                ( record1, s1 ) =
                    walk env knowns record st

                ( es, s2 ) =
                    walkList env knowns (List.map Tuple.second updates) s1
            in
            ( MonoRecordUpdate record1 (List.map2 (\( n, _ ) e -> ( n, e )) updates es) t, s2 )

        MonoTupleCreate r elems t ->
            let
                ( es, s1 ) =
                    walkList env knowns (Mono.tupleToList elems) st
            in
            ( MonoTupleCreate r (rebuildTuple elems es) t, s1 )

        _ ->
            ( expr, st )


{-| Builds a tuple shape from the elements `es`, which should be as many as `shape` has. Crashes
when there are fewer than two.
-}
rebuildTuple : Mono.TupleShape a -> List b -> Mono.TupleShape b
rebuildTuple shape es =
    case ( shape, es ) of
        ( Mono.T2 _ _, [ a, b ] ) ->
            Mono.T2 a b

        ( _, [ a, b, c ] ) ->
            Mono.T3 a b c

        ( _, a :: b :: _ ) ->
            Mono.T2 a b

        _ ->
            System.Crash.crash "KnownCtorCase.rebuildTuple: arity"


{-| Walks each expression in a list with the same known locals. The list keeps its order, but the
counts are threaded from the last expression to the first.
-}
walkList : Env -> Dict String Known -> List MonoExpr -> State -> ( List MonoExpr, State )
walkList env knowns es st =
    List.foldr
        (\e ( acc, s ) ->
            let
                ( e1, s1 ) =
                    walk env knowns e s
            in
            ( e1 :: acc, s1 )
        )
        ( [], st )
        es


{-| Returns the branch the decision tree takes when `scrut`, the local being matched, was built by
the constructor `ctor`, or `Nothing` when that does not decide it.

A `Chain` fails as soon as one of its tests is known to fail, whatever its other tests are on. It
succeeds only when all of them are known to pass.

-}
evalDecider : String -> String -> Mono.Decider Mono.MonoChoice -> Maybe Mono.MonoChoice
evalDecider scrut ctor decider =
    case decider of
        Mono.Leaf choice ->
            Just choice

        Mono.Chain tests success failure ->
            let
                results =
                    NE.toList tests |> List.map (\( p, test ) -> testResult scrut ctor p test)
            in
            if List.any ((==) (Just False)) results then
                evalDecider scrut ctor failure

            else if List.all ((==) (Just True)) results then
                evalDecider scrut ctor success

            else
                Nothing

        Mono.FanOut path edges fallback ->
            if isRoot scrut path then
                let
                    hit =
                        NE.toList edges
                            |> List.filter
                                (\( test, _ ) ->
                                    case test of
                                        Test.FCtor _ name _ _ _ ->
                                            name == ctor

                                        _ ->
                                            False
                                )
                            |> List.head
                in
                case hit of
                    Just ( _, d ) ->
                        evalDecider scrut ctor d

                    Nothing ->
                        evalDecider scrut ctor fallback

            else
                Nothing


{-| Tells whether the path is the local `scrut` itself, not a part of its value.
-}
isRoot : String -> Mono.MonoDtPath -> Bool
isRoot scrut path =
    case path of
        Mono.DtRoot name _ ->
            name == scrut

        _ ->
            False


{-| Returns the result of a test when `scrut` was built by the constructor `ctor`. It is known only
for a constructor test on `scrut` itself, and `Nothing` otherwise.
-}
testResult : String -> String -> Mono.MonoDtPath -> Test.Test -> Maybe Bool
testResult scrut ctor path test =
    if isRoot scrut path then
        case test of
            Test.IsCtor _ name _ _ _ ->
                Just (name == ctor)

            _ ->
                Nothing

    else
        Nothing


{-| Returns `e` with the destructurings that read a field of `scrut` by its position, with
`Mono.MonoIndex`, changed to use the constructor's argument for that field. A `Mono.MonoUnbox` of
`scrut` itself is left as it is.

One that reads the field itself becomes a `let` that binds the name to the argument. One that reads
something inside the field starts from the argument instead, if the argument is a local variable. If
it is not, the destructuring is left as it is and still reads `scrut`.

The bodies of closures inside `e` are changed too, but no capture is added to their lists.

-}
bindFields : String -> Known -> MonoExpr -> MonoExpr
bindFields scrut known e =
    Traverse.mapExpr
        (\sub ->
            case sub of
                MonoDestruct (Mono.MonoDestructor name path ty) inner t ->
                    case path of
                        Mono.MonoIndex k (Mono.CustomContainer _) _ (Mono.MonoRoot root _) ->
                            if root == scrut then
                                case List.drop k known.args |> List.head of
                                    Just arg ->
                                        Just (MonoLet (Mono.MonoDef name arg) inner t)

                                    Nothing ->
                                        Nothing

                            else
                                Nothing

                        _ ->
                            case rerootPath scrut known path of
                                Just path1 ->
                                    Just (MonoDestruct (Mono.MonoDestructor name path1 ty) inner t)

                                Nothing ->
                                    Nothing

                _ ->
                    Nothing
        )
        e


{-| Returns `path` with the `Mono.MonoIndex` read of a field of `scrut` that it starts with replaced
by the local variable that is the constructor's argument for the field. Returns `Nothing` when the
path does not start with such a read, or the argument is not a local variable.
-}
rerootPath : String -> Known -> Mono.MonoPath -> Maybe Mono.MonoPath
rerootPath scrut known path =
    case path of
        Mono.MonoIndex k (Mono.CustomContainer _) _ (Mono.MonoRoot root _) ->
            if root == scrut then
                case List.drop k known.args |> List.head of
                    Just (MonoVarLocal n t) ->
                        Just (Mono.MonoRoot n t)

                    _ ->
                        Nothing

            else
                Nothing

        Mono.MonoIndex i kind ty inner ->
            Maybe.map (Mono.MonoIndex i kind ty) (rerootPath scrut known inner)

        Mono.MonoField n ty inner ->
            Maybe.map (Mono.MonoField n ty) (rerootPath scrut known inner)

        Mono.MonoUnbox ty inner ->
            Maybe.map (Mono.MonoUnbox ty) (rerootPath scrut known inner)

        Mono.MonoRoot _ _ ->
            Nothing


{-| Tells whether `name` occurs in `e` as a variable, as the start of a destructuring's path, as the
local a `case` matches on, as the name of a closure's capture, or as the function a tail call calls.

Scope is ignored, so an occurrence that refers to another binding of the same name counts too.

-}
usesName : String -> MonoExpr -> Bool
usesName name e =
    Traverse.foldExpr
        (\sub found ->
            found
                || (case sub of
                        MonoVarLocal n _ ->
                            n == name

                        MonoDestruct (Mono.MonoDestructor _ path _) _ _ ->
                            Traverse.pathRoot path == name

                        MonoCase _ scrut _ _ _ ->
                            scrut == name

                        MonoClosure info _ _ ->
                            List.any (\( n, _, _ ) -> n == name) info.captures

                        MonoTailCall n _ _ ->
                            n == name

                        _ ->
                            False
                   )
        )
        False
        e
