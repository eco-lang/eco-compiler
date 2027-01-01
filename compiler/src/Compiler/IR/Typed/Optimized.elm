module Compiler.IR.Typed.Optimized exposing
    ( Expr(..), Global(..), Annotations, AnnotationsByGlobal, SchemeRootsByGlobal, Meta
    , Def(..), Grouping(..), Destructor(..), Path(..)
    , ContainerHint(..)
    , Decider(..), Choice(..)
    , GlobalGraph(..), LocalGraph(..), LocalGraphData, Node(..), Main(..)
    , emptyGlobalGraph
    , compareGlobal, toComparableGlobal, toKernelGlobal
    , typeOf, metaOf, tvarOf
    , globalGraphEncoder, globalGraphDecoder, localGraphEncoder, localGraphDecoder
    , globalGraphDecoderWith, localGraphDecoderWith
    , typedGraphFormatVersion, formatVersionDecoder
    , Deferred, deferList, nodeEncoderD, nodeDecoderS, globalEncoderS
    , collectStringsFromNode, collectStringsFromGlobal, collectStringsFromFreeVars
    )

{-| Monomorphization, which native and JVM output need, specializes each
polymorphic definition at the types it is used at, and for that it needs the
type of every expression after local optimization. This module is that program
representation: a counterpart of `Compiler.IR.Optimized` with a type on every
expression, together with the binary format in which it is kept between builds.

Every expression carries a _meta_ as the last argument of its constructor: its
canonical type and, where one was recorded, the solver variable the type
checker gave it. The parameter `id` of `Expr id` and the other types is how
type variables are named inside `Can.Type id`. The optimizer produces them
named by `Name`; a graph decoded for id assignment has them as
`Compiler.IR.Typed.SharedType.Var`, and `Compiler.PreMono.AssignMVarIds` renumbers
them. Only the `Name` form can be encoded.

The definitions of one module form a `LocalGraph`, and the graphs of many
modules merged together form a `GlobalGraph`. Both map a `Global`, a module and
a name, to a `Node`. Alongside the nodes they keep type schemes and _scheme
roots_. The scheme roots of a definition map type variables of its scheme to the
solver root each had and the super constraint recorded there.

Most of the file is the binary format. An encoding of either graph is a
format-version byte, a string table, a type table and then the body, in which
every string is an index into the string table and every type an id in the
type table (see `Compiler.Core.StringTable` and `Compiler.IR.Typed.TypeTable`). A
version byte other than the current one fails the whole decode. Both tables
precede the body, so the body is prepared first, as a `Deferred` part: preparing
it interns every type it writes and keeps the id (see `exprEncoderD`). The
`collectStringsFrom*` walkers must give the string table every string the body
writes, because `StringTable.string` crashes on a string that is not in the
table.

Decoding does not give back everything that was encoded from. A decoded graph
has no `main`, empty field counts, empty `typeIds`, empty dependency sets on its
nodes, no solver variable in any meta and no lambda id on any `Function` or
`TrackedFunction`. In its types, an arrow slot that is not a solver root is read
back as `NoArrow` (`Can.arrowSlotToInt`). A `VarDebug` decodes with home `Debug`
of `elm/core` and no optional name. The scheme roots and the solver variable of a
`TailDef` are kept.


# Core Types

@docs Expr, Global, Annotations, AnnotationsByGlobal, SchemeRootsByGlobal, Meta


# Definitions and Destructuring

@docs Def, Grouping, Destructor, Path


# Container Hints

@docs ContainerHint


# Pattern Matching

@docs Decider, Choice


# Dependency Graphs

@docs GlobalGraph, LocalGraph, LocalGraphData, Node, Main


# Graph Operations

@docs emptyGlobalGraph


# Global Reference Utilities

@docs compareGlobal, toComparableGlobal, toKernelGlobal


# Type Extraction

@docs typeOf, metaOf, tvarOf


# Serialization

@docs globalGraphEncoder, globalGraphDecoder, localGraphEncoder, localGraphDecoder
@docs globalGraphDecoderWith, localGraphDecoderWith
@docs typedGraphFormatVersion, formatVersionDecoder


# Parts of the encoding, for `Compiler.IR.Typed.ModuleFile`

@docs Deferred, deferList, nodeEncoderD, nodeDecoderS, globalEncoderS
@docs collectStringsFromNode, collectStringsFromGlobal, collectStringsFromFreeVars

-}

import Bytes
import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.StringTable as StringTable exposing (StringTable)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DT
import Compiler.IR.DecisionTree.TypedPath as DT
import Compiler.IR.Source.Shader as Shader
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeTable as TypeTable exposing (TypeTable)
import Compiler.IR.Typed.TypeVars as Vars
import Data.Map
import Data.NonEmptyList as NE
import Data.Set exposing (EverySet)
import Dict exposing (Dict)
import Set exposing (Set)
import Utils.Bytes.Decode as BD
import Utils.Bytes.Encode as BE



-- ====== TYPE ALIASES ======


{-| The type schemes of one module's top-level names, constructors included,
keyed by bare name.
-}
type alias Annotations id =
    Dict Name (Can.Annotation id)


{-| The type schemes of names of many modules, constructors included, keyed by
`Global` so that equal names in different modules stay apart.
-}
type alias AnnotationsByGlobal id =
    Data.Map.Dict String Global (Can.Annotation id)


{-| The scheme roots of the definitions of many modules, keyed by `Global`.

For each definition, the inner map takes type-variable names of its scheme to
the solver root and super constraint recorded for each. A name can be missing. A
root is a point of its home module's solver store and means nothing outside it.

-}
type alias SchemeRootsByGlobal =
    Data.Map.Dict String Global (Dict Name Vars.RootedVar)



-- ====== META ======


{-| The type information on one expression: its canonical type, and the solver
variable the type checker recorded for it.

`tvar` is a point of the home module's solver store and means nothing outside
it. It is `Nothing` where none was recorded, and on every expression of a
decoded graph.

-}
type alias Meta id =
    { tipe : Can.Type id
    , tvar : Maybe Vars.Variable
    }



-- ====== EXPRESSIONS ======


{-| An expression after local optimization, with its `Meta` as the last
argument of every constructor.

Several constructors come in a plain and a tracked form, the tracked one
keeping source regions the plain one drops: `VarLocal` and `TrackedVarLocal`,
`Function` and `TrackedFunction` (whose parameter names are located), and
`Record` and `TrackedRecord` (whose field names are located).

`Bool`, `Chr`, `Str`, `Int` and `Float` are literals. `Chr` and `Str` hold the
literal's text in escaped form. `Int` holds an integer literal's `Int` and, where
that does not say everything about the literal, a `Can.WideInt`.

`VarLocal` refers to a local variable. `VarGlobal` refers to a global, such as a
top-level definition. A constructor of a type whose constructors all take no
arguments is a `VarEnum`, carrying its index, except that `True` and `False` of
`Basics` are `Bool` literals. The constructor of a type with one constructor of
one argument is a `VarBox`, and any other constructor is a `VarGlobal`.

`VarCycle` refers to a zero-argument definition of the top-level recursive group
it is used in. `VarDebug` is a use of a `Debug` function: its name, the module it
is used in, and an optional name. `VarKernel` names a kernel value by its prefix,
its kernel module and its name.

`List` holds the elements of a list literal. `Call` applies a function to one or
more arguments.

`Function` carries an optional lambda id, the parameters with their types, and
the body; the lambda id is not encoded, so it is `Nothing` after decoding.

`TailCall` is a call of the enclosing `TailDef` from tail position, pairing each
parameter name with its new argument. `If` is a list of condition and branch
pairs followed by the final `else` branch.

`Let` binds one definition in its body, and its `Grouping` says whether that
definition belongs with the next one. `Destruct` binds one name to a part of a
value.

`Case` is a compiled `case`: a label name, the name of the variable inspected,
the decision tree, and the jump list, the branch bodies the tree reaches through
`Jump`, each with the index a `Jump` names. A branch body can also sit in the
tree itself, as `Inline`.

`Accessor` is a field accessor used as a function, as in `.name`, and `Access`
reads a field of a record. `Record` builds a record, and `Update` copies one with
the given fields replaced. `Unit` is the value `()`. `Tuple` has a third element
only for a triple. `Shader` carries the GLSL source and the names of its
attributes and uniforms.

-}
type Expr id
    = Bool A.Region Bool (Meta id)
    | Chr A.Region String (Meta id)
    | Str A.Region String (Meta id)
    | Int A.Region Int (Maybe Can.WideInt) (Meta id)
    | Float A.Region Float (Meta id)
    | VarLocal Name (Meta id)
    | TrackedVarLocal A.Region Name (Meta id)
    | VarGlobal A.Region Global (Meta id)
    | VarEnum A.Region Global Index.ZeroBased (Meta id)
    | VarBox A.Region Global (Meta id)
    | VarCycle A.Region ModuleName.Canonical Name (Meta id)
    | VarDebug A.Region Name ModuleName.Canonical (Maybe Name) (Meta id)
    | VarKernel A.Region Name Name Name (Meta id)
    | List A.Region (List (Expr id)) (Meta id)
    | Function (Maybe TypeIds.SrcLambdaId) (List ( Name, Can.Type id )) (Expr id) (Meta id)
    | TrackedFunction (Maybe TypeIds.SrcLambdaId) (List ( A.Located Name, Can.Type id )) (Expr id) (Meta id)
    | Call A.Region (Expr id) (List (Expr id)) (Meta id)
    | TailCall Name (List ( Name, Expr id )) (Meta id)
    | If (List ( Expr id, Expr id )) (Expr id) (Meta id)
    | Let Grouping (Def id) (Expr id) (Meta id)
    | Destruct (Destructor id) (Expr id) (Meta id)
    | Case Name Name (Decider (Choice id)) (List ( Int, Expr id )) (Meta id)
    | Accessor A.Region Name (Meta id)
    | Access (Expr id) A.Region Name (Meta id)
    | Update A.Region (Expr id) (Data.Map.Dict String (A.Located Name) (Expr id)) (Meta id)
    | Record (Dict Name (Expr id)) (Meta id)
    | TrackedRecord A.Region (Data.Map.Dict String (A.Located Name) (Expr id)) (Meta id)
    | Unit (Meta id)
    | Tuple A.Region (Expr id) (Expr id) (Maybe (Expr id)) (Meta id)
    | Shader Shader.Source (EverySet String Name) (EverySet String Name) (Meta id)


