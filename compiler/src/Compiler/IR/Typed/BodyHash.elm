module Compiler.IR.Typed.BodyHash exposing
    ( Result, hashNodes, hashNode, hashType, globalName, globalNamed
    , Aliases, noAliases, Program, Definition, hashDefinition, hashAnnotations
    )

{-| To know whether a definition is the same as in an earlier build,
monomorphization needs a name for its content that does not contain any number
handed out during the build. This module computes one: the _body hash_ of a
definition, a hash of its node in the typed optimized graph.

Type variables, lambdas and arrows carry ids that are counted across the whole
program, or, for a solver root, across a module, so adding a definition can
change the ids in another. The hash is _normalised_: each such id is written as
its ordinal, its place in the order in which the walk over the node first meets
the ids of that kind. Type variables, source lambdas, arrow ids and solver roots
are four kinds, numbered separately. Two nodes that differ only in how these ids
are numbered therefore have the same hash, while the hash still depends on which
places in a node share an id. That an id is also used in another definition does
not show in it.

A global is written by its name. A local variable is written by its name too, so
renaming one changes the hash.

These parts of a node are left out:

  - source positions, so moving a definition within its file does not change its
    hash;
  - the dependency sets of definitions and recursive groups, and the solver
    variables of the type checker other than the roots in arrows, neither of
    which a graph read from a cache file has in full;
  - the home and the optional name of a `VarDebug`.

Everything is hashed with the `Wide` form of `Compiler.Core.StableHash`, which
gives the same number for the same input on every host. Unlike `Hash.hashed`,
the walk has no size limit.

A type alias is written as the hash of its _head_ (its home, name and arguments,
and which form its `Can.AliasType` has) and the hash of its _expansion_, the
type it stands for. One alias can occur in many types, so the hash of an
expansion is kept in a memo under the hash of the head. That is done only for an
expansion without type variables and without arrow identities, because the
ordinals in any other depend on what the walk met before it.

A `Link`, a node that only leads to another global, is hashed by `hashNodes` and
`hashDefinition` together with the node it leads to. Both follow a limited
number of links in a row, and write a marker in place of the node where they do
not reach one.

@docs Result, hashNodes, hashNode, hashType, globalName, globalNamed


# With the annotations

The body hash alone leaves out the annotations of the globals the body names,
and with them which ids the body shares with those annotations. It also leaves
out the super class of a type variable, such as `number`. `hashDefinition`
covers them.

@docs Aliases, noAliases, Program, Definition, hashDefinition, hashAnnotations

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.StableHash as SH
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DTest
import Compiler.IR.DecisionTree.TypedPath as DPath
import Compiler.IR.Source.Shader as Shader
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeVars as Vars
import Data.Map as DMap
import Data.NonEmptyList as NE
import Data.Set as EverySet
import Dict exposing (Dict)
import Kv exposing (Kv)


{-| The hashes of the nodes of a graph, by `globalName`.

`hashes` has the body hash of every node. `positions` has the position hashes,
which cover only the source positions met in a node: it is empty unless they
were asked for, and has no entry for a link. `fallbacks` counts the links that
were not followed to a node.

-}
type alias Result =
    { hashes : Dict String ( Int, Int )
    , positions : Dict String ( Int, Int )
    , fallbacks : Int
    }


{-| Returns the name of a global as text: `<author>/<project>/<Module>.<name>`.
-}
globalName : TOpt.Global -> String
globalName (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) =
    author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name


{-| Returns the global that `globalName` gives this name, or `Nothing` for a text of
another form.
-}
globalNamed : String -> Maybe TOpt.Global
globalNamed text =
    case String.split "/" text of
        [ author, project, place ] ->
            case List.reverse (String.indexes "." place) of
                i :: _ ->
                    Just (TOpt.Global (ModuleName.Canonical ( author, project ) (String.left i place)) (String.dropLeft (i + 1) place))

                [] ->
                    Nothing

        _ ->
            Nothing


{-| Returns the body hash of every node of the graph.

With `withPositions` it also returns a hash of the source positions in each node
that is not a link. When a definition was only moved, its body hash stays the
same and its position hash normally changes.

The hash of a link covers the names of the globals it leads through and, if it
reaches a node that is not a link, the body hash of that node.

-}
hashNodes : Bool -> DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId) -> Result
hashNodes withPositions nodes =
    let
        ( own, positions ) =
            DMap.foldl
                (\g node ( ( acc, posAcc ), aliases ) ->
                    case node of
                        TOpt.Link _ ->
                            ( ( acc, posAcc ), aliases )

                        _ ->
                            case hashNodeWith withPositions aliases node of
                                ( ( h, pos ), aliases1 ) ->
                                    ( ( Dict.insert (globalName g) h acc
                                      , if withPositions then
                                            Dict.insert (globalName g) pos posAcc

                                        else
                                            posAcc
                                      )
                                    , aliases1
                                    )
                )
                ( ( Dict.empty, Dict.empty ), noAliases )
                nodes
                |> Tuple.first

        linkHash : Int -> TOpt.Global -> ( ( Int, Int ), Int )
        linkHash depth target =
            let
                name =
                    globalName target

                base =
                    SH.initW |> SH.wordW 900 |> SH.stringW name
            in
            case Dict.get name own of
                Just h ->
                    ( SH.finishW (SH.pairW h base), 0 )

                Nothing ->
                    case DMap.get TOpt.toComparableGlobal target nodes of
                        Just (TOpt.Link next) ->
                            if depth <= 0 then
                                ( SH.finishW (SH.wordW 902 base), 1 )

                            else
                                case linkHash (depth - 1) next of
                                    ( h, fb ) ->
                                        ( SH.finishW (SH.pairW h base), fb )

                        _ ->
                            ( SH.finishW (SH.wordW 901 base), 1 )
    in
    DMap.foldl
        (\g node acc ->
            case node of
                TOpt.Link target ->
                    case linkHash 8 target of
                        ( h, fb ) ->
                            { acc | hashes = Dict.insert (globalName g) h acc.hashes, fallbacks = acc.fallbacks + fb }

                _ ->
                    acc
        )
        { hashes = own, positions = positions, fallbacks = 0 }
        nodes



