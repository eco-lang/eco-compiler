module Compiler.IR.Canonical.Interface exposing
    ( Interface(..), InterfaceData
    , Union(..)
    , Alias(..)
    , Binop(..), BinopData
    , DependencyInterface(..)
    , fromModule
    , public, private, privatize
    , toPublicUnion, toPublicAlias, extractUnion, extractAlias
    , Asked, nothingAsked, askedPart, askedEncoder, askedDecoder
    , interfaceEncoder, interfaceDecoder, dependencyInterfaceEncoder, dependencyInterfaceDecoder
    )

{-| What a compiled module offers to the modules that import it, recorded so
that they can be compiled against it.

An interface belongs to one module. It records the package the module is in,
the type annotation of each value the module exposes, each infix operator it
exposes, and every custom type and type alias it declares, exposed or not.
Values and operators are cut down to what the module's `exposing` list
exposes, but no type is left out. Each type carries its visibility instead. A
custom type is _open_ (exposed with its constructors, as `Type(..)`),
_closed_ (exposed without them) or _private_ (not exposed), and a type alias
is _public_ or _private_. With `exposing (..)` every custom type is open and
every alias public.

`fromModule` stores every type with its complete declaration, constructors
included, whatever its visibility. The visibility is what decides how much of
a type a module importing this one may see, which `toPublicUnion` and
`toPublicAlias` work out: an open type whole, a closed type with no
constructors, and nothing of a private type or alias.

A `DependencyInterface` is an interface in one of two forms: the whole
interface, or a _private_ one reduced to the types, with no values or
operators.

The rest of the module is the binary encoding of interfaces and dependency
interfaces, in the format `Utils.Bytes.Encode` describes.


# Interface Types

@docs Interface, InterfaceData


# Union Types

@docs Union


# Type Aliases

@docs Alias


# Binary Operators

@docs Binop, BinopData


# Dependency Interfaces

@docs DependencyInterface


# Building Interfaces

@docs fromModule


# Visibility Conversion

@docs public, private, privatize


# Extracting Public Information

@docs toPublicUnion, toPublicAlias, extractUnion, extractAlias


# The Part an Importer Asks For

@docs Asked, nothingAsked, askedPart, askedEncoder, askedDecoder


# Binary Encoding/Decoding

@docs interfaceEncoder, interfaceDecoder, dependencyInterfaceEncoder, dependencyInterfaceDecoder

-}

import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Source.Binop as Binop
import Dict exposing (Dict)
import Set exposing (Set)
import System.Crash exposing (crash)
import Utils.Bytes.Decode as BD
import Utils.Bytes.Encode as BE



-- ====== INTERFACE ======


{-| The contents of a module's interface.

`home` is the package of the module, not the module itself; the interface does
not record the module's name. `values` and `binops` hold only what the module
exposes, while `unions` and `aliases` hold every custom type and type alias it
declares, each tagged with its visibility. `binops` is keyed by the operator.

-}
type alias InterfaceData =
    { home : Pkg.Name
    , values : Dict Name.Name (Can.Annotation Name)
    , unions : Dict Name.Name Union
    , aliases : Dict Name.Name Alias
    , binops : Dict Name.Name Binop
    }


{-| One module's interface: what it exposes, and every type it declares.
-}
type Interface
    = Interface InterfaceData


{-| A custom type as an interface records it: a declaration, tagged with how
the module's `exposing` list exposes it.

`OpenUnion` is exposed with its constructors, as `Type(..)`, and `ClosedUnion`
without them. `PrivateUnion` is not exposed. As `fromModule` builds them, all
three hold the declaration with its constructors; a closed type loses them only
in what `toPublicUnion` returns.

-}
type Union
    = OpenUnion Can.Union
    | ClosedUnion Can.Union
    | PrivateUnion Can.Union


{-| A type alias as an interface records it: its complete declaration, tagged
with whether the module's `exposing` list exposes it.

`PublicAlias` is exposed and `PrivateAlias` is not. Both hold the whole
declaration.

-}
type Alias
    = PublicAlias Can.Alias
    | PrivateAlias Can.Alias


{-| An infix operator a module exposes: the function it stands for, that
function's type annotation, and the operator's associativity and precedence.

`name` is the name of the function, not of the operator. The operator is the
key the record is stored under in `binops`.

-}
type alias BinopData =
    { name : Name.Name
    , annotation : Can.Annotation Name
    , associativity : Binop.Associativity
    , precedence : Binop.Precedence
    }