{-| Returns the canonical type of an expression.
-}
typeOf : Expr id -> Can.Type id
typeOf expr =
    (metaOf expr).tipe


{-| Returns the `Meta` of an expression.
-}
metaOf : Expr id -> Meta id
metaOf expr =
    case expr of
        Bool _ _ meta ->
            meta

        Chr _ _ meta ->
            meta

        Str _ _ meta ->
            meta

        Int _ _ _ meta ->
            meta

        Float _ _ meta ->
            meta

        VarLocal _ meta ->
            meta

        TrackedVarLocal _ _ meta ->
            meta

        VarGlobal _ _ meta ->
            meta

        VarEnum _ _ _ meta ->
            meta

        VarBox _ _ meta ->
            meta

        VarCycle _ _ _ meta ->
            meta

        VarDebug _ _ _ _ meta ->
            meta

        VarKernel _ _ _ _ meta ->
            meta

        List _ _ meta ->
            meta

        Function _ _ _ meta ->
            meta

        TrackedFunction _ _ _ meta ->
            meta

        Call _ _ _ meta ->
            meta

        TailCall _ _ meta ->
            meta

        If _ _ meta ->
            meta

        Let _ _ _ meta ->
            meta

        Destruct _ _ meta ->
            meta

        Case _ _ _ _ meta ->
            meta

        Accessor _ _ meta ->
            meta

        Access _ _ _ meta ->
            meta

        Update _ _ _ meta ->
            meta

        Record _ meta ->
            meta

        TrackedRecord _ _ meta ->
            meta

        Unit meta ->
            meta

        Tuple _ _ _ _ meta ->
            meta

        Shader _ _ _ meta ->
            meta


{-| Returns the solver variable recorded for an expression, if any.
-}
tvarOf : Expr id -> Maybe Vars.Variable
tvarOf expr =
    (metaOf expr).tvar


{-| A home module and a name, by which a graph refers to a definition, a
constructor or another of its entries. The name need not occur in the source:
`toKernelGlobal` uses `$`.
-}
type Global
    = Global ModuleName.Canonical Name


{-| Returns the order of two globals: by name, and where the names are equal by
home module, as `ModuleName.compareCanonical` orders them.

This is not the order of the strings `toComparableGlobal` makes, which begin
with the home module.

-}
compareGlobal : Global -> Global -> Order
compareGlobal (Global home1 name1) (Global home2 name2) =
    case compare name1 name2 of
        LT ->
            LT

        EQ ->
            ModuleName.compareCanonical home1 home2

        GT ->
            GT


{-| Returns a global as one string, the home module as
`ModuleName.toComparableCanonical` writes it, a dot, and the name. The node
tables of both graphs are keyed by it.
-}
toComparableGlobal : Global -> String
toComparableGlobal (Global home name) =
    ModuleName.toComparableCanonical home ++ "." ++ name


{-| Returns the global standing for the kernel module `shortName`: that module
of the `elm/kernel` package, with the name `$`.
-}
toKernelGlobal : Name.Name -> Global
toKernelGlobal shortName =
    Global (ModuleName.Canonical Pkg.kernel shortName) Name.dollar



-- ====== DEFINITIONS ======


{-| A definition bound by a `let`, or a function of a top-level recursive group.

`Def` carries its region, name, body and the type of the definition.

`TailDef` is a function that calls itself from tail position. It carries its
region, name, its parameters with their types, its body, the type of the whole
definition (not its result type), and the solver variable recorded for it,
which, unlike the one in a `Meta`, is encoded.

-}
type Def id
    = Def A.Region Name (Expr id) (Can.Type id)
    | TailDef A.Region Name (List ( A.Located Name, Can.Type id )) (Expr id) (Can.Type id) (Maybe Vars.Variable)


{-| Says whether the definition of a `Let` belongs with that of the next `Let`.

Local functions that call one another are bound by `Let`s inside one another, so an
outer one names inner ones that are not in scope there. Each `Let` of such a group
is `WithNext`, except the innermost: its body is the `Let` of another function of
the group. Every other `Let` is `Alone`, also that of a function that only calls
itself.

-}
type Grouping
    = Alone
    | WithNext


{-| One binding made by a destructuring pattern: the name bound, the path to the
part of the value it is bound to, and the meta of that part.
-}
type Destructor id
    = Destructor Name Path (Meta id)


{-| The kind of container an `Index` path step projects from, which tells code
generation how the container is laid out: a list cell, a 2-tuple, a 3-tuple,
or a value built by a constructor, named by `HintCustom`.
-}
type ContainerHint
    = HintList
    | HintTuple2
    | HintTuple3
    | HintCustom Name


{-| Where a destructured part sits inside the value being destructured.

A path is read inside out: `Root` names the variable holding the whole value,
and each other step takes a part of the value its inner path reaches. `Index`
takes the element at an index of a container of the kind its hint names,
`Field` a record field, and `Unbox` the argument of a constructor of a type with
one constructor of one argument.

-}
type Path
    = Index Index.ZeroBased ContainerHint Path
    | Field Name Path
    | Unbox Path
    | Root Name



-- ====== BRANCHING ======


{-| The decision tree of a compiled `case`, with a value of type `a` at each
leaf.

`Chain` runs one or more tests, each at a path into the inspected value, and
continues with its first tree if all pass and its second otherwise. `FanOut`
picks the edge whose test the value at one path passes, or the fallback tree;
it has at least one edge, and its edge tests are `DT.FanTest`s. The paths and
tests are those of `Compiler.IR.DecisionTree.TypedPath` and
`Compiler.IR.DecisionTree.Test`.

-}
type Decider a
    = Leaf a
    | Chain (NE.Nonempty ( DT.Path, DT.Test )) (Decider a) (Decider a)
    | FanOut DT.Path (NE.Nonempty ( DT.FanTest, Decider a )) (Decider a)


{-| What a leaf of a decision tree leads to: a branch body placed in the tree
itself, or a jump to the body of the `Case`'s jump list with the given index.
-}
type Choice id
    = Inline (Expr id)
    | Jump Int



-- ====== OBJECT GRAPH ======