-- ====== THE WALK ======


{-| The state of the walk: the hash so far, and the numberings, notes and memo
that go with it.
-}
type Acc
    = Acc SH.Wide Ids


{-| What the walk carries beside the body hash.

`positions` says whether source positions are hashed, and `pos` is their hash so
far. `classes`, when given, looks up the super class to write where a type
variable is first met. `aliases` is the memo. `refs` and `kernels` are the
globals and kernels that the expressions walked so far refer to.

-}
type alias Ids =
    { positions : Bool
    , pos : SH.Wide
    , mvars : Numbering
    , lambdas : Numbering
    , arrows : Numbering
    , roots : Numbering
    , slots : Int -- arrows with an identity met so far, repeats included
    , varsMet : Int -- occurrences of type variables met so far
    , aliases : Aliases
    , classes : Maybe (TypeIds.MVarId -> Maybe Vars.SuperType)
    , refs : Dict String TOpt.Global
    , kernels : Dict ( String, String, String ) ()
    }


{-| A memo that can be passed from one definition to the next within a run:
hashes of alias expansions by the hash of the alias's head, and hashes of
strings and of module names. The expansions serve one walk only (`freshIds`).

It must not outlive the run, because an alias's head says what the alias expands
to only while the alias's declaration stays the same.

-}
type alias Aliases =
    { expansions : Dict ( Int, Int ) ( Int, Int )
    , strings : Kv String ( Int, Int )
    , homes : Kv ModuleName.Canonical ( Int, Int )
    }


{-| The empty memo.
-}
noAliases : Aliases
noAliases =
    { expansions = Dict.empty, strings = Kv.empty, homes = Kv.empty }


{-| Returns the state for the start of a walk, with no id numbered and nothing
noted. The arguments are whether to hash source positions, the lookup of super
classes if they are to be written, and the memo to start from.

The memo's alias expansions are dropped. The same alias with the same arguments
can hold its expansion written in more than one way, and the memo keeps the one
met first, so with the expansions of an earlier walk the hash would depend on
what was hashed before.

-}
freshIds : Bool -> Maybe (TypeIds.MVarId -> Maybe Vars.SuperType) -> Aliases -> Ids
freshIds withPositions classes aliases =
    { positions = withPositions, pos = SH.initW, mvars = emptyNumbering, lambdas = emptyNumbering, arrows = emptyNumbering, roots = emptyNumbering, slots = 0, varsMet = 0, aliases = { aliases | expansions = Dict.empty }, classes = classes, refs = Dict.empty, kernels = Dict.empty }


{-| The ordinals given to the ids of one kind. `next` is the ordinal of the next
new id, kept because `Dict.size` walks the whole dictionary.
-}
type alias Numbering =
    { map : Dict Int Int
    , next : Int
    }


{-| A numbering in which no id has an ordinal yet.
-}
emptyNumbering : Numbering
emptyNumbering =
    { map = Dict.empty, next = 0 }


{-| Folds a number in [0, 2^52) into the hash.
-}
word : Int -> Acc -> Acc
word n (Acc h ids) =
    Acc (SH.wordW n h) ids


{-| Folds any `Int` into the hash.
-}
int : Int -> Acc -> Acc
int n (Acc h ids) =
    Acc (SH.intW n h) ids