{-| An infix operator a module exposes, as `BinopData` describes it.
-}
type Binop
    = Binop BinopData



-- ====== FROM MODULE ======


{-| Builds the interface of a canonical module in package `home`, given the
annotations of its top-level values.

A value or operator is kept only if the module's `exposing` list names it, and
every one is kept under `exposing (..)`. Every custom type and type alias is
kept, with the visibility the list gives it.

Crashes if `annotations` has no annotation for the function an operator stands
for, whether or not the operator is exposed, or if the `exposing` list names a
custom type as some other kind of thing.

-}
fromModule : Pkg.Name -> Can.Module -> Dict Name.Name (Can.Annotation Name) -> Interface
fromModule home (Can.Module canData) annotations =
    Interface
        { home = home
        , values = restrict canData.exports annotations
        , unions = restrictUnions canData.exports canData.unions
        , aliases = restrictAliases canData.exports canData.aliases
        , binops = restrict canData.exports (Dict.map (\_ -> toOp annotations) canData.binops)
        }


{-| Returns the entries of `dict` whose names `exports` exposes: all of them
for `exposing (..)`, otherwise those whose names the list contains, whatever
kind of thing the list says each name is.
-}
restrict : Can.Exports -> Dict Name.Name a -> Dict Name.Name a
restrict exports dict =
    case exports of
        Can.ExportEverything _ ->
            dict

        Can.Export explicitExports ->
            Dict.filter (\k _ -> Dict.member k explicitExports) dict


{-| Returns the interface's record of an operator declaration, with the
annotation of the function it stands for taken from `types`. Crashes if
`types` has no annotation for that function.
-}
toOp : Dict Name.Name (Can.Annotation Name) -> Can.Binop -> Binop
toOp types (Can.Binop_ associativity precedence name) =
    Binop
        { name = name
        , annotation =
            case Dict.get name types of
                Just ann ->
                    ann

                Nothing ->
                    crash "Map.!: given key is not an element in the map"
        , associativity = associativity
        , precedence = precedence
        }


{-| Tags each custom type in `unions` with its visibility under `exports`.
Under `exposing (..)` every type is open. Otherwise a type is open or closed as
the list names it, and private if the list does not name it. Crashes if the
list names a type as anything other than an open or closed custom type.
-}
restrictUnions : Can.Exports -> Dict Name.Name Can.Union -> Dict Name.Name Union
restrictUnions exports unions =
    case exports of
        Can.ExportEverything _ ->
            Dict.map (\_ -> OpenUnion) unions

        Can.Export explicitExports ->
            Dict.merge
                (\_ _ result -> result)
                (\k (A.At _ export) union result ->
                    case export of
                        Can.ExportUnionOpen ->
                            Dict.insert k (OpenUnion union) result

                        Can.ExportUnionClosed ->
                            Dict.insert k (ClosedUnion union) result

                        _ ->
                            crash "impossible exports discovered in restrictUnions"
                )
                (\k union result -> Dict.insert k (PrivateUnion union) result)
                explicitExports
                unions
                Dict.empty


{-| Tags each type alias in `aliases` as public if `exports` exposes it,
under `exposing (..)` or by name, and as private otherwise. The kind of thing
the list says the name is goes unchecked.
-}
restrictAliases : Can.Exports -> Dict Name.Name Can.Alias -> Dict Name.Name Alias
restrictAliases exports aliases =
    case exports of
        Can.ExportEverything _ ->
            Dict.map (\_ alias -> PublicAlias alias) aliases

        Can.Export explicitExports ->
            Dict.merge
                (\_ _ result -> result)
                (\k _ alias result -> Dict.insert k (PublicAlias alias) result)
                (\k alias result -> Dict.insert k (PrivateAlias alias) result)
                explicitExports
                aliases
                Dict.empty



-- ====== TO PUBLIC ======


{-| Returns what a module importing this interface may see of a custom type:
the whole declaration if it is open, the declaration without its constructors
if it is closed, and `Nothing` if it is private.

A closed type keeps its type variables and its `opts` unchanged, but has an
empty `alts` and a `numAlts` of 0.

-}
toPublicUnion : Union -> Maybe Can.Union
toPublicUnion iUnion =
    case iUnion of
        OpenUnion union ->
            Just union

        ClosedUnion (Can.Union unionData) ->
            Just (Can.Union { vars = unionData.vars, alts = [], numAlts = 0, opts = unionData.opts })

        PrivateUnion _ ->
            Nothing