{-| The merged graph of many modules: their nodes, their record field counts,
their type schemes and their scheme roots.

The field counts are always empty: typed local optimization counts no field
uses (the JavaScript backend reads the erased graph's), and they are not
encoded.

-}
type GlobalGraph id
    = GlobalGraph (Data.Map.Dict String Global (Node id)) (Dict Name Int) (AnnotationsByGlobal id) SchemeRootsByGlobal


{-| The contents of one module's graph.

`main` is `Nothing` for a module with no `main` and in every decoded graph.
`fields` is always empty, as `GlobalGraph` says of its field counts.
`schemeRoots` is keyed by definition name. `typeIds` holds the types
`Compiler.Type.SolverRoots.stampAndInternNodes` interned, and the encoder's type
table is built on it. It is empty until `Compiler.Compile` sets it, and in a
decoded graph; it is not encoded itself.

-}
type alias LocalGraphData id =
    { main : Maybe (Main id)
    , nodes : Data.Map.Dict String Global (Node id)
    , fields : Dict Name Int
    , annotations : Annotations id
    , schemeRoots : Dict Name (Dict Name Vars.RootedVar)
    , typeIds : TypeIntern.TypeIds
    }


{-| The graph of one module's top-level definitions.
-}
type LocalGraph id
    = LocalGraph (LocalGraphData id)


{-| The kind of `main` a module defines.

`Static` is a `main` whose type, with aliases expanded, is a `VirtualDom` node.

`Dynamic` is a program, carrying its message type and then its flags type. No
decoder for the flags is kept here.

-}
type Main id
    = Static
    | Dynamic (Can.Type id) (Can.Type id)


{-| What a graph holds under one global.

`Define` and `TrackedDefine` hold an expression, the set of globals recorded as
its dependencies, and its meta. A top-level definition outside a recursive group
is a `TrackedDefine`, which also keeps the definition's region. The constructor
function of a record alias is a `Define`.

`Enum` is a constructor of a type whose constructors all take no arguments, and
`Box` the constructor of a type with one constructor of one argument. `Ctor` is
any other constructor of a custom type, carrying its index in the type's
declaration, its number of arguments and its type.

`Cycle` is a recursive group of top-level definitions, held under a name made
from the name of one member. It carries the members' names, the zero-argument
definitions as name and body, the functions as `Def`s, and the group's
dependencies. Each member's own name holds a `Link` to it.

`Manager` stands for an effect module's manager, and carries nothing. `Link` also
points such a module's `command` or `subscription`, or both, at this node.

`PortIncoming` and `PortOutgoing` carry only the port's meta, with no decoder or
encoder for its payload.

Dependency sets are not encoded, so they are empty in a decoded graph.

-}
type Node id
    = Define (Expr id) (EverySet String Global) (Meta id)
    | TrackedDefine A.Region (Expr id) (EverySet String Global) (Meta id)
    | Ctor Index.ZeroBased Int (Can.Type id)
    | Enum Index.ZeroBased (Can.Type id)
    | Box (Can.Type id)
    | Link Global
    | Cycle (List Name) (List ( Name, Expr id )) (List (Def id)) (EverySet String Global)
    | Manager
    | PortIncoming (Meta id)
    | PortOutgoing (Meta id)



-- ====== GRAPHS ======


{-| A global graph with no modules in it.
-}
emptyGlobalGraph : GlobalGraph id
emptyGlobalGraph =
    GlobalGraph Data.Map.empty Dict.empty Data.Map.empty Data.Map.empty



-- ====== ENCODERS and DECODERS ======


{-| Produces an encoder for a global graph: the format-version byte, the string
table, the type table, then the nodes, type schemes and scheme roots. The
field counts are not written.
-}
globalGraphEncoder : GlobalGraph Name -> Bytes.Encode.Encoder
globalGraphEncoder ((GlobalGraph nodes _ annotations allSchemeRoots) as graph) =
    let
        ( dNodes, tb1 ) =
            deferList (keyedD globalEncoderS nodeEncoderD) (Data.Map.toList nodes) TypeTable.empty

        ( dAnnotations, tb2 ) =
            deferList (keyedD globalEncoderS annotationEncoderD) (Data.Map.toList annotations) tb1

        st : StringTable
        st =
            StringTable.build (StringTable.collected (TypeTable.collectStrings tb2 (collectStringsFromGlobalGraph graph StringTable.collectAll)))

        tt : TypeTable
        tt =
            TypeTable.freeze tb2
    in
    Bytes.Encode.sequence
        [ Bytes.Encode.unsignedInt8 typedGraphFormatVersion
        , StringTable.tableEncoder st
        , TypeTable.encoder st tt
        , writeList st tt (List.reverse dNodes)
        , writeList st tt (List.reverse dAnnotations)
        , globalSchemeRootsEncoderS st allSchemeRoots
        ]


{-| A decoder for a global graph as `globalGraphEncoder` writes it. It fails on
any format-version byte but the current one. The module docstring says what the
decoded graph lacks.
-}
globalGraphDecoder : Bytes.Decode.Decoder (GlobalGraph Name)
globalGraphDecoder =
    globalGraphDecoderWith TypeTable.decoder


{-| `globalGraphDecoder` with the type table read by `tableDecoder`, which decides what
the variables of the decoded graph are: `TypeTable.sharedDecoder` gives the graph
that id assignment takes.
-}
globalGraphDecoderWith : (StringTable -> Bytes.Decode.Decoder (TypeTable.Decoded id)) -> Bytes.Decode.Decoder (GlobalGraph id)
globalGraphDecoderWith tableDecoder =
    formatVersionDecoder
        |> Bytes.Decode.andThen
            (\() ->
                StringTable.tableDecoder
                    |> Bytes.Decode.andThen
                        (\st ->
                            tableDecoder st
                                |> Bytes.Decode.andThen
                                    (\tdt ->
                                        Bytes.Decode.map3
                                            (\nodes annotations allSchemeRoots ->
                                                GlobalGraph nodes Dict.empty annotations allSchemeRoots
                                            )
                                            (BD.assocListDict toComparableGlobal (globalDecoderS st) (nodeDecoderS st tdt))
                                            (BD.assocListDict toComparableGlobal (globalDecoderS st) (annotationDecoderT st tdt))
                                            (globalSchemeRootsDecoderS st)
                                    )
                        )
            )


{-| Produces an encoder for a local graph: the format-version byte, the string
table, the type table, then the nodes, type schemes and scheme roots. `main`
and the field counts are not written.
-}
localGraphEncoder : LocalGraph Name -> Bytes.Encode.Encoder
localGraphEncoder ((LocalGraph data) as graph) =
    let
        ( dNodes, tb1 ) =
            deferList (keyedD globalEncoderS nodeEncoderD) (Data.Map.toList data.nodes) (TypeTable.fromIds data.typeIds)

        ( dAnnotations, tb2 ) =
            deferList (keyedD StringTable.string annotationEncoderD) (Dict.toList data.annotations) tb1

        st : StringTable
        st =
            StringTable.build (StringTable.collected (TypeTable.collectStrings tb2 (collectStringsFromLocalGraph graph StringTable.collectAll)))

        tt : TypeTable
        tt =
            TypeTable.freeze tb2
    in
    Bytes.Encode.sequence
        [ Bytes.Encode.unsignedInt8 typedGraphFormatVersion
        , StringTable.tableEncoder st
        , TypeTable.encoder st tt
        , writeList st tt (List.reverse dNodes)
        , writeList st tt dAnnotations
        , schemeRootsEncoderS st data.schemeRoots
        ]


{-| A decoder for a local graph as `localGraphEncoder` writes it. It fails on
any format-version byte but the current one. The module docstring says what the
decoded graph lacks, `main` among it.
-}
localGraphDecoder : Bytes.Decode.Decoder (LocalGraph Name)
localGraphDecoder =
    localGraphDecoderWith TypeTable.decoder


{-| `localGraphDecoder` with the type table read by `tableDecoder`, which decides what
the variables of the decoded graph are: `TypeTable.sharedDecoder` gives the graph
that id assignment takes.
-}
localGraphDecoderWith : (StringTable -> Bytes.Decode.Decoder (TypeTable.Decoded id)) -> Bytes.Decode.Decoder (LocalGraph id)
localGraphDecoderWith tableDecoder =
    formatVersionDecoder
        |> Bytes.Decode.andThen
            (\() ->
                StringTable.tableDecoder
                    |> Bytes.Decode.andThen
                        (\st ->
                            tableDecoder st
                                |> Bytes.Decode.andThen
                                    (\tdt ->
                                        Bytes.Decode.map3
                                            (\nodes annotations schemeRoots ->
                                                LocalGraph
                                                    { main = Nothing
                                                    , nodes = nodes
                                                    , fields = Dict.empty
                                                    , annotations = annotations
                                                    , schemeRoots = schemeRoots
                                                    , typeIds = TypeIntern.emptyIds
                                                    }
                                            )
                                            (BD.assocListDict toComparableGlobal (globalDecoderS st) (nodeDecoderS st tdt))
                                            (BD.stdDict (StringTable.stringDec st) (annotationDecoderT st tdt))
                                            (schemeRootsDecoderS st)
                                    )
                        )
            )


{-| Produces an encoder for a global: its home module, then its name.
-}
globalEncoderS : StringTable -> Global -> Bytes.Encode.Encoder
globalEncoderS st (Global home name) =
    Bytes.Encode.sequence
        [ ModuleName.canonicalEncoderS st home
        , StringTable.string st name
        ]


{-| Produces a decoder for a global as `globalEncoderS` writes it.
-}
globalDecoderS : StringTable -> Bytes.Decode.Decoder Global
globalDecoderS st =
    Bytes.Decode.map2 Global
        (ModuleName.canonicalDecoderS st)
        (StringTable.stringDec st)


{-| Produces a decoder for a type scheme as `annotationEncoderD` writes it.
-}
annotationDecoderT : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder (Can.Annotation id)
annotationDecoderT st tdt =
    Bytes.Decode.map2 Can.Forall
        (Can.freeVarsDecoderS st)
        (TypeTable.refDecoder tdt)


{-| Produces a decoder for a meta, which reads its type and sets no solver
variable.
-}
metaDecoderS : TypeTable.Decoded id -> Bytes.Decode.Decoder (Meta id)
metaDecoderS tdt =
    Bytes.Decode.map (\t -> { tipe = t, tvar = Nothing }) (TypeTable.refDecoder tdt)


{-| Produces a decoder for a node as `nodeEncoderD` writes it, filling what was
not written with empty dependency sets. An unknown tag fails.
-}
nodeDecoderS : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder (Node id)
nodeDecoderS st tdt =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map2 (\expr meta -> Define expr Data.Set.empty meta)
                            (exprDecoderS st tdt)
                            (metaDecoderS tdt)

                    1 ->
                        Bytes.Decode.map3 (\region expr meta -> TrackedDefine region expr Data.Set.empty meta)
                            A.regionDecoderV
                            (exprDecoderS st tdt)
                            (metaDecoderS tdt)

                    3 ->
                        Bytes.Decode.map3 Ctor
                            Index.zeroBasedDecoderV
                            BD.uintV
                            (TypeTable.refDecoder tdt)

                    4 ->
                        Bytes.Decode.map2 Enum
                            Index.zeroBasedDecoderV
                            (TypeTable.refDecoder tdt)

                    5 ->
                        Bytes.Decode.map Box (TypeTable.refDecoder tdt)

                    6 ->
                        Bytes.Decode.map Link (globalDecoderS st)

                    7 ->
                        Bytes.Decode.map3 (\names values funcs -> Cycle names values funcs Data.Set.empty)
                            (BD.list (StringTable.stringDec st))
                            (BD.list (BD.jsonPair (StringTable.stringDec st) (exprDecoderS st tdt)))
                            (BD.list (defDecoderS st tdt))

                    8 ->
                        Bytes.Decode.succeed Manager

                    9 ->
                        Bytes.Decode.map PortIncoming (metaDecoderS tdt)

                    10 ->
                        Bytes.Decode.map PortOutgoing (metaDecoderS tdt)

                    _ ->
                        Bytes.Decode.fail
            )


{-| Produces a decoder for a located name with its type, as
`typedLocatedNameEncoderD` writes it.
-}
typedLocatedNameDecoderS : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder ( A.Located Name, Can.Type id )
typedLocatedNameDecoderS st tdt =
    Bytes.Decode.map2 Tuple.pair
        (A.locatedDecoder (StringTable.stringDec st))
        (TypeTable.refDecoder tdt)