{-| Folds a string into the hash as its own finished hash, which is taken from
the memo or added to it.
-}
str : String -> Acc -> Acc
str s (Acc h ids) =
    case Kv.get s ids.aliases.strings of
        Just k ->
            Acc (SH.pairW k h) ids

        Nothing ->
            let
                shared : Aliases
                shared =
                    ids.aliases

                k : ( Int, Int )
                k =
                    SH.finishW (SH.stringW s SH.initW)
            in
            Acc (SH.pairW k h) { ids | aliases = { shared | strings = Kv.insert s k shared.strings } }


{-| Folds a `Bool` into the hash, as 1 or 0.
-}
bool : Bool -> Acc -> Acc
bool b =
    word
        (if b then
            1

         else
            0
        )


{-| Folds the length of a list into the hash, then each element with `f`.
-}
list : (a -> Acc -> Acc) -> List a -> Acc -> Acc
list f xs acc =
    List.foldl f (word (List.length xs) acc) xs


{-| Folds a `Maybe` into the hash: 0 for `Nothing`, or 1 and then the value with
`f`.
-}
maybe : (a -> Acc -> Acc) -> Maybe a -> Acc -> Acc
maybe f m acc =
    case m of
        Nothing ->
            word 0 acc

        Just x ->
            f x (word 1 acc)


{-| Folds the ordinal of `id` in one of the numberings into the hash, giving it
the next ordinal if it has none. `get` and `set` read and replace that
numbering.
-}
ordinal : (Ids -> Numbering) -> (Numbering -> Ids -> Ids) -> Int -> Acc -> Acc
ordinal get set id (Acc h ids) =
    let
        table =
            get ids
    in
    case Dict.get id table.map of
        Just k ->
            Acc (SH.wordW k h) ids

        Nothing ->
            Acc (SH.wordW table.next h) (set { map = Dict.insert id table.next table.map, next = table.next + 1 } ids)


{-| Folds the ordinal of a type variable into the hash. Where the variable is
first met, its super class follows, if the walk has a lookup for those.
-}
mvar : TypeIds.MVarId -> Acc -> Acc
mvar id (Acc h0 ids0) =
    let
        numbered : Acc
        numbered =
            ordinal .mvars (\t ids -> { ids | mvars = t }) (Id.toComparable id) (Acc h0 { ids0 | varsMet = ids0.varsMet + 1 })
    in
    case ids0.classes of
        Nothing ->
            numbered

        Just classOf ->
            if Dict.member (Id.toComparable id) ids0.mvars.map then
                numbered

            else
                word
                    (case classOf id of
                        Nothing ->
                            0

                        Just Vars.Number ->
                            1

                        Just Vars.Comparable ->
                            2

                        Just Vars.Appendable ->
                            3

                        Just Vars.CompAppend ->
                            4
                    )
                    numbered


{-| Folds the ordinal of a lambda's id into the hash, or 0 for a lambda without
one.
-}
srcLambda : Maybe TypeIds.SrcLambdaId -> Acc -> Acc
srcLambda m =
    maybe (\id -> ordinal .lambdas (\t ids -> { ids | lambdas = t }) (Id.toComparable id)) m


{-| Folds the identity of an arrow into the hash: its kind and, unless it is
`NoArrow`, its ordinal among the identities of that kind.
-}
arrowSlot : TypeIds.ArrowSlot -> Acc -> Acc
arrowSlot slot acc =
    case slot of
        TypeIds.NoArrow ->
            word 0 acc

        TypeIds.SolverRoot i ->
            ordinal .roots (\t ids -> { ids | roots = t }) i (word 1 (countSlot acc))

        TypeIds.Arrow a ->
            ordinal .arrows (\t ids -> { ids | arrows = t }) (Id.toComparable a) (word 2 (countSlot acc))


{-| Returns what the walk carries beside the hash.
-}
accIds : Acc -> Ids
accIds (Acc _ ids) =
    ids


{-| Returns the hash so far.
-}
accHash : Acc -> SH.Wide
accHash (Acc h _) =
    h


{-| Counts one more arrow with an identity.
-}
countSlot : Acc -> Acc
countSlot (Acc h ids) =
    Acc h { ids | slots = ids.slots + 1 }


{-| Folds a source position into the position hash, if the walk keeps one. The
body hash does not change.
-}
region : A.Region -> Acc -> Acc
region (A.Region (A.Position r1 c1) (A.Position r2 c2)) ((Acc h ids) as acc) =
    if ids.positions then
        Acc h { ids | pos = ids.pos |> SH.intW r1 |> SH.intW c1 |> SH.intW r2 |> SH.intW c2 }

    else
        acc


{-| Folds a value into the hash with `f`, and its position as `region` does.
-}
located : (a -> Acc -> Acc) -> A.Located a -> Acc -> Acc
located f (A.At r x) acc =
    f x (region r acc)