{-| Returns the declaration of a public type alias, or `Nothing` for a private
one.
-}
toPublicAlias : Alias -> Maybe Can.Alias
toPublicAlias iAlias =
    case iAlias of
        PublicAlias alias ->
            Just alias

        PrivateAlias _ ->
            Nothing



-- ====== ASKED PART ======


{-| The names a module asks one of its imports for, each list sorted and without
repeats. `Compiler.Canonicalize.ImportUse` makes it.

`values`, `types` and `ctors` are names used as a value, as a type and as a
constructor. They are apart because a type and a constructor often share a name,
and to ask for the type alone is to ask for less. `openTypes` are the types that
the import lists as `Type(..)`, and `ops` the operators.

-}
type alias Asked =
    { values : List Name
    , types : List Name
    , ctors : List Name
    , openTypes : List Name
    , ops : List Name
    }


{-| The `Asked` of an import that nothing is asked of.
-}
nothingAsked : Asked
nothingAsked =
    { values = [], types = [], ctors = [], openTypes = [], ops = [] }


{-| Cuts an interface down to what an importer that asks for `names` can see of
it. The importer is compiled against the result, and depends on nothing else of
the interface (CANON\_007).

A value or an operator is kept if it is asked for. A public alias is kept, whole,
if its name is asked for as a type or as a constructor, since an alias of a
closed record defines a constructor. An open custom type is kept whole if it is
in `openTypes` or if one of its constructors is asked for, because a use of a
constructor carries the type's whole declaration.

A custom type of which only the name can be used, because the module does not
expose its constructors or the importer does not ask for them, becomes a
`ClosedUnion` with its type parameters and nothing else: no constructors, and
`opts` that are always `Normal`. So a change to its constructors leaves the part
as it was. Private types and aliases are left out, whatever is asked for.

-}
askedPart : Asked -> Interface -> Interface
askedPart names (Interface i) =
    let
        asTypes : Set Name
        asTypes =
            Set.fromList (names.types ++ names.openTypes)

        openTypes : Set Name
        openTypes =
            Set.fromList names.openTypes

        ctors : Set Name
        ctors =
            Set.fromList names.ctors

        hasAskedCtor : Can.Union -> Bool
        hasAskedCtor (Can.Union unionData) =
            List.any (\(Can.Ctor ctor) -> Set.member ctor.name ctors) unionData.alts

        nameOnly : Name -> Can.Union -> Maybe Union
        nameOnly name (Can.Union unionData) =
            if Set.member name asTypes then
                Just (ClosedUnion (Can.Union { vars = unionData.vars, alts = [], numAlts = 0, opts = Can.Normal }))

            else
                Nothing

        unionPart : Name -> Union -> Maybe Union
        unionPart name iUnion =
            case iUnion of
                OpenUnion union ->
                    if Set.member name openTypes || hasAskedCtor union then
                        Just iUnion

                    else
                        nameOnly name union

                ClosedUnion union ->
                    nameOnly name union

                PrivateUnion _ ->
                    Nothing

        aliasPart : Name -> Alias -> Maybe Alias
        aliasPart name iAlias =
            case iAlias of
                PublicAlias _ ->
                    if Set.member name asTypes || Set.member name ctors then
                        Just iAlias

                    else
                        Nothing

                PrivateAlias _ ->
                    Nothing
    in
    Interface
        { home = i.home
        , values = pick names.values i.values
        , unions = filterMap unionPart i.unions
        , aliases = filterMap aliasPart i.aliases
        , binops = pick names.ops i.binops
        }


{-| Returns the entries of `dict` with the given names. A name that has no entry
is passed over.
-}
pick : List Name -> Dict Name a -> Dict Name a
pick names dict =
    List.foldl
        (\name acc ->
            case Dict.get name dict of
                Just value ->
                    Dict.insert name value acc

                Nothing ->
                    acc
        )
        Dict.empty
        names


{-| Returns `dict` with each entry replaced by what `f` makes of it, without those
for which it gives `Nothing`.
-}
filterMap : (Name -> a -> Maybe b) -> Dict Name a -> Dict Name b
filterMap f dict =
    Dict.foldl
        (\name value acc ->
            case f name value of
                Just kept ->
                    Dict.insert name kept acc

                Nothing ->
                    acc
        )
        Dict.empty
        dict