{-| Produces a decoder for a name with its type, as `typedNameEncoderD` writes it.
-}
typedNameDecoderS : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder ( Name, Can.Type id )
typedNameDecoderS st tdt =
    Bytes.Decode.map2 Tuple.pair
        (StringTable.stringDec st)
        (TypeTable.refDecoder tdt)


{-| Produces a decoder for an expression as `exprEncoderD` writes it. A
`VarDebug` gets home `Debug` of `elm/core` and no optional name, and a
`Function` or `TrackedFunction` no lambda id. An unknown tag fails.
-}
exprDecoderS : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder (Expr id)
exprDecoderS st tdt =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map3 Bool
                            A.regionDecoderV
                            BD.bool
                            (metaDecoderS tdt)

                    1 ->
                        Bytes.Decode.map3 Chr
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    2 ->
                        Bytes.Decode.map3 Str
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    3 ->
                        Bytes.Decode.map4 Int
                            A.regionDecoderV
                            BD.int64
                            (BD.maybe Can.wideIntDecoder)
                            (metaDecoderS tdt)

                    4 ->
                        Bytes.Decode.map3 Float
                            A.regionDecoderV
                            BD.float
                            (metaDecoderS tdt)

                    5 ->
                        Bytes.Decode.map2 VarLocal
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    6 ->
                        Bytes.Decode.map3 TrackedVarLocal
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    7 ->
                        Bytes.Decode.map3 VarGlobal
                            A.regionDecoderV
                            (globalDecoderS st)
                            (metaDecoderS tdt)

                    8 ->
                        Bytes.Decode.map4 VarEnum
                            A.regionDecoderV
                            (globalDecoderS st)
                            Index.zeroBasedDecoderV
                            (metaDecoderS tdt)

                    9 ->
                        Bytes.Decode.map3 VarBox
                            A.regionDecoderV
                            (globalDecoderS st)
                            (metaDecoderS tdt)

                    10 ->
                        Bytes.Decode.map4 VarCycle
                            A.regionDecoderV
                            (ModuleName.canonicalDecoderS st)
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    11 ->
                        Bytes.Decode.map3
                            (\region name meta ->
                                VarDebug region name (ModuleName.Canonical Pkg.core Name.debug) Nothing meta
                            )
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    12 ->
                        Bytes.Decode.map5 VarKernel
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (StringTable.stringDec st)
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    13 ->
                        Bytes.Decode.map3 List
                            A.regionDecoderV
                            (BD.list (exprDecoderS st tdt))
                            (metaDecoderS tdt)

                    14 ->
                        Bytes.Decode.map3 (Function Nothing)
                            (BD.list (typedNameDecoderS st tdt))
                            (exprDecoderS st tdt)
                            (metaDecoderS tdt)

                    15 ->
                        Bytes.Decode.map3 (TrackedFunction Nothing)
                            (BD.list (typedLocatedNameDecoderS st tdt))
                            (exprDecoderS st tdt)
                            (metaDecoderS tdt)

                    16 ->
                        Bytes.Decode.map4 Call
                            A.regionDecoderV
                            (exprDecoderS st tdt)
                            (BD.list (exprDecoderS st tdt))
                            (metaDecoderS tdt)

                    17 ->
                        Bytes.Decode.map3 TailCall
                            (StringTable.stringDec st)
                            (BD.list (BD.jsonPair (StringTable.stringDec st) (exprDecoderS st tdt)))
                            (metaDecoderS tdt)

                    18 ->
                        Bytes.Decode.map3 If
                            (BD.list (BD.jsonPair (exprDecoderS st tdt) (exprDecoderS st tdt)))
                            (exprDecoderS st tdt)
                            (metaDecoderS tdt)

                    19 ->
                        Bytes.Decode.map4 Let
                            groupingDecoder
                            (defDecoderS st tdt)
                            (exprDecoderS st tdt)
                            (metaDecoderS tdt)

                    20 ->
                        Bytes.Decode.map3 Destruct
                            (destructorDecoderS st tdt)
                            (exprDecoderS st tdt)
                            (metaDecoderS tdt)

                    21 ->
                        Bytes.Decode.map5 Case
                            (StringTable.stringDec st)
                            (StringTable.stringDec st)
                            (deciderDecoderS st (choiceDecoderS st tdt))
                            (BD.list (BD.jsonPair BD.uintV (exprDecoderS st tdt)))
                            (metaDecoderS tdt)

                    22 ->
                        Bytes.Decode.map3 Accessor
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    23 ->
                        Bytes.Decode.map4 Access
                            (exprDecoderS st tdt)
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (metaDecoderS tdt)

                    24 ->
                        Bytes.Decode.map4 Update
                            A.regionDecoderV
                            (exprDecoderS st tdt)
                            (BD.assocListDict A.toValue (A.locatedDecoder (StringTable.stringDec st)) (exprDecoderS st tdt))
                            (metaDecoderS tdt)

                    25 ->
                        Bytes.Decode.map2 Record
                            (BD.stdDict (StringTable.stringDec st) (exprDecoderS st tdt))
                            (metaDecoderS tdt)

                    26 ->
                        Bytes.Decode.map3 TrackedRecord
                            A.regionDecoderV
                            (BD.assocListDict A.toValue (A.locatedDecoder (StringTable.stringDec st)) (exprDecoderS st tdt))
                            (metaDecoderS tdt)

                    27 ->
                        Bytes.Decode.map Unit (metaDecoderS tdt)

                    28 ->
                        Bytes.Decode.map5 Tuple
                            A.regionDecoderV
                            (exprDecoderS st tdt)
                            (exprDecoderS st tdt)
                            (BD.maybe (exprDecoderS st tdt))
                            (metaDecoderS tdt)

                    29 ->
                        Bytes.Decode.map4 Shader
                            (Shader.sourceDecoderS st)
                            (BD.everySet identity (StringTable.stringDec st))
                            (BD.everySet identity (StringTable.stringDec st))
                            (metaDecoderS tdt)

                    _ ->
                        Bytes.Decode.fail
            )


{-| Decodes the `Grouping` of a `Let`, written as whether it is `WithNext`.
-}
groupingDecoder : Bytes.Decode.Decoder Grouping
groupingDecoder =
    Bytes.Decode.map
        (\withNext ->
            if withNext then
                WithNext

            else
                Alone
        )
        BD.bool


{-| Produces a decoder for a definition as `defEncoderD` writes it. Any non-zero
byte before a `TailDef`'s solver variable is read as present.
-}
defDecoderS : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder (Def id)
defDecoderS st tdt =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map4 Def
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (exprDecoderS st tdt)
                            (TypeTable.refDecoder tdt)

                    1 ->
                        Bytes.Decode.map5 TailDef
                            A.regionDecoderV
                            (StringTable.stringDec st)
                            (BD.list (typedLocatedNameDecoderS st tdt))
                            (exprDecoderS st tdt)
                            (TypeTable.refDecoder tdt)
                            |> Bytes.Decode.andThen
                                (\tailDefFn ->
                                    Bytes.Decode.unsignedInt8
                                        |> Bytes.Decode.andThen
                                            (\tag ->
                                                case tag of
                                                    0 ->
                                                        Bytes.Decode.succeed (tailDefFn Nothing)

                                                    _ ->
                                                        Bytes.Decode.map (\n -> tailDefFn (Just (Vars.Pt n)))
                                                            (Bytes.Decode.signedInt32 Bytes.BE)
                                            )
                                )

                    _ ->
                        Bytes.Decode.fail
            )


{-| Produces a decoder for a destructor as `exprEncoderD` writes one in a
`Destruct`: its name, its path and its type.
-}
destructorDecoderS : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder (Destructor id)
destructorDecoderS st tdt =
    Bytes.Decode.map3 Destructor
        (StringTable.stringDec st)
        (pathDecoderS st)
        (metaDecoderS tdt)


{-| Produces a decoder for a decision tree as `deciderEncoderD` writes it,
reading each leaf with `decoder`.
-}
deciderDecoderS : StringTable -> Bytes.Decode.Decoder a -> Bytes.Decode.Decoder (Decider a)
deciderDecoderS st decoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map Leaf decoder

                    1 ->
                        Bytes.Decode.map3 Chain
                            (BD.nonempty (BD.jsonPair (DT.pathDecoderS st) (DT.testDecoderS st)))
                            (deciderDecoderS st decoder)
                            (deciderDecoderS st decoder)

                    2 ->
                        Bytes.Decode.map3 FanOut
                            (DT.pathDecoderS st)
                            (BD.nonempty (BD.jsonPair (DT.fanTestDecoderS st) (deciderDecoderS st decoder)))
                            (deciderDecoderS st decoder)

                    _ ->
                        Bytes.Decode.fail
            )


{-| Produces a decoder for a choice as `choiceEncoderD` writes it.
-}
choiceDecoderS : StringTable -> TypeTable.Decoded id -> Bytes.Decode.Decoder (Choice id)
choiceDecoderS st tdt =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map Inline (exprDecoderS st tdt)

                    1 ->
                        Bytes.Decode.map Jump BD.uintV

                    _ ->
                        Bytes.Decode.fail
            )


{-| Produces an encoder for a container hint: tags 0 to 2 for list, 2-tuple and
3-tuple, and tag 3 followed by the constructor name for `HintCustom`.
-}
containerHintEncoderS : StringTable -> ContainerHint -> Bytes.Encode.Encoder
containerHintEncoderS st hint =
    case hint of
        HintList ->
            Bytes.Encode.unsignedInt8 0

        HintTuple2 ->
            Bytes.Encode.unsignedInt8 1

        HintTuple3 ->
            Bytes.Encode.unsignedInt8 2

        HintCustom ctorName ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 3
                , StringTable.string st ctorName
                ]