{-| Folds a module's full name into the hash as its own finished hash, which is
taken from the memo or added to it.
-}
canonical : ModuleName.Canonical -> Acc -> Acc
canonical ((ModuleName.Canonical ( author, project ) moduleName) as home) (Acc h ids) =
    case Kv.get home ids.aliases.homes of
        Just k ->
            Acc (SH.pairW k h) ids

        Nothing ->
            let
                shared : Aliases
                shared =
                    ids.aliases

                k : ( Int, Int )
                k =
                    SH.finishW (SH.initW |> SH.stringW author |> SH.stringW project |> SH.stringW moduleName)
            in
            Acc (SH.pairW k h) { ids | aliases = { shared | homes = Kv.insert home k shared.homes } }


{-| Folds the home and the name of a global into the hash.
-}
global : TOpt.Global -> Acc -> Acc
global (TOpt.Global home name) acc =
    acc |> canonical home |> str name


{-| Folds a global that an expression refers to into the hash, and notes it in
`refs`.
-}
reference : TOpt.Global -> Acc -> Acc
reference g acc =
    case global g acc of
        Acc h ids ->
            Acc h { ids | refs = Dict.insert (globalName g) g ids.refs }


{-| Notes a kernel that an expression refers to. The hash does not change: the
caller folds the name in.
-}
kernel : ( String, String, String ) -> Acc -> Acc
kernel k (Acc h ids) =
    Acc h { ids | kernels = Dict.insert k () ids.kernels }


{-| Folds a zero-based index into the hash.
-}
index : Index.ZeroBased -> Acc -> Acc
index i =
    int (Index.toMachine i)


{-| Returns the body hash of one node. A `Link` is not followed: its hash covers
only the full name of its target.
-}
hashNode : TOpt.Node TypeIds.MVarId -> ( Int, Int )
hashNode node =
    Tuple.first (Tuple.first (hashNodeWith False noAliases node))


{-| Returns the hash of a type alone, with the ids in it numbered in the order
in which they first occur in the type.
-}
hashType : Can.Type TypeIds.MVarId -> ( Int, Int )
hashType t =
    case tipe t (Acc SH.initW (freshIds False Nothing noAliases)) of
        Acc h _ ->
            SH.finishW h


{-| Returns the body hash and the position hash of one node, and the memo with
what the node added to it. Without `withPositions` the position hash is that of
a node without positions.
-}
hashNodeWith : Bool -> Aliases -> TOpt.Node TypeIds.MVarId -> ( ( ( Int, Int ), ( Int, Int ) ), Aliases )
hashNodeWith withPositions aliases node =
    let
        acc0 =
            Acc SH.initW (freshIds withPositions Nothing aliases)
    in
    case nodeW node acc0 of
        Acc h ids ->
            ( ( SH.finishW h, SH.finishW ids.pos ), ids.aliases )



-- ====== A DEFINITION WITH ITS ANNOTATIONS ======


{-| The lookups `hashDefinition` needs: the node of a global, its annotation,
and the super class of a type variable.
-}
type alias Program =
    { node : TOpt.Global -> Maybe (TOpt.Node TypeIds.MVarId)
    , annotation : TOpt.Global -> Maybe (Can.Annotation TypeIds.MVarId)
    , classOf : TypeIds.MVarId -> Maybe Vars.SuperType
    }


{-| A definition hashed together with the annotations of the globals it refers
to.

`hash` covers the definition's node, with links followed; its annotation; if the
node is a recursive group, the annotations of the group's members; the
annotations of the globals in `refs`; and the super classes of the type
variables met. All of these share one numbering of ids, so the hash also depends
on which ids the body and the annotations have in common.

`extras` pairs the name of each further global `hashDefinition` was given with a
hash of its annotation, whose ids continue the same numbering.

`refs` holds, by name, the globals the body refers to and the definition itself.
`nodes` holds the names of the definition and of the globals its links were
followed to, the last one first. `kernels` holds the kernels the body refers to,
each as prefix, home and name.

`vars` and `lambdas` give the ordinals of the type variables and the source
lambdas met in the body, the annotations and `extras`.

-}
type alias Definition =
    { hash : ( Int, Int )
    , extras : List ( String, ( Int, Int ) )
    , refs : Dict String TOpt.Global
    , nodes : List String
    , kernels : List ( String, String, String )
    , vars : Dict Int Int
    , lambdas : Dict Int Int
    }


