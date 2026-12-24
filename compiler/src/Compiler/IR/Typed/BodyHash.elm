module Compiler.IR.Typed.BodyHash exposing
    ( Result, hashNodes, hashNode, hashType, globalName
    , Aliases, noAliases, Program, Definition, hashDefinition
    )

{-| The normalised body hash of every definition the monomorphizer reads
(`names.monoKeys`, NAME\_002): part K1 of the monomorphization keys
experiment.

A definition's hash is a complete structural hash of its node in the graph
after the pre-mono passes, the graph monomorphization consumes. Complete means
every field that translation can read is folded in, at any size and depth: the
hash is `Compiler.Core.StableHash`'s two-lane `Wide` form, folded node by node,
never `Hash.hashed` or `FNV.hash`, which stop after 256 items and differ between
hosts. Portable means it uses only that hash, so the JavaScript and native
compilers agree.

Normalised means no run-wide number reaches it. Inside one definition:

  - every type-variable id (`MVarId`, in `TVar`, a record's extension and an
    alias's arguments) is written as the ordinal of its first occurrence;
  - every source-lambda id (`SrcLambdaId`) likewise, in its own numbering;
  - every arrow id (`ArrowId`, and a `SolverRoot` index) likewise, each in its
    own numbering;
  - a global is written by its canonical name, never by an index.

So two definitions get one hash exactly when their nodes are equal up to a
renaming of those ids that keeps which occurrences share an id. Ids shared with
other definitions (the solver roots of one module, retained by inliner copies)
are renamed per definition: the hash says whether this body can be translated
the same, given the same facts about the ids, which the read set of a future
cache has to cover; it does not say that those facts are equal.

Fresh local names are not normalised here: with `names.monoKeys` on, the
pre-mono passes number their `_eta<n>`, `_kv<n>` and `_pi<n>` binders per
definition (`Compiler.PreMono.EtaExpand.runWith` and friends), so they are
already local.

Source positions are left out: no region, and no `Located` position of a
parameter or field name, reaches the hash. A position never reaches what
monomorphization and code generation emit for the native and JVM back ends:
the regions the monomorphized nodes carry (`MonoVarGlobal`, `MonoCall`, kernel
call sites and the rest) are only passed along, `Debug.todo` and `Debug.log`
take only their message (`Compiler.GenerateMlir.Expr`), Elm has no run-time
match failure, every MLIR op has an unknown location, and the passes that
compare expressions (`Compiler.MonoOpt.Cse`, `CafHoist`, `CafDedupe`) zero the
regions first. Positions reach only compile-time error messages, the
inliner's report and the JavaScript back end, whose output is not cached. So a
body moved by an edit above it in its module keeps its hash (step N7 of
plans/incremental-front-end-01-stable-names.md); the test
`Compiler.GenerateMlir.PositionFreeMlirTest` fails if a position ever reaches
MLIR. The `tvar` solver points of `Meta` and `TailDef` are left out too: they
are points of the home module's type-checker store, absent from a decoded
graph, and monomorphization does not read them. So is the dependency set of a
definition or a cycle: a module read from its cache file has none
(`TOpt.nodeDecoderS`), and monomorphization does not read it either. The same
holds of the home and the optional name of a `VarDebug`.

On request (`hashNodes True`, for the dump only) the same walk also folds every
position it passes into a separate _position hash_, a diagnostic that tells an
edit that only moved a body from one that left it where it was.

An alias is hashed as the hash of its head (home, name and arguments) and the
hash of its expansion. The expansion is a function of the head in one run, as
long as it carries no arrow identity and no type variable: such an expansion's
hash is memoized by its head's hash across the whole graph (the large record
aliases recur in the type of nearly every node). An expansion can hold a type
variable that its arguments do not, one the type checker left open, so having
met no new variable in it is not enough: another definition may meet its first
there.

A `Cycle` is hashed as a whole. A `Link` is hashed as its target's name and
the hash of its target's node, following links, so a link changes when its
target does; a link chain longer than 8, or one that ends at no node, is
written as such and counted as a fallback.

@docs Result, hashNodes, hashNode, hashType, globalName


# With the annotations a translation reads

A body's own hash leaves two things out that a translation of the body reads:
which ids the body shares with the annotations of the globals it names, and the
super class of its type variables. `hashDefinition` has both.

@docs Aliases, noAliases, Program, Definition, hashDefinition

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


{-| The body hashes, by `globalName`; the position hashes of the nodes that are
not links, when asked for (empty otherwise); and how many links could not be
followed to a node (expected 0).
-}
type alias Result =
    { hashes : Dict String ( Int, Int )
    , positions : Dict String ( Int, Int )
    , fallbacks : Int
    }


{-| A global's name as the keys write it: `<author>/<project>/<Module>.<name>`.
-}
globalName : TOpt.Global -> String
globalName (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) =
    author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name


{-| Returns the body hash of every node of the graph, and with `withPositions`
the position hash of every node that is not a link (computed by the same walk;
the dump's diagnostic column).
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


{-| The hash so far and the per-definition id numberings.
-}
type Acc
    = Acc SH.Wide Ids


{-| The numberings, the alias memo, and the position hash: `positions` says
whether it is kept, `pos` is the hash of the positions passed so far. `classes`,
when given, is written at each type variable's first occurrence. `refs` and
`kernels` are the globals and kernels the expressions passed so far name.
-}
type alias Ids =
    { positions : Bool
    , pos : SH.Wide
    , mvars : Numbering
    , lambdas : Numbering
    , arrows : Numbering
    , roots : Numbering
    , slots : Int -- how many arrows with an identity were passed
    , varsMet : Int -- how many occurrences of type variables were passed
    , aliases : Aliases
    , classes : Maybe (TypeIds.MVarId -> Maybe Vars.SuperType)
    , refs : Dict String TOpt.Global
    , kernels : Dict ( String, String, String ) ()
    }


{-| What the definitions of one run share: the hashes of the alias expansions met
so far, by the hash of the alias's head, and those of the strings and the module
names, which are most of what a body is made of.
-}
type alias Aliases =
    { expansions : Dict ( Int, Int ) ( Int, Int )
    , strings : Kv String ( Int, Int )
    , homes : Kv ModuleName.Canonical ( Int, Int )
    }


{-| Nothing met yet.
-}
noAliases : Aliases
noAliases =
    { expansions = Dict.empty, strings = Kv.empty, homes = Kv.empty }


{-| No id numbered yet.
-}
freshIds : Bool -> Maybe (TypeIds.MVarId -> Maybe Vars.SuperType) -> Aliases -> Ids
freshIds withPositions classes aliases =
    { positions = withPositions, pos = SH.initW, mvars = emptyNumbering, lambdas = emptyNumbering, arrows = emptyNumbering, roots = emptyNumbering, slots = 0, varsMet = 0, aliases = aliases, classes = classes, refs = Dict.empty, kernels = Dict.empty }


{-| One numbering: the ordinals given so far, and the next one (kept apart
because `Dict.size` walks the whole dictionary).
-}
type alias Numbering =
    { map : Dict Int Int
    , next : Int
    }


emptyNumbering : Numbering
emptyNumbering =
    { map = Dict.empty, next = 0 }


word : Int -> Acc -> Acc
word n (Acc h ids) =
    Acc (SH.wordW n h) ids


int : Int -> Acc -> Acc
int n (Acc h ids) =
    Acc (SH.intW n h) ids


{-| A string is written as its own finished hash, computed once per run.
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


bool : Bool -> Acc -> Acc
bool b =
    word
        (if b then
            1

         else
            0
        )


list : (a -> Acc -> Acc) -> List a -> Acc -> Acc
list f xs acc =
    List.foldl f (word (List.length xs) acc) xs


maybe : (a -> Acc -> Acc) -> Maybe a -> Acc -> Acc
maybe f m acc =
    case m of
        Nothing ->
            word 0 acc

        Just x ->
            f x (word 1 acc)


{-| Writes the ordinal of `id` in one of the numberings, assigning the next one
on its first occurrence.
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


srcLambda : Maybe TypeIds.SrcLambdaId -> Acc -> Acc
srcLambda m =
    maybe (\id -> ordinal .lambdas (\t ids -> { ids | lambdas = t }) (Id.toComparable id)) m


arrowSlot : TypeIds.ArrowSlot -> Acc -> Acc
arrowSlot slot acc =
    case slot of
        TypeIds.NoArrow ->
            word 0 acc

        TypeIds.SolverRoot i ->
            ordinal .roots (\t ids -> { ids | roots = t }) i (word 1 (countSlot acc))

        TypeIds.Arrow a ->
            ordinal .arrows (\t ids -> { ids | arrows = t }) (Id.toComparable a) (word 2 (countSlot acc))


accIds : Acc -> Ids
accIds (Acc _ ids) =
    ids


accHash : Acc -> SH.Wide
accHash (Acc h _) =
    h


countSlot : Acc -> Acc
countSlot (Acc h ids) =
    Acc h { ids | slots = ids.slots + 1 }


{-| A source position: left out of the body hash; folded into the position
hash when it is kept.
-}
region : A.Region -> Acc -> Acc
region (A.Region (A.Position r1 c1) (A.Position r2 c2)) ((Acc h ids) as acc) =
    if ids.positions then
        Acc h { ids | pos = ids.pos |> SH.intW r1 |> SH.intW c1 |> SH.intW r2 |> SH.intW c2 }

    else
        acc


located : (a -> Acc -> Acc) -> A.Located a -> Acc -> Acc
located f (A.At r x) acc =
    f x (region r acc)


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


global : TOpt.Global -> Acc -> Acc
global (TOpt.Global home name) acc =
    acc |> canonical home |> str name


{-| A global an expression refers to: written like any other, and noted.
-}
reference : TOpt.Global -> Acc -> Acc
reference g acc =
    case global g acc of
        Acc h ids ->
            Acc h { ids | refs = Dict.insert (globalName g) g ids.refs }


{-| Notes a kernel an expression refers to; its name is written by the caller.
-}
kernel : ( String, String, String ) -> Acc -> Acc
kernel k (Acc h ids) =
    Acc h { ids | kernels = Dict.insert k () ids.kernels }


index : Index.ZeroBased -> Acc -> Acc
index i =
    int (Index.toMachine i)


{-| Returns the body hash of one node, a `Link` written as its target's name
only (`hashNodes` adds the target's hash).
-}
hashNode : TOpt.Node TypeIds.MVarId -> ( Int, Int )
hashNode node =
    Tuple.first (Tuple.first (hashNodeWith False noAliases node))


{-| Returns the hash of a type alone, its type variables and arrows by the
order of their first occurrence in it.
-}
hashType : Can.Type TypeIds.MVarId -> ( Int, Int )
hashType t =
    case tipe t (Acc SH.initW (freshIds False Nothing noAliases)) of
        Acc h _ ->
            SH.finishW h


{-| Returns the body hash and the position hash (that of no position unless
`withPositions`) of one node, and the alias memo grown by it.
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


{-| What `hashDefinition` looks up: a global's node, its annotation, and the
super class the type checker gave a type variable.
-}
type alias Program =
    { node : TOpt.Global -> Maybe (TOpt.Node TypeIds.MVarId)
    , annotation : TOpt.Global -> Maybe (Can.Annotation TypeIds.MVarId)
    , classOf : TypeIds.MVarId -> Maybe Vars.SuperType
    }


{-| A definition as a translation reads it.

`hash` covers its node, links followed; its annotation, or those of every
member when it is a recursive group; the annotation of every global its body
refers to, in the order of their names; and the super class of every type
variable in them. All share one numbering of ids, so the hash also says which
ids the body and the annotations share.

`extras` holds, for each further global `hashDefinition` was given, the hash of
its annotation in the same numbering. `refs` are the globals the body refers
to and the definition itself, by name; `nodes` the names of the definition and
of the nodes its links lead to; `kernels` the kernels the body refers to.
`vars` and `lambdas` are the ids that occur in all of these.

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


{-| Returns the definition of `g` in a program, with the annotations of the
globals `extras` hashed after it, and the alias memo grown by it. A global with
no node gives the hash of its annotation alone.
-}
hashDefinition : Program -> List TOpt.Global -> TOpt.Global -> Aliases -> ( Definition, Aliases )
hashDefinition program extras g aliases =
    let
        annotationW : TOpt.Global -> Acc -> Acc
        annotationW of_ acc =
            maybe (\(Can.Forall vars t) a -> a |> list str (Dict.keys vars) |> tipe t) (program.annotation of_) (global of_ acc)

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
                        |> List.foldl (\n -> annotationW (TOpt.Global home n)) (nodeW node acc)
                    )

                Just node ->
                    ( names1, nodeW node acc )

        ( nodes, bodyAcc ) =
            nodeAt 8 g [] (annotationW g (Acc SH.initW (freshIds False (Just program.classOf) aliases)))

        refs : Dict String TOpt.Global
        refs =
            Dict.insert (globalName g) g (accIds bodyAcc).refs

        (Acc h ids) =
            Dict.foldl (\_ r acc -> annotationW r acc) bodyAcc refs

        ( extraHashes, idsAll ) =
            List.foldl
                (\x ( done, is ) ->
                    case annotationW x (Acc SH.initW is) of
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


{-| The name a let-style definition binds.
-}
defName : TOpt.Def TypeIds.MVarId -> String
defName d =
    case d of
        TOpt.Def _ n _ _ ->
            n

        TOpt.TailDef _ n _ _ _ _ ->
            n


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


meta : TOpt.Meta TypeIds.MVarId -> Acc -> Acc
meta m =
    tipe m.tipe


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

        TOpt.Let d body m ->
            acc |> word 20 |> def d |> expr body |> meta m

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


def : TOpt.Def TypeIds.MVarId -> Acc -> Acc
def d acc =
    case d of
        TOpt.Def r n e t ->
            acc |> word 1 |> region r |> str n |> expr e |> tipe t

        TOpt.TailDef r n params body t _ ->
            acc |> word 2 |> region r |> str n |> list (\( pn, pt ) a -> a |> located str pn |> tipe pt) params |> expr body |> tipe t


destructor : TOpt.Destructor TypeIds.MVarId -> Acc -> Acc
destructor (TOpt.Destructor n path m) acc =
    acc |> str n |> pathW path |> meta m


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


dtPath : DPath.Path -> Acc -> Acc
dtPath path acc =
    case path of
        DPath.Index i hint rest ->
            acc |> word 1 |> index i |> dtHintW hint |> dtPath rest

        DPath.Unbox rest ->
            acc |> word 2 |> dtPath rest

        DPath.Empty ->
            word 3 acc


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


nonempty : (a -> Acc -> Acc) -> NE.Nonempty a -> Acc -> Acc
nonempty f (NE.Nonempty x xs) =
    list f (x :: xs)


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


withExpansion : ( Int, Int ) -> ( Int, Int ) -> Ids -> Ids
withExpansion head innerHash ids =
    let
        shared : Aliases
        shared =
            ids.aliases
    in
    { ids | aliases = { shared | expansions = Dict.insert head innerHash shared.expansions } }