{-| Produces a decoder for a container hint as `containerHintEncoderS` writes
it. Any tag above 2, not only 3, is read as `HintCustom` followed by a name.
-}
containerHintDecoderS : StringTable -> Bytes.Decode.Decoder ContainerHint
containerHintDecoderS st =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\n ->
                case n of
                    0 ->
                        Bytes.Decode.succeed HintList

                    1 ->
                        Bytes.Decode.succeed HintTuple2

                    2 ->
                        Bytes.Decode.succeed HintTuple3

                    _ ->
                        Bytes.Decode.map HintCustom (StringTable.stringDec st)
            )


{-| Produces an encoder for a destructuring path, outermost step first.
-}
pathEncoderS : StringTable -> Path -> Bytes.Encode.Encoder
pathEncoderS st path =
    case path of
        Index index hint subPath ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , Index.zeroBasedEncoderV index
                , containerHintEncoderS st hint
                , pathEncoderS st subPath
                ]

        Field field subPath ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , StringTable.string st field
                , pathEncoderS st subPath
                ]

        Unbox subPath ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , pathEncoderS st subPath
                ]

        Root name ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 3
                , StringTable.string st name
                ]


{-| Produces a decoder for a destructuring path as `pathEncoderS` writes it.
-}
pathDecoderS : StringTable -> Bytes.Decode.Decoder Path
pathDecoderS st =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map3 Index
                            Index.zeroBasedDecoderV
                            (containerHintDecoderS st)
                            (pathDecoderS st)

                    1 ->
                        Bytes.Decode.map2 Field
                            (StringTable.stringDec st)
                            (pathDecoderS st)

                    2 ->
                        Bytes.Decode.map Unbox (pathDecoderS st)

                    3 ->
                        Bytes.Decode.map Root (StringTable.stringDec st)

                    _ ->
                        Bytes.Decode.fail
            )



-- ====== DEFERRED BODY ENCODING ======


{-| A part of an encoding's body, waiting for the tables. The string table and
the type table are written ahead of the body, but neither is complete until
every type of the body has been interned, so each body encoder interns its
types first and returns one of these, which writes the bytes once both tables
exist. A type is written as its id in the type table.
-}
type alias Deferred =
    StringTable -> TypeTable -> Bytes.Encode.Encoder


{-| Prepares each of `xs` in order with `f`, threading the builder, and returns
the parts in the same order with the builder after the last.
-}
deferList : (a -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )) -> List a -> TypeTable.Builder -> ( List Deferred, TypeTable.Builder )
deferList f xs tb =
    let
        ( rev, tb1 ) =
            List.foldl
                (\x ( acc, b ) ->
                    let
                        ( d, b1 ) =
                            f x b
                    in
                    ( d :: acc, b1 )
                )
                ( [], tb )
                xs
    in
    ( List.reverse rev, tb1 )


{-| Writes prepared parts as `BE.list` writes a list: the count as an unsigned
32-bit number, then each part.
-}
writeList : StringTable -> TypeTable -> List Deferred -> Bytes.Encode.Encoder
writeList st tt ds =
    BE.list (\d -> d st tt) ds


{-| Prepares the encoding of a key-value pair: the key, written by `keyEncoder`
with the string table, then the value, prepared by `valueEncoder`.
-}
keyedD : (StringTable -> k -> Bytes.Encode.Encoder) -> (v -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )) -> ( k, v ) -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
keyedD keyEncoder valueEncoder ( key, value ) tb =
    let
        ( dValue, tb1 ) =
            valueEncoder value tb
    in
    ( \st tt -> Bytes.Encode.sequence [ keyEncoder st key, dValue st tt ], tb1 )


{-| Prepares a type scheme's encoding: its free variables, then its type as a
type-table reference.
-}
annotationEncoderD : Can.Annotation Name -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
annotationEncoderD (Can.Forall freeVars tipe) tb =
    let
        ( id, tb1 ) =
            TypeTable.intern tipe tb
    in
    ( \st tt ->
        Bytes.Encode.sequence
            [ Can.freeVarsEncoderS st freeVars
            , TypeTable.reference tt id
            ]
    , tb1
    )


{-| Prepares a node's encoding: a tag byte, then its fields without the
dependency set and the solver variable of its meta. Tag 2 is not used.
-}
nodeEncoderD : Node Name -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
nodeEncoderD node tb =
    case node of
        Define expr _ meta ->
            let
                ( dExpr, tb1 ) =
                    exprEncoderD expr tb

                ( id, tb2 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 0
                    , dExpr st tt
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        TrackedDefine region expr _ meta ->
            let
                ( dExpr, tb1 ) =
                    exprEncoderD expr tb

                ( id, tb2 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 1
                    , A.regionEncoderV region
                    , dExpr st tt
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        Ctor index arity tipe ->
            let
                ( id, tb1 ) =
                    TypeTable.intern tipe tb
            in
            ( \_ tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 3
                    , Index.zeroBasedEncoderV index
                    , BE.uintV arity
                    , TypeTable.reference tt id
                    ]
            , tb1
            )

        Enum index tipe ->
            let
                ( id, tb1 ) =
                    TypeTable.intern tipe tb
            in
            ( \_ tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 4
                    , Index.zeroBasedEncoderV index
                    , TypeTable.reference tt id
                    ]
            , tb1
            )

        Box tipe ->
            let
                ( id, tb1 ) =
                    TypeTable.intern tipe tb
            in
            ( \_ tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 5
                    , TypeTable.reference tt id
                    ]
            , tb1
            )

        Link linkedGlobal ->
            ( \st _ ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 6
                    , globalEncoderS st linkedGlobal
                    ]
            , tb
            )

        Cycle names values functions _ ->
            let
                ( dValues, tb1 ) =
                    deferList namedExprEncoderD values tb

                ( dFunctions, tb2 ) =
                    deferList defEncoderD functions tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 7
                    , BE.list (StringTable.string st) names
                    , writeList st tt dValues
                    , writeList st tt dFunctions
                    ]
            , tb2
            )

        Manager ->
            ( \_ _ -> Bytes.Encode.unsignedInt8 8, tb )

        PortIncoming meta ->
            let
                ( id, tb1 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb
            in
            ( \_ tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 9
                    , TypeTable.reference tt id
                    ]
            , tb1
            )

        PortOutgoing meta ->
            let
                ( id, tb1 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb
            in
            ( \_ tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 10
                    , TypeTable.reference tt id
                    ]
            , tb1
            )


{-| Prepares the encoding of a name paired with an expression: the name, then
the expression.
-}
namedExprEncoderD : ( Name, Expr Name ) -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
namedExprEncoderD ( name, expr ) tb =
    let
        ( dExpr, tb1 ) =
            exprEncoderD expr tb
    in
    ( \st tt ->
        Bytes.Encode.sequence
            [ StringTable.string st name
            , dExpr st tt
            ]
    , tb1
    )


{-| Prepares the encoding of a located name with its type. The region is
written in the fixed-width form of `A.locatedEncoder`, not the varint form of
`A.regionEncoderV`.
-}
typedLocatedNameEncoderD : ( A.Located Name, Can.Type Name ) -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
typedLocatedNameEncoderD ( locName, tipe ) tb =
    let
        ( id, tb1 ) =
            TypeTable.intern tipe tb
    in
    ( \st tt ->
        Bytes.Encode.sequence
            [ A.locatedEncoder (StringTable.string st) locName
            , TypeTable.reference tt id
            ]
    , tb1
    )


{-| Prepares the encoding of a name with its type.
-}
typedNameEncoderD : ( Name, Can.Type Name ) -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
typedNameEncoderD ( name, tipe ) tb =
    let
        ( id, tb1 ) =
            TypeTable.intern tipe tb
    in
    ( \st tt ->
        Bytes.Encode.sequence
            [ StringTable.string st name
            , TypeTable.reference tt id
            ]
    , tb1
    )


{-| Prepares an expression whose own encoding is its tag byte, then `fields`,
which need only the string table, then its type.
-}
leafExprD : Int -> (StringTable -> List Bytes.Encode.Encoder) -> Meta Name -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
leafExprD tag fields meta tb =
    let
        ( id, tb1 ) =
            TypeTable.internMeta meta.tvar meta.tipe tb
    in
    ( \st tt ->
        Bytes.Encode.sequence
            (Bytes.Encode.unsignedInt8 tag :: fields st ++ [ TypeTable.reference tt id ])
    , tb1
    )