{-| Returns `g` as a `Definition`, with the annotations of the globals in
`extras` hashed after it, and the memo with what the walk added to it.

A global without a node still has a hash, which covers its name, its annotation
if it has one, and the lack of a node.

-}
hashDefinition : Program -> List TOpt.Global -> TOpt.Global -> Aliases -> ( Definition, Aliases )
hashDefinition program extras g aliases =
    let
        nodeAt : Int -> TOpt.Global -> List String -> Acc -> ( List String, Acc )
        nodeAt fuel ((TOpt.Global home _) as at) names acc =
            let
                names1 : List String
                names1 =
                    globalName at :: names
            in
            case program.node at of
                Nothing ->
                    ( names1, word 901 acc )

                Just (TOpt.Link target) ->
                    if fuel <= 0 then
                        ( names1, acc |> word 902 |> global target )

                    else
                        nodeAt (fuel - 1) target names1 (acc |> word 900 |> global target)

                Just ((TOpt.Cycle members values funcs _) as node) ->
                    ( names1
                    , (members ++ List.map Tuple.first values ++ List.map defName funcs)
                        |> List.foldl (\n -> Dict.insert n ()) Dict.empty
                        |> Dict.keys
                        |> List.foldl (\n -> annotationW program (TOpt.Global home n)) (nodeW node acc)
                    )

                Just node ->
                    ( names1, nodeW node acc )

        ( nodes, bodyAcc ) =
            nodeAt 8 g [] (annotationW program g (Acc SH.initW (freshIds False (Just program.classOf) aliases)))

        refs : Dict String TOpt.Global
        refs =
            Dict.insert (globalName g) g (accIds bodyAcc).refs

        (Acc h ids) =
            Dict.foldl (\_ r acc -> annotationW program r acc) bodyAcc refs

        ( extraHashes, idsAll ) =
            List.foldl
                (\x ( done, is ) ->
                    case annotationW program x (Acc SH.initW is) of
                        Acc xh is1 ->
                            ( ( globalName x, SH.finishW xh ) :: done, is1 )
                )
                ( [], ids )
                extras
    in
    ( { hash = SH.finishW h
      , extras = List.reverse extraHashes
      , refs = refs
      , nodes = nodes
      , kernels = Dict.keys ids.kernels
      , vars = idsAll.mvars.map
      , lambdas = idsAll.lambdas.map
      }
    , idsAll.aliases
    )


{-| Writes a global's name and its annotation, or that it has none.
-}
annotationW : Program -> TOpt.Global -> Acc -> Acc
annotationW program of_ acc =
    maybe (\(Can.Forall vars t) a -> a |> list str (Dict.keys vars) |> tipe t) (program.annotation of_) (global of_ acc)


{-| Returns the hash of the annotation of each of `globals`, which are those of one
module in a fixed order, and the alias memo grown by them. A hash covers the
class of every type variable and which ids the annotation shares with those
before it in the list: such an id is also written as the first global whose
annotation has it and its ordinal there. So the hashes of several annotations
of a module determine what those annotations have in common. Annotations of
different modules share no id (`Compiler.PreMono.AssignMVarIds`).
-}
hashAnnotations : Program -> List TOpt.Global -> Aliases -> ( List ( String, ( Int, Int ) ), Aliases )
hashAnnotations program globals aliases0 =
    let
        noOwners : Owners
        noOwners =
            { mvars = Dict.empty, arrows = Dict.empty, roots = Dict.empty }

        step : TOpt.Global -> ( List ( String, ( Int, Int ) ), Owners, Aliases ) -> ( List ( String, ( Int, Int ) ), Owners, Aliases )
        step g ( done, owners, aliases ) =
            case annotationW program g (Acc SH.initW (freshIds False (Just program.classOf) aliases)) of
                (Acc _ ids) as acc ->
                    let
                        name : String
                        name =
                            globalName g

                        ( acc1, mvars ) =
                            sharedW name ids.mvars.map ( acc, owners.mvars )

                        ( acc2, arrows ) =
                            sharedW name ids.arrows.map ( word 911 acc1, owners.arrows )

                        ( acc3, roots ) =
                            sharedW name ids.roots.map ( word 912 acc2, owners.roots )
                    in
                    ( ( name, SH.finishW (accHash acc3) ) :: done
                    , { mvars = mvars, arrows = arrows, roots = roots }
                    , (accIds acc3).aliases
                    )

        ( hashes, _, aliases1 ) =
            List.foldl step ( [], noOwners, aliases0 ) globals
    in
    ( List.reverse hashes, aliases1 )


{-| The global whose annotation first had each id, and the id's ordinal in it.
-}
type alias Owners =
    { mvars : Dict Int ( String, Int )
    , arrows : Dict Int ( String, Int )
    , roots : Dict Int ( String, Int )
    }


{-| Writes the owner of each id of `ordinals` that has one, in the order of the
ordinals, and makes the global `name` the owner of the others.
-}
sharedW : String -> Dict Int Int -> ( Acc, Dict Int ( String, Int ) ) -> ( Acc, Dict Int ( String, Int ) )
sharedW name ordinals start =
    Dict.toList ordinals
        |> List.map (\( id, k ) -> ( k, id ))
        |> List.sort
        |> List.foldl
            (\( k, id ) ( acc, owners ) ->
                case Dict.get id owners of
                    Just ( owner, at ) ->
                        ( acc |> word (k + 1) |> str owner |> word at, owners )

                    Nothing ->
                        ( acc, Dict.insert id ( name, k ) owners )
            )
            start