{-| Encodes the names asked of an import as five lists, in the order of the
fields.
-}
askedEncoder : Asked -> Bytes.Encode.Encoder
askedEncoder names =
    Bytes.Encode.sequence
        [ BE.list BE.string names.values
        , BE.list BE.string names.types
        , BE.list BE.string names.ctors
        , BE.list BE.string names.openTypes
        , BE.list BE.string names.ops
        ]


{-| A decoder for what `askedEncoder` writes.
-}
askedDecoder : Bytes.Decode.Decoder Asked
askedDecoder =
    Bytes.Decode.map5 Asked
        (BD.list BD.string)
        (BD.list BD.string)
        (BD.list BD.string)
        (BD.list BD.string)
        (BD.list BD.string)



-- ====== DEPENDENCY INTERFACE ======


{-| A module's interface in one of two forms: whole, or reduced to its types.

`Public` holds the whole interface. `Private` holds the module's package and
the declaration of every custom type and type alias the module declares, by
name, with no values and no operators. As `private` builds it, its
declarations are the interface's own without their visibility, so a closed or
private custom type keeps the constructors the interface records.

-}
type DependencyInterface
    = Public Interface
    | Private Pkg.Name (Dict Name.Name Can.Union) (Dict Name.Name Can.Alias)


{-| Returns the whole interface as a `Public` dependency interface.
-}
public : Interface -> DependencyInterface
public =
    Public


{-| Reduces an interface to a `Private` dependency interface: its package and
the declaration the interface holds for every custom type and type alias,
exposed or not, without its visibility.
-}
private : Interface -> DependencyInterface
private (Interface i) =
    Private i.home (Dict.map (\_ -> extractUnion) i.unions) (Dict.map (\_ -> extractAlias) i.aliases)


{-| Returns the declaration a custom type holds, whatever its visibility.
Unlike `toPublicUnion`, it does not remove a closed type's constructors.
-}
extractUnion : Union -> Can.Union
extractUnion iUnion =
    case iUnion of
        OpenUnion union ->
            union

        ClosedUnion union ->
            union

        PrivateUnion union ->
            union


{-| Returns the declaration of a type alias, whatever its visibility.
-}
extractAlias : Alias -> Can.Alias
extractAlias iAlias =
    case iAlias of
        PublicAlias alias ->
            alias

        PrivateAlias alias ->
            alias


{-| Reduces a dependency interface to its `Private` form, as `private` does,
and returns one that is already `Private` unchanged.
-}
privatize : DependencyInterface -> DependencyInterface
privatize di =
    case di of
        Public i ->
            private i

        Private _ _ _ ->
            di



-- ====== ENCODERS and DECODERS ======


{-| Encodes an interface as `interfaceFormatVersion`, its package, then its
values, custom types, type aliases and operators, each as a dictionary keyed by
name.
-}
interfaceEncoder : Interface -> Bytes.Encode.Encoder
interfaceEncoder (Interface i) =
    Bytes.Encode.sequence
        [ Bytes.Encode.unsignedInt8 interfaceFormatVersion
        , Pkg.nameEncoder i.home
        , BE.stdDict BE.string Can.annotationEncoder i.values
        , BE.stdDict BE.string unionEncoder i.unions
        , BE.stdDict BE.string aliasEncoder i.aliases
        , BE.stdDict BE.string binopEncoder i.binops
        ]


{-| A decoder for an interface as `interfaceEncoder` writes it. It fails on an
interface stored in another format version, and on a visibility tag
`interfaceEncoder` does not write.
-}
interfaceDecoder : Bytes.Decode.Decoder Interface
interfaceDecoder =
    formatVersionDecoder
        |> Bytes.Decode.andThen
            (\() ->
                Bytes.Decode.map5 (\home_ values_ unions_ aliases_ binops_ -> Interface { home = home_, values = values_, unions = unions_, aliases = aliases_, binops = binops_ })
                    Pkg.nameDecoder
                    (BD.stdDict BD.string Can.annotationDecoder)
                    (BD.stdDict BD.string unionDecoder)
                    (BD.stdDict BD.string aliasDecoder)
                    (BD.stdDict BD.string binopDecoder)
            )