{-| Prepares an expression's encoding: a tag byte, its fields, and its type
last. The solver variable of its meta and a lambda id are not written. An `Int`
is written as an exact 64-bit integer, not as a float, followed by its
`Can.WideInt`, if any. A `VarDebug`'s home and optional name are not written.

Types are interned in a fixed order, mostly children first and the
expression's own type last, but a `List` and a `TailCall` intern their own type
before their elements, and a `Call`, an `If` and a `Tuple` intern it after their
first parts (the function; the final branch; the first two elements). A field
list written in descending key order is interned in ascending order.

-}
exprEncoderD : Expr Name -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
exprEncoderD expr tb =
    case expr of
        Bool region value meta ->
            leafExprD 0 (\_ -> [ A.regionEncoderV region, BE.bool value ]) meta tb

        Chr region value meta ->
            leafExprD 1 (\st -> [ A.regionEncoderV region, StringTable.string st value ]) meta tb

        Str region value meta ->
            leafExprD 2 (\st -> [ A.regionEncoderV region, StringTable.string st value ]) meta tb

        Int region value wide meta ->
            leafExprD 3 (\_ -> [ A.regionEncoderV region, BE.int64 value, BE.maybe Can.wideIntEncoder wide ]) meta tb

        Float region value meta ->
            leafExprD 4 (\_ -> [ A.regionEncoderV region, BE.float value ]) meta tb

        VarLocal value meta ->
            leafExprD 5 (\st -> [ StringTable.string st value ]) meta tb

        TrackedVarLocal region value meta ->
            leafExprD 6 (\st -> [ A.regionEncoderV region, StringTable.string st value ]) meta tb

        VarGlobal region value meta ->
            leafExprD 7 (\st -> [ A.regionEncoderV region, globalEncoderS st value ]) meta tb

        VarEnum region global index meta ->
            leafExprD 8 (\st -> [ A.regionEncoderV region, globalEncoderS st global, Index.zeroBasedEncoderV index ]) meta tb

        VarBox region value meta ->
            leafExprD 9 (\st -> [ A.regionEncoderV region, globalEncoderS st value ]) meta tb

        VarCycle region home name meta ->
            leafExprD 10 (\st -> [ A.regionEncoderV region, ModuleName.canonicalEncoderS st home, StringTable.string st name ]) meta tb

        VarDebug region name _ _ meta ->
            leafExprD 11 (\st -> [ A.regionEncoderV region, StringTable.string st name ]) meta tb

        VarKernel region kernelPrefix home name meta ->
            leafExprD 12
                (\st ->
                    [ A.regionEncoderV region
                    , StringTable.string st kernelPrefix
                    , StringTable.string st home
                    , StringTable.string st name
                    ]
                )
                meta
                tb

        List region value meta ->
            let
                ( id, tb1 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb

                ( dValues, tb2 ) =
                    deferList exprEncoderD value tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 13
                    , A.regionEncoderV region
                    , writeList st tt dValues
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        Function _ args body meta ->
            let
                ( dArgs, tb1 ) =
                    deferList typedNameEncoderD args tb

                ( dBody, tb2 ) =
                    exprEncoderD body tb1

                ( id, tb3 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 14
                    , writeList st tt dArgs
                    , dBody st tt
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        TrackedFunction _ args body meta ->
            let
                ( dArgs, tb1 ) =
                    deferList typedLocatedNameEncoderD args tb

                ( dBody, tb2 ) =
                    exprEncoderD body tb1

                ( id, tb3 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 15
                    , writeList st tt dArgs
                    , dBody st tt
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        Call region func args meta ->
            let
                ( dFunc, tb1 ) =
                    exprEncoderD func tb

                ( id, tb2 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb1

                ( dArgs, tb3 ) =
                    deferList exprEncoderD args tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 16
                    , A.regionEncoderV region
                    , dFunc st tt
                    , writeList st tt dArgs
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        TailCall name args meta ->
            let
                ( id, tb1 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb

                ( dArgs, tb2 ) =
                    deferList namedExprEncoderD args tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 17
                    , StringTable.string st name
                    , writeList st tt dArgs
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        If branches final meta ->
            let
                ( dFinal, tb1 ) =
                    exprEncoderD final tb

                ( id, tb2 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb1

                ( dBranches, tb3 ) =
                    deferList exprPairEncoderD branches tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 18
                    , writeList st tt dBranches
                    , dFinal st tt
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        Let grouping def body meta ->
            let
                ( dDef, tb1 ) =
                    defEncoderD def tb

                ( dBody, tb2 ) =
                    exprEncoderD body tb1

                ( id, tb3 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 19
                    , BE.bool (grouping == WithNext)
                    , dDef st tt
                    , dBody st tt
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        Destruct (Destructor name path dmeta) body meta ->
            let
                ( dId, tb1 ) =
                    TypeTable.intern dmeta.tipe tb

                ( dBody, tb2 ) =
                    exprEncoderD body tb1

                ( id, tb3 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 20
                    , StringTable.string st name
                    , pathEncoderS st path
                    , TypeTable.reference tt dId
                    , dBody st tt
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        Case label root decider jumps meta ->
            let
                ( dDecider, tb1 ) =
                    deciderEncoderD choiceEncoderD decider tb

                ( dJumps, tb2 ) =
                    deferList jumpEncoderD jumps tb1

                ( id, tb3 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 21
                    , StringTable.string st label
                    , StringTable.string st root
                    , dDecider st tt
                    , writeList st tt dJumps
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        Accessor region field meta ->
            leafExprD 22 (\st -> [ A.regionEncoderV region, StringTable.string st field ]) meta tb

        Access record region field meta ->
            let
                ( dRecord, tb1 ) =
                    exprEncoderD record tb

                ( id, tb2 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 23
                    , dRecord st tt
                    , A.regionEncoderV region
                    , StringTable.string st field
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        Update region record fields meta ->
            let
                ( dRecord, tb1 ) =
                    exprEncoderD record tb

                ( dFields, tb2 ) =
                    deferList locatedFieldEncoderD (Data.Map.toList fields) tb1

                ( id, tb3 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 24
                    , A.regionEncoderV region
                    , dRecord st tt
                    , writeList st tt (List.reverse dFields)
                    , TypeTable.reference tt id
                    ]
            , tb3
            )

        Record value meta ->
            let
                ( dFields, tb1 ) =
                    deferList namedExprEncoderD (Dict.toList value) tb

                ( id, tb2 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 25
                    , writeList st tt dFields
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        TrackedRecord region value meta ->
            let
                ( dFields, tb1 ) =
                    deferList locatedFieldEncoderD (Data.Map.toList value) tb

                ( id, tb2 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 26
                    , A.regionEncoderV region
                    , writeList st tt (List.reverse dFields)
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        Unit meta ->
            leafExprD 27 (\_ -> []) meta tb

        Tuple region a b cs meta ->
            let
                ( dA, tb1 ) =
                    exprEncoderD a tb

                ( dB, tb2 ) =
                    exprEncoderD b tb1

                ( id, tb3 ) =
                    TypeTable.internMeta meta.tvar meta.tipe tb2

                ( dC, tb4 ) =
                    case cs of
                        Just c ->
                            Tuple.mapFirst Just (exprEncoderD c tb3)

                        Nothing ->
                            ( Nothing, tb3 )
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 28
                    , A.regionEncoderV region
                    , dA st tt
                    , dB st tt
                    , BE.maybe (\d -> d st tt) dC
                    , TypeTable.reference tt id
                    ]
            , tb4
            )

        Shader src attributes uniforms meta ->
            leafExprD 29
                (\st ->
                    [ Shader.sourceEncoderS st src
                    , BE.everySet (StringTable.string st) attributes
                    , BE.everySet (StringTable.string st) uniforms
                    ]
                )
                meta
                tb


{-| Prepares the encoding of a pair of expressions, as an `If` branch: the
condition, then the body.
-}
exprPairEncoderD : ( Expr Name, Expr Name ) -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
exprPairEncoderD ( a, b ) tb =
    let
        ( dA, tb1 ) =
            exprEncoderD a tb

        ( dB, tb2 ) =
            exprEncoderD b tb1
    in
    ( \st tt -> Bytes.Encode.sequence [ dA st tt, dB st tt ], tb2 )


{-| Prepares the encoding of a `Case` jump target: its index as a varint, then
its body.
-}
jumpEncoderD : ( Int, Expr Name ) -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
jumpEncoderD ( index, body ) tb =
    let
        ( dBody, tb1 ) =
            exprEncoderD body tb
    in
    ( \st tt -> Bytes.Encode.sequence [ BE.uintV index, dBody st tt ], tb1 )


{-| Prepares the encoding of a record field with its located name: the name as
`A.locatedEncoder` writes it, then the value.
-}
locatedFieldEncoderD : ( A.Located Name, Expr Name ) -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
locatedFieldEncoderD ( locName, value ) tb =
    let
        ( dValue, tb1 ) =
            exprEncoderD value tb
    in
    ( \st tt ->
        Bytes.Encode.sequence
            [ A.locatedEncoder (StringTable.string st) locName
            , dValue st tt
            ]
    , tb1
    )


{-| Prepares a definition's encoding. A `TailDef`'s solver variable is written
as a byte, 0 for none and 1 for one, followed by the point's index.
-}
defEncoderD : Def Name -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
defEncoderD def tb =
    case def of
        Def region name expr tipe ->
            let
                ( dExpr, tb1 ) =
                    exprEncoderD expr tb

                ( id, tb2 ) =
                    TypeTable.intern tipe tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 0
                    , A.regionEncoderV region
                    , StringTable.string st name
                    , dExpr st tt
                    , TypeTable.reference tt id
                    ]
            , tb2
            )

        TailDef region name args expr tipe maybeTvar ->
            let
                ( dArgs, tb1 ) =
                    deferList typedLocatedNameEncoderD args tb

                ( dExpr, tb2 ) =
                    exprEncoderD expr tb1

                ( id, tb3 ) =
                    TypeTable.intern tipe tb2
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 1
                    , A.regionEncoderV region
                    , StringTable.string st name
                    , writeList st tt dArgs
                    , dExpr st tt
                    , TypeTable.reference tt id
                    , case maybeTvar of
                        Nothing ->
                            Bytes.Encode.unsignedInt8 0

                        Just (Vars.Pt n) ->
                            Bytes.Encode.sequence
                                [ Bytes.Encode.unsignedInt8 1
                                , Bytes.Encode.signedInt32 Bytes.BE n
                                ]
                    ]
            , tb3
            )


{-| Prepares a decision tree's encoding, preparing each leaf with `leaf`.
-}
deciderEncoderD : (a -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )) -> Decider a -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
deciderEncoderD leaf decider tb =
    case decider of
        Leaf value ->
            let
                ( dValue, tb1 ) =
                    leaf value tb
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 0
                    , dValue st tt
                    ]
            , tb1
            )

        Chain testChain success failure ->
            let
                ( dSuccess, tb1 ) =
                    deciderEncoderD leaf success tb

                ( dFailure, tb2 ) =
                    deciderEncoderD leaf failure tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 1
                    , BE.nonempty (BE.jsonPair (DT.pathEncoderS st) (DT.testEncoderS st)) testChain
                    , dSuccess st tt
                    , dFailure st tt
                    ]
            , tb2
            )

        FanOut path edges fallback ->
            let
                ( dEdges, tb1 ) =
                    deferList
                        (\( test, d ) b ->
                            let
                                ( dd, b1 ) =
                                    deciderEncoderD leaf d b
                            in
                            ( \st tt -> Bytes.Encode.sequence [ DT.fanTestEncoderS st test, dd st tt ], b1 )
                        )
                        (NE.toList edges)
                        tb

                ( dFallback, tb2 ) =
                    deciderEncoderD leaf fallback tb1
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 2
                    , DT.pathEncoderS st path
                    , writeList st tt dEdges
                    , dFallback st tt
                    ]
            , tb2
            )