{-| Returns the name a `Def` binds.
-}
defName : TOpt.Def TypeIds.MVarId -> String
defName d =
    case d of
        TOpt.Def _ n _ _ ->
            n

        TOpt.TailDef _ n _ _ _ _ ->
            n


{-| Folds a node into the hash: a number for its constructor, then its parts,
except dependency sets. A `Link` is folded in as its target's name.
-}
nodeW : TOpt.Node TypeIds.MVarId -> Acc -> Acc
nodeW node acc =
    case node of
        TOpt.Define e _ m ->
            acc |> word 1 |> expr e |> meta m

        TOpt.TrackedDefine r e _ m ->
            acc |> word 2 |> region r |> expr e |> meta m

        TOpt.Ctor i arity t ->
            acc |> word 3 |> index i |> int arity |> tipe t

        TOpt.Enum i t ->
            acc |> word 4 |> index i |> tipe t

        TOpt.Box t ->
            acc |> word 5 |> tipe t

        TOpt.Link g ->
            acc |> word 6 |> global g

        TOpt.Cycle names values funcs _ ->
            acc
                |> word 7
                |> list str names
                |> list (\( n, e ) a -> a |> str n |> expr e) values
                |> list def funcs

        TOpt.Manager ->
            word 8 acc

        TOpt.PortIncoming m ->
            acc |> word 9 |> meta m

        TOpt.PortOutgoing m ->
            acc |> word 10 |> meta m


{-| Folds the type of a node's meta into the hash. Its solver variable is left
out.
-}
meta : TOpt.Meta TypeIds.MVarId -> Acc -> Acc
meta m =
    tipe m.tipe


{-| Folds an expression into the hash: a number for its constructor, then its
parts, without those the module docstring lists as left out. The globals and
kernels its variables refer to are noted.
-}
expr : TOpt.Expr TypeIds.MVarId -> Acc -> Acc
expr e acc =
    case e of
        TOpt.Bool r b m ->
            acc |> word 1 |> region r |> bool b |> meta m

        TOpt.Chr r s m ->
            acc |> word 2 |> region r |> str s |> meta m

        TOpt.Str r s m ->
            acc |> word 3 |> region r |> str s |> meta m

        TOpt.Int r i wide m ->
            acc |> word 4 |> region r |> int i |> maybe (\w a -> a |> str (String.fromFloat w.float) |> bool w.intExact) wide |> meta m

        TOpt.Float r f m ->
            acc |> word 5 |> region r |> str (String.fromFloat f) |> meta m

        TOpt.VarLocal n m ->
            acc |> word 6 |> str n |> meta m

        TOpt.TrackedVarLocal r n m ->
            acc |> word 7 |> region r |> str n |> meta m

        TOpt.VarGlobal r g m ->
            acc |> word 8 |> region r |> reference g |> meta m

        TOpt.VarEnum r g i m ->
            acc |> word 9 |> region r |> reference g |> index i |> meta m

        TOpt.VarBox r g m ->
            acc |> word 10 |> region r |> reference g |> meta m

        TOpt.VarCycle r home n m ->
            acc |> word 11 |> region r |> reference (TOpt.Global home n) |> meta m

        TOpt.VarDebug r n _ _ m ->
            acc |> word 12 |> region r |> kernel ( "Elm", "Debug", n ) |> str n |> meta m

        TOpt.VarKernel r prefix home n m ->
            acc |> word 13 |> region r |> kernel ( prefix, home, n ) |> str prefix |> str home |> str n |> meta m

        TOpt.List r es m ->
            acc |> word 14 |> region r |> list expr es |> meta m

        TOpt.Function lam params body m ->
            acc |> word 15 |> srcLambda lam |> list (\( n, t ) a -> a |> str n |> tipe t) params |> expr body |> meta m

        TOpt.TrackedFunction lam params body m ->
            acc |> word 16 |> srcLambda lam |> list (\( n, t ) a -> a |> located str n |> tipe t) params |> expr body |> meta m

        TOpt.Call r f args m ->
            acc |> word 17 |> region r |> expr f |> list expr args |> meta m

        TOpt.TailCall n args m ->
            acc |> word 18 |> str n |> list (\( an, ae ) a -> a |> str an |> expr ae) args |> meta m

        TOpt.If branches final m ->
            acc |> word 19 |> list (\( c, b ) a -> a |> expr c |> expr b) branches |> expr final |> meta m

        TOpt.Let grouping d body m ->
            acc |> word 20 |> bool (grouping == TOpt.WithNext) |> def d |> expr body |> meta m

        TOpt.Destruct d body m ->
            acc |> word 21 |> destructor d |> expr body |> meta m

        TOpt.Case label root decider jumps m ->
            acc |> word 22 |> str label |> str root |> deciderW decider |> list (\( i, j ) a -> a |> int i |> expr j) jumps |> meta m

        TOpt.Accessor r n m ->
            acc |> word 23 |> region r |> str n |> meta m

        TOpt.Access rec r n m ->
            acc |> word 24 |> expr rec |> region r |> str n |> meta m

        TOpt.Update r rec fields m ->
            acc |> word 25 |> region r |> expr rec |> list (\( n, fe ) a -> a |> located str n |> expr fe) (DMap.toList fields) |> meta m

        TOpt.Record fields m ->
            acc |> word 26 |> list (\( n, fe ) a -> a |> str n |> expr fe) (Dict.toList fields) |> meta m

        TOpt.TrackedRecord r fields m ->
            acc |> word 27 |> region r |> list (\( n, fe ) a -> a |> located str n |> expr fe) (DMap.toList fields) |> meta m

        TOpt.Unit m ->
            acc |> word 28 |> meta m

        TOpt.Tuple r a b c m ->
            acc |> word 29 |> region r |> expr a |> expr b |> maybe expr c |> meta m

        TOpt.Shader (Shader.Source src) attrs uniforms m ->
            acc |> word 30 |> str src |> list str (EverySet.toList attrs) |> list str (EverySet.toList uniforms) |> meta m