{-| The version of the binary format of interfaces, written as the first byte
of an interface and after the tag of a `Private` dependency interface. It must
change with any change to the layout of the canonical types and declarations
they hold, so that an interface stored in an older layout (in a module's
`.eci`, `i.dat`, `d.dat` or a package's artifacts) fails to decode rather than
decoding into the wrong values.
-}
interfaceFormatVersion : Int
interfaceFormatVersion =
    1


{-| A decoder that reads the format-version byte and fails unless it is
`interfaceFormatVersion`.
-}
formatVersionDecoder : Bytes.Decode.Decoder ()
formatVersionDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\v ->
                if v == interfaceFormatVersion then
                    Bytes.Decode.succeed ()

                else
                    Bytes.Decode.fail
            )


{-| Encodes a custom type as a one-byte visibility tag, 0 for open, 1 for
closed and 2 for private, followed by the declaration it holds.
-}
unionEncoder : Union -> Bytes.Encode.Encoder
unionEncoder union_ =
    case union_ of
        OpenUnion union ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , Can.unionEncoder union
                ]

        ClosedUnion union ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , Can.unionEncoder union
                ]

        PrivateUnion union ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , Can.unionEncoder union
                ]


{-| A decoder for a custom type as `unionEncoder` writes it, failing on a tag
other than 0, 1 or 2.
-}
unionDecoder : Bytes.Decode.Decoder Union
unionDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map OpenUnion Can.unionDecoder

                    1 ->
                        Bytes.Decode.map ClosedUnion Can.unionDecoder

                    2 ->
                        Bytes.Decode.map PrivateUnion Can.unionDecoder

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes a type alias as a one-byte visibility tag, 0 for public and 1 for
private, followed by its declaration.
-}
aliasEncoder : Alias -> Bytes.Encode.Encoder
aliasEncoder aliasValue =
    case aliasValue of
        PublicAlias alias_ ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , Can.aliasEncoder alias_
                ]

        PrivateAlias alias_ ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , Can.aliasEncoder alias_
                ]


{-| A decoder for a type alias as `aliasEncoder` writes it, failing on a tag
other than 0 or 1.
-}
aliasDecoder : Bytes.Decode.Decoder Alias
aliasDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map PublicAlias Can.aliasDecoder

                    1 ->
                        Bytes.Decode.map PrivateAlias Can.aliasDecoder

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes an operator record as the name of its function, its annotation,
its associativity and its precedence, in that order.
-}
binopEncoder : Binop -> Bytes.Encode.Encoder
binopEncoder (Binop data) =
    Bytes.Encode.sequence
        [ BE.string data.name
        , Can.annotationEncoder data.annotation
        , Binop.associativityEncoder data.associativity
        , Binop.precedenceEncoder data.precedence
        ]


{-| A decoder for an operator record as `binopEncoder` writes it.
-}
binopDecoder : Bytes.Decode.Decoder Binop
binopDecoder =
    Bytes.Decode.map4
        (\name annotation associativity precedence ->
            Binop { name = name, annotation = annotation, associativity = associativity, precedence = precedence }
        )
        BD.string
        Can.annotationDecoder
        Binop.associativityDecoder
        Binop.precedenceDecoder


{-| Encodes a dependency interface as a one-byte tag followed by its contents.
A `Public` one is tag 0 and the interface as `interfaceEncoder` writes it. A
`Private` one is tag 1, `interfaceFormatVersion`, the package, and the custom
type and type alias declarations, each as a dictionary keyed by name.
-}
dependencyInterfaceEncoder : DependencyInterface -> Bytes.Encode.Encoder
dependencyInterfaceEncoder dependencyInterface =
    case dependencyInterface of
        Public i ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , interfaceEncoder i
                ]

        Private pkg unions aliases ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , Bytes.Encode.unsignedInt8 interfaceFormatVersion
                , Pkg.nameEncoder pkg
                , BE.stdDict BE.string Can.unionEncoder unions
                , BE.stdDict BE.string Can.aliasEncoder aliases
                ]


{-| A decoder for a dependency interface as `dependencyInterfaceEncoder` writes
it, failing on a tag other than 0 or 1.
-}
dependencyInterfaceDecoder : Bytes.Decode.Decoder DependencyInterface
dependencyInterfaceDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map Public interfaceDecoder

                    1 ->
                        formatVersionDecoder
                            |> Bytes.Decode.andThen
                                (\() ->
                                    Bytes.Decode.map3 Private
                                        Pkg.nameDecoder
                                        (BD.stdDict BD.string Can.unionDecoder)
                                        (BD.stdDict BD.string Can.aliasDecoder)
                                )

                    _ ->
                        Bytes.Decode.fail
            )