{-| Prepares the encoding of the choice at a decision-tree leaf.
-}
choiceEncoderD : Choice Name -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )
choiceEncoderD choice tb =
    case choice of
        Inline value ->
            let
                ( dValue, tb1 ) =
                    exprEncoderD value tb
            in
            ( \st tt ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 0
                    , dValue st tt
                    ]
            , tb1
            )

        Jump value ->
            ( \_ _ ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 1
                    , BE.uintV value
                    ]
            , tb
            )



-- ====== FORMAT VERSION ======


{-| The version of the binary format of both graphs, written as their first
byte. It must change with any change to the layout, so that an artifact in an
older layout fails to decode rather than decoding into the wrong values. It must
change too when typed local optimization makes other code of the same module, so
that the packages compiled before are compiled again. The type
environment that a file holds after a graph (`Compiler.IR.Typed.TypeEnv`) has no
version of its own, so a change to its layout counts too.

Version 13 has the layout of version 12. Before it, a definition that takes more
arguments than its annotation shows, because the annotation's result is an alias of a
function type, had a wrong result type (`Compiler.LocalOpt.Typed.Expression.peelFunctionType`). Since version 14 the file of a
module has a stub at its front (`Compiler.IR.Typed.ModuleFile`); the encodings here stay
as they were.

-}
typedGraphFormatVersion : Int
typedGraphFormatVersion =
    14


{-| A decoder that reads the format-version byte and fails unless it is
`typedGraphFormatVersion`.
-}
formatVersionDecoder : Bytes.Decode.Decoder ()
formatVersionDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\v ->
                if v == typedGraphFormatVersion then
                    Bytes.Decode.succeed ()

                else
                    Bytes.Decode.fail
            )



-- ====== SCHEME ROOTS ENCODERS/DECODERS ======


{-| Produces an encoder for a solver variable: its point index as a signed 32-bit
integer.
-}
variableEncoder : Vars.Variable -> Bytes.Encode.Encoder
variableEncoder (Vars.Pt idx) =
    Bytes.Encode.signedInt32 Bytes.BE idx


{-| A decoder for a solver variable as `variableEncoder` writes it.
-}
variableDecoder : Bytes.Decode.Decoder Vars.Variable
variableDecoder =
    Bytes.Decode.map Vars.Pt (Bytes.Decode.signedInt32 Bytes.BE)


{-| Returns the byte that stands for an optional super constraint: 0 for none,
then 1 to 4 for `Number`, `Comparable`, `Appendable` and `CompAppend`.
-}
maybeSuperToByte : Maybe Vars.SuperType -> Int
maybeSuperToByte ms =
    case ms of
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


{-| Returns the optional super constraint a byte stands for, as
`maybeSuperToByte` assigns them. Any byte outside 1 to 4 means none.
-}
byteToMaybeSuper : Int -> Maybe Vars.SuperType
byteToMaybeSuper b =
    case b of
        1 ->
            Just Vars.Number

        2 ->
            Just Vars.Comparable

        3 ->
            Just Vars.Appendable

        4 ->
            Just Vars.CompAppend

        _ ->
            Nothing


{-| Produces an encoder for a solver root and its optional super constraint.
-}
rootedVarEncoder : Vars.RootedVar -> Bytes.Encode.Encoder
rootedVarEncoder rv =
    Bytes.Encode.sequence
        [ variableEncoder rv.var
        , Bytes.Encode.unsignedInt8 (maybeSuperToByte rv.super)
        ]


{-| A decoder for a solver root as `rootedVarEncoder` writes it.
-}
rootedVarDecoder : Bytes.Decode.Decoder Vars.RootedVar
rootedVarDecoder =
    Bytes.Decode.map2 (\v b -> { var = v, super = byteToMaybeSuper b })
        variableDecoder
        Bytes.Decode.unsignedInt8


{-| Produces an encoder for the scheme roots of one definition.
-}
schemeRootsForDefEncoderS : StringTable -> Dict Name Vars.RootedVar -> Bytes.Encode.Encoder
schemeRootsForDefEncoderS st roots =
    BE.stdDict (StringTable.string st) rootedVarEncoder roots


{-| Produces a decoder for the scheme roots of one definition.
-}
schemeRootsForDefDecoderS : StringTable -> Bytes.Decode.Decoder (Dict Name Vars.RootedVar)
schemeRootsForDefDecoderS st =
    BD.stdDict (StringTable.stringDec st) rootedVarDecoder


{-| Produces an encoder for a local graph's scheme roots, keyed by definition
name.
-}
schemeRootsEncoderS : StringTable -> Dict Name (Dict Name Vars.RootedVar) -> Bytes.Encode.Encoder
schemeRootsEncoderS st allRoots =
    BE.stdDict (StringTable.string st) (schemeRootsForDefEncoderS st) allRoots


{-| Produces a decoder for a local graph's scheme roots.
-}
schemeRootsDecoderS : StringTable -> Bytes.Decode.Decoder (Dict Name (Dict Name Vars.RootedVar))
schemeRootsDecoderS st =
    BD.stdDict (StringTable.stringDec st) (schemeRootsForDefDecoderS st)



{-| Produces an encoder for a global graph's scheme roots, keyed by global.
-}
globalSchemeRootsEncoderS : StringTable -> SchemeRootsByGlobal -> Bytes.Encode.Encoder
globalSchemeRootsEncoderS st allRoots =
    BE.assocListDict (globalEncoderS st) (schemeRootsForDefEncoderS st) allRoots


{-| Produces a decoder for a global graph's scheme roots.
-}
globalSchemeRootsDecoderS : StringTable -> Bytes.Decode.Decoder SchemeRootsByGlobal
globalSchemeRootsDecoderS st =
    BD.assocListDict toComparableGlobal (globalDecoderS st) (schemeRootsForDefDecoderS st)



-- ====== STRING COLLECTORS ======


{-| Returns the collector after giving it every string the body of
`localGraphEncoder` writes, apart from those inside types, which the type
table's rows write.
-}
collectStringsFromLocalGraph : LocalGraph Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromLocalGraph (LocalGraph data) acc =
    acc
        |> (\a -> Data.Map.foldl collectStringsFromGlobalNodePair a data.nodes)
        |> (\a -> Dict.foldl collectStringsFromAnnotationPair a data.annotations)
        |> collectStringsFromSchemeRoots data.schemeRoots


{-| Returns the collector after giving it every string the body of
`globalGraphEncoder` writes, apart from those inside types.
-}
collectStringsFromGlobalGraph : GlobalGraph Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromGlobalGraph (GlobalGraph nodes _ annotations allSchemeRoots) acc =
    acc
        |> (\a -> Data.Map.foldl collectStringsFromGlobalNodePair a nodes)
        |> (\a -> Data.Map.foldl collectStringsFromGlobalAnnotationPair a annotations)
        |> collectStringsFromGlobalSchemeRoots allSchemeRoots


{-| Returns the collector after giving it the strings of a node's key and of
the node.
-}
collectStringsFromGlobalNodePair : Global -> Node Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromGlobalNodePair g node acc =
    acc
        |> collectStringsFromGlobal g
        |> collectStringsFromNode node


{-| Returns the collector after giving it a definition's name and the free
variables of its type scheme.
-}
collectStringsFromAnnotationPair : Name -> Can.Annotation Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromAnnotationPair name (Can.Forall freeVars _) acc =
    acc
        |> StringTable.add name
        |> collectStringsFromFreeVars freeVars


{-| Returns the collector after giving it a global and the free variables of its
type scheme.
-}
collectStringsFromGlobalAnnotationPair : Global -> Can.Annotation Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromGlobalAnnotationPair g (Can.Forall freeVars _) acc =
    acc
        |> collectStringsFromGlobal g
        |> collectStringsFromFreeVars freeVars


{-| Returns the collector after giving it the names of a scheme's free
variables. The scheme's type is written through the type table, so its strings
are not collected here.
-}
collectStringsFromFreeVars : Can.FreeVars -> StringTable.Collector -> StringTable.Collector
collectStringsFromFreeVars freeVars acc =
    Dict.foldl (\k _ a -> StringTable.add k a) acc freeVars


{-| Returns the collector after giving it the definition names and variable
names of a local graph's scheme roots.
-}
collectStringsFromSchemeRoots : Dict Name (Dict Name Vars.RootedVar) -> StringTable.Collector -> StringTable.Collector
collectStringsFromSchemeRoots roots acc =
    Dict.foldl
        (\k inner a ->
            Dict.foldl (\k2 _ a2 -> StringTable.add k2 a2) (StringTable.add k a) inner
        )
        acc
        roots