{-| Folds a `Def` into the hash. The solver variable of a `TailDef` is left out.
-}
def : TOpt.Def TypeIds.MVarId -> Acc -> Acc
def d acc =
    case d of
        TOpt.Def r n e t ->
            acc |> word 1 |> region r |> str n |> expr e |> tipe t

        TOpt.TailDef r n params body t _ ->
            acc |> word 2 |> region r |> str n |> list (\( pn, pt ) a -> a |> located str pn |> tipe pt) params |> expr body |> tipe t


{-| Folds one binding of a destructuring pattern into the hash: its name, path
and type.
-}
destructor : TOpt.Destructor TypeIds.MVarId -> Acc -> Acc
destructor (TOpt.Destructor n path m) acc =
    acc |> str n |> pathW path |> meta m


{-| Folds a destructuring path into the hash, from its last step back to the
root.
-}
pathW : TOpt.Path -> Acc -> Acc
pathW path acc =
    case path of
        TOpt.Index i hint rest ->
            acc |> word 1 |> index i |> hintW hint |> pathW rest

        TOpt.Field n rest ->
            acc |> word 2 |> str n |> pathW rest

        TOpt.Unbox rest ->
            acc |> word 3 |> pathW rest

        TOpt.Root n ->
            acc |> word 4 |> str n


{-| Folds the container kind of a destructuring step into the hash.
-}
hintW : TOpt.ContainerHint -> Acc -> Acc
hintW hint acc =
    case hint of
        TOpt.HintList ->
            word 1 acc

        TOpt.HintTuple2 ->
            word 2 acc

        TOpt.HintTuple3 ->
            word 3 acc

        TOpt.HintCustom n ->
            acc |> word 4 |> str n


{-| Folds the container kind of a decision tree's path step into the hash.
-}
dtHintW : DPath.ContainerHint -> Acc -> Acc
dtHintW hint acc =
    case hint of
        DPath.HintList ->
            word 1 acc

        DPath.HintTuple2 ->
            word 2 acc

        DPath.HintTuple3 ->
            word 3 acc

        DPath.HintCustom n ->
            acc |> word 4 |> str n


{-| Folds the path to a value that a decision tree tests into the hash.
-}
dtPath : DPath.Path -> Acc -> Acc
dtPath path acc =
    case path of
        DPath.Index i hint rest ->
            acc |> word 1 |> index i |> dtHintW hint |> dtPath rest

        DPath.Unbox rest ->
            acc |> word 2 |> dtPath rest

        DPath.Empty ->
            word 3 acc


{-| Folds into the hash which of the three kinds of union a constructor belongs
to.
-}
ctorOpts : Can.CtorOpts -> Acc -> Acc
ctorOpts opts =
    word
        (case opts of
            Can.Normal ->
                1

            Can.Enum ->
                2

            Can.Unbox ->
                3
        )


{-| Folds a test of a decision tree's `Chain` into the hash.
-}
testW : DTest.Test -> Acc -> Acc
testW test acc =
    case test of
        DTest.IsCtor home n i numAlts opts ->
            acc |> word 1 |> canonical home |> str n |> index i |> int numAlts |> ctorOpts opts

        DTest.IsCons ->
            word 2 acc

        DTest.IsNil ->
            word 3 acc

        DTest.IsInt i ->
            acc |> word 4 |> int i

        DTest.IsChr s ->
            acc |> word 5 |> str s

        DTest.IsStr s ->
            acc |> word 6 |> str s

        DTest.IsBool b ->
            acc |> word 7 |> bool b