{-| Returns the collector after giving it the globals and variable names of a
global graph's scheme roots.
-}
collectStringsFromGlobalSchemeRoots : SchemeRootsByGlobal -> StringTable.Collector -> StringTable.Collector
collectStringsFromGlobalSchemeRoots roots acc =
    Data.Map.foldl
        (\g inner a ->
            Dict.foldl (\k _ a2 -> StringTable.add k a2) (collectStringsFromGlobal g a) inner
        )
        acc
        roots



{-| Returns the collector after giving it a global's home module and name.
-}
collectStringsFromGlobal : Global -> StringTable.Collector -> StringTable.Collector
collectStringsFromGlobal (Global home name) acc =
    acc
        |> ModuleName.collectStringsFromCanonical home
        |> StringTable.add name


{-| Returns the collector after giving it every string a node's encoding writes,
apart from those inside types.
-}
collectStringsFromNode : Node Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromNode node acc =
    case node of
        Define expr _ _ ->
            acc |> collectStringsFromExpr expr

        TrackedDefine _ expr _ _ ->
            acc |> collectStringsFromExpr expr

        Ctor _ _ _ ->
            acc

        Enum _ _ ->
            acc

        Box _ ->
            acc

        Link g ->
            collectStringsFromGlobal g acc

        Cycle names values funcs _ ->
            let
                withNames : StringTable.Collector
                withNames =
                    List.foldl StringTable.add acc names

                withValues : StringTable.Collector
                withValues =
                    List.foldl
                        (\( n, e ) a -> a |> StringTable.add n |> collectStringsFromExpr e)
                        withNames
                        values
            in
            List.foldl collectStringsFromDef withValues funcs

        Manager ->
            acc

        PortIncoming _ ->
            acc

        PortOutgoing _ ->
            acc


{-| Returns the collector after giving it every string a definition's encoding
writes, apart from those inside types.
-}
collectStringsFromDef : Def Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromDef def acc =
    case def of
        Def _ name expr _ ->
            acc
                |> StringTable.add name
                |> collectStringsFromExpr expr

        TailDef _ name args expr _ _ ->
            let
                withArgs : StringTable.Collector
                withArgs =
                    List.foldl
                        (\( locName, _ ) a ->
                            a |> StringTable.add (A.toValue locName)
                        )
                        (StringTable.add name acc)
                        args
            in
            withArgs |> collectStringsFromExpr expr


{-| Returns the collector after giving it every string an expression's encoding
writes, apart from those inside types.
-}
collectStringsFromExpr : Expr Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromExpr expr acc =
    case expr of
        Bool _ _ _ ->
            acc

        Chr _ value _ ->
            acc |> StringTable.add value

        Str _ value _ ->
            acc |> StringTable.add value

        Int _ _ _ _ ->
            acc

        Float _ _ _ ->
            acc

        VarLocal value _ ->
            acc |> StringTable.add value

        TrackedVarLocal _ value _ ->
            acc |> StringTable.add value

        VarGlobal _ g _ ->
            acc |> collectStringsFromGlobal g

        VarEnum _ g _ _ ->
            acc |> collectStringsFromGlobal g

        VarBox _ g _ ->
            acc |> collectStringsFromGlobal g

        VarCycle _ home name _ ->
            acc
                |> ModuleName.collectStringsFromCanonical home
                |> StringTable.add name

        VarDebug _ name _ _ _ ->
            acc |> StringTable.add name

        VarKernel _ kp home name _ ->
            acc
                |> StringTable.add kp
                |> StringTable.add home
                |> StringTable.add name

        List _ values _ ->
            List.foldl collectStringsFromExpr acc values

        Function _ args body _ ->
            let
                withArgs : StringTable.Collector
                withArgs =
                    List.foldl
                        (\( n, _ ) a -> StringTable.add n a)
                        acc
                        args
            in
            withArgs |> collectStringsFromExpr body

        TrackedFunction _ args body _ ->
            let
                withArgs : StringTable.Collector
                withArgs =
                    List.foldl
                        (\( locN, _ ) a ->
                            a |> StringTable.add (A.toValue locN)
                        )
                        acc
                        args
            in
            withArgs |> collectStringsFromExpr body

        Call _ func args _ ->
            List.foldl collectStringsFromExpr
                (acc |> collectStringsFromExpr func)
                args

        TailCall name args _ ->
            List.foldl
                (\( n, e ) a -> a |> StringTable.add n |> collectStringsFromExpr e)
                (acc |> StringTable.add name)
                args

        If branches final _ ->
            List.foldl
                (\( c, b ) a -> a |> collectStringsFromExpr c |> collectStringsFromExpr b)
                (acc |> collectStringsFromExpr final)
                branches

        Let _ def body _ ->
            acc
                |> collectStringsFromDef def
                |> collectStringsFromExpr body

        Destruct destructor body _ ->
            acc
                |> collectStringsFromDestructor destructor
                |> collectStringsFromExpr body

        Case label root decider jumps _ ->
            let
                withLabels : StringTable.Collector
                withLabels =
                    acc |> StringTable.add label |> StringTable.add root

                withDecider : StringTable.Collector
                withDecider =
                    collectStringsFromDecider collectStringsFromChoice decider withLabels
            in
            List.foldl (\( _, e ) a -> collectStringsFromExpr e a) withDecider jumps

        Accessor _ field _ ->
            acc |> StringTable.add field

        Access record _ field _ ->
            acc
                |> collectStringsFromExpr record
                |> StringTable.add field

        Update _ record fields _ ->
            let
                withRecord : StringTable.Collector
                withRecord =
                    collectStringsFromExpr record acc
            in
            Data.Map.foldl
                (\locN e a ->
                    a |> StringTable.add (A.toValue locN) |> collectStringsFromExpr e
                )
                withRecord
                fields

        Record value _ ->
            Dict.foldl
                (\k e a -> a |> StringTable.add k |> collectStringsFromExpr e)
                acc
                value

        TrackedRecord _ value _ ->
            Data.Map.foldl
                (\locN e a ->
                    a |> StringTable.add (A.toValue locN) |> collectStringsFromExpr e
                )
                acc
                value

        Unit _ ->
            acc

        Tuple _ a b maybeC _ ->
            let
                withAB : StringTable.Collector
                withAB =
                    acc
                        |> collectStringsFromExpr a
                        |> collectStringsFromExpr b
            in
            case maybeC of
                Just c ->
                    collectStringsFromExpr c withAB

                Nothing ->
                    withAB

        Shader src attributes uniforms _ ->
            let
                withSrc : StringTable.Collector
                withSrc =
                    Shader.collectStringsFromSource src acc

                withAttrs : StringTable.Collector
                withAttrs =
                    Data.Set.foldr StringTable.add withSrc attributes
            in
            Data.Set.foldr StringTable.add withAttrs uniforms


{-| Returns the collector after giving it a destructor's name and the strings of
its path.
-}
collectStringsFromDestructor : Destructor Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromDestructor (Destructor name path _) acc =
    acc
        |> StringTable.add name
        |> collectStringsFromPath path


{-| Returns the collector after giving it the field, constructor and root names
of a destructuring path.
-}
collectStringsFromPath : Path -> StringTable.Collector -> StringTable.Collector
collectStringsFromPath path acc =
    case path of
        Index _ hint subPath ->
            acc |> collectStringsFromContainerHint hint |> collectStringsFromPath subPath

        Field field subPath ->
            acc |> StringTable.add field |> collectStringsFromPath subPath

        Unbox subPath ->
            collectStringsFromPath subPath acc

        Root name ->
            StringTable.add name acc


{-| Returns the collector after giving it the constructor name of a
`HintCustom` hint; the other hints write no string.
-}
collectStringsFromContainerHint : ContainerHint -> StringTable.Collector -> StringTable.Collector
collectStringsFromContainerHint hint acc =
    case hint of
        HintCustom ctorName ->
            StringTable.add ctorName acc

        _ ->
            acc


{-| Returns the collector after giving it the strings of a decision tree's paths
and tests, and those `collectInner` gives it for each leaf.
-}
collectStringsFromDecider : (a -> StringTable.Collector -> StringTable.Collector) -> Decider a -> StringTable.Collector -> StringTable.Collector
collectStringsFromDecider collectInner decider acc =
    case decider of
        Leaf value ->
            collectInner value acc

        Chain testChain success failure ->
            let
                withTests : StringTable.Collector
                withTests =
                    List.foldl
                        (\( p, t ) a -> a |> DT.collectStringsFromPath p |> DT.collectStringsFromTest t)
                        acc
                        (NE.toList testChain)
            in
            withTests
                |> collectStringsFromDecider collectInner success
                |> collectStringsFromDecider collectInner failure

        FanOut path edges fallback ->
            let
                withPath : StringTable.Collector
                withPath =
                    DT.collectStringsFromPath path acc

                withEdges : StringTable.Collector
                withEdges =
                    List.foldl
                        (\( t, d ) a ->
                            a
                                |> DT.collectStringsFromFanTest t
                                |> collectStringsFromDecider collectInner d
                        )
                        withPath
                        (NE.toList edges)
            in
            collectStringsFromDecider collectInner fallback withEdges


{-| Returns the collector after giving it the strings of a branch body placed in
a decision tree; a jump writes none.
-}
collectStringsFromChoice : Choice Name -> StringTable.Collector -> StringTable.Collector
collectStringsFromChoice choice acc =
    case choice of
        Inline value ->
            collectStringsFromExpr value acc

        Jump _ ->
            acc