{-| Folds a test of a decision tree's `FanOut` into the hash.
-}
fanTestW : DTest.FanTest -> Acc -> Acc
fanTestW test acc =
    case test of
        DTest.FCtor home n i numAlts opts ->
            acc |> word 1 |> canonical home |> str n |> index i |> int numAlts |> ctorOpts opts

        DTest.FInt i ->
            acc |> word 2 |> int i

        DTest.FChr s ->
            acc |> word 3 |> str s

        DTest.FStr s ->
            acc |> word 4 |> str s


{-| Folds a non-empty list into the hash as `list` does.
-}
nonempty : (a -> Acc -> Acc) -> NE.Nonempty a -> Acc -> Acc
nonempty f (NE.Nonempty x xs) =
    list f (x :: xs)


{-| Folds the decision tree of a `case` into the hash, with the branches inlined
in its leaves.
-}
deciderW : TOpt.Decider (TOpt.Choice TypeIds.MVarId) -> Acc -> Acc
deciderW decider acc =
    case decider of
        TOpt.Leaf choice ->
            case choice of
                TOpt.Inline e ->
                    acc |> word 1 |> expr e

                TOpt.Jump i ->
                    acc |> word 2 |> int i

        TOpt.Chain tests yes no ->
            acc |> word 3 |> nonempty (\( p, t ) a -> a |> dtPath p |> testW t) tests |> deciderW yes |> deciderW no

        TOpt.FanOut p edges fallback ->
            acc |> word 4 |> dtPath p |> nonempty (\( t, d ) a -> a |> fanTestW t |> deciderW d) edges |> deciderW fallback


{-| Folds a type into the hash. An alias is folded in as the hash of its head
and the hash of its expansion. The hash of the expansion comes from the memo if
it is there, and is added to the memo if the expansion met no type variable and
no arrow with an identity.

One walk can meet an alias with the same head and its expansion written in two
ways. They are the same type, so both have arrows or neither has. In a program
to be specialized every arrow has an identity (`Compiler.PreMono.AssignMVarIds`,
`Compiler.PreMono.Fresh`), so a memoized expansion never stands for one whose
arrows the walk had to note.

-}
tipe : Can.Type TypeIds.MVarId -> Acc -> Acc
tipe t acc =
    case t of
        Can.TLambda slot a b ->
            acc |> word 1 |> arrowSlot slot |> tipe a |> tipe b

        Can.TVar id ->
            acc |> word 2 |> mvar id

        Can.TType home n args ->
            acc |> word 3 |> canonical home |> str n |> list tipe args

        Can.TRecord fields ext ->
            acc
                |> word 4
                |> list (\( n, Can.FieldType i ft ) a -> a |> str n |> int i |> tipe ft) (Dict.toList fields)
                |> maybe mvar ext

        Can.TUnit ->
            word 5 acc

        Can.TTuple a b c ->
            acc |> word 6 |> tipe a |> tipe b |> maybe tipe c

        Can.TAlias home n args aliasType ->
            let
                ( tag, inner ) =
                    case aliasType of
                        Can.Holey i ->
                            ( 1, i )

                        Can.Filled i ->
                            ( 2, i )

                (Acc headH ids1) =
                    Acc (SH.wordW tag (SH.wordW 70 SH.initW)) (accIds acc)
                        |> canonical home
                        |> str n
                        |> list (\( id, at ) a -> a |> mvar id |> tipe at) args

                head =
                    SH.finishW headH

                h1 =
                    SH.pairW head (SH.wordW 7 (accHash acc))
            in
            case Dict.get head ids1.aliases.expansions of
                Just innerHash ->
                    Acc (SH.pairW innerHash h1) ids1

                Nothing ->
                    case tipe inner (Acc SH.initW ids1) of
                        Acc innerH ids2 ->
                            let
                                innerHash =
                                    SH.finishW innerH

                                closed =
                                    ids2.slots == ids1.slots && ids2.varsMet == ids1.varsMet
                            in
                            Acc (SH.pairW innerHash h1)
                                (if closed then
                                    withExpansion head innerHash ids2

                                 else
                                    ids2
                                )


{-| Adds the hash of an alias's expansion to the memo, under the hash of its
head.
-}
withExpansion : ( Int, Int ) -> ( Int, Int ) -> Ids -> Ids
withExpansion head innerHash ids =
    let
        shared : Aliases
        shared =
            ids.aliases
    in
    { ids | aliases = { shared | expansions = Dict.insert head innerHash shared.expansions } }
