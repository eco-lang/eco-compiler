module Compiler.IR.Canonical.Interface exposing
    ( Interface(..), InterfaceData
    , Union(..)
    , Alias(..)
    , Binop(..), BinopData
    , DependencyInterface(..)
    , fromModule
    , public, private, privatize
    , same
    , toPublicUnion, toPublicAlias, extractUnion, extractAlias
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

Types are stored in a _normal form_, which `fromModule` puts them in: every use
of a type alias without arguments has the same body, whichever part of the
interface it is in, and no arrow keeps the slot the type checker gave it. The
encoding relies on it to write each alias body once, and it keeps an interface
from changing when only the type checker's numbering did.

The rest of the module is the binary encoding of interfaces and dependency
interfaces, in the format `Utils.Bytes.Encode` describes. Each interface starts
with a string table (`Compiler.Core.StringTable`) and a type table
(`Compiler.IR.Canonical.TypeTable`), and its body writes names and types as
references into them.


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


# Comparing

@docs same


# Extracting Public Information

@docs toPublicUnion, toPublicAlias, extractUnion, extractAlias


# Binary Encoding/Decoding

@docs interfaceEncoder, interfaceDecoder, dependencyInterfaceEncoder, dependencyInterfaceDecoder

-}

import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.StringTable as StringTable exposing (StringTable)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.TypeTable as TypeTable
import Compiler.IR.Source.Binop as Binop
import Dict exposing (Dict)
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

The types are put in normal form (see the module docstring), so the interface
does not depend on solver numbers and holds one body for each alias without
arguments.

Crashes if `annotations` has no annotation for the function an operator stands
for, whether or not the operator is exposed, or if the `exposing` list names a
custom type as some other kind of thing.

-}
fromModule : Pkg.Name -> Can.Module -> Dict Name.Name (Can.Annotation Name) -> Interface
fromModule home (Can.Module canData) annotations =
    let
        -- The order fills the memo: declarations first, then the written types
        -- of constructors, then the inferred types of values.
        ( aliases, memo1 ) =
            normaliseDict (normaliseAlias canData.name) canData.aliases Dict.empty

        ( unions, memo2 ) =
            normaliseDict (normaliseUnion canData.name) canData.unions memo1

        ( values, memo3 ) =
            normaliseDict (normaliseAnnotation canData.name) (restrict canData.exports annotations) memo2

        ( binops, _ ) =
            normaliseDict (normaliseBinop canData.name)
                (restrict canData.exports (Dict.map (\_ -> toOp annotations) canData.binops))
                memo3
    in
    Interface
        { home = home
        , values = values
        , unions = restrictUnions canData.exports unions
        , aliases = restrictAliases canData.exports aliases
        , binops = binops
        }



-- ====== NORMAL FORM ======


{-| The one use kept for each alias without arguments, a `Can.TAlias` with a
`Holey` body in normal form, by the alias's home and name.
-}
type alias Memo =
    Dict ( String, String ) (Can.Type Name)


{-| Returns `dict` with `f` applied to each value in key order, threading the
memo.
-}
normaliseDict : (Name -> a -> Memo -> ( a, Memo )) -> Dict Name a -> Memo -> ( Dict Name a, Memo )
normaliseDict f dict memo =
    Dict.foldl
        (\k v ( acc, m ) ->
            let
                ( v1, m1 ) =
                    f k v m
            in
            ( Dict.insert k v1 acc, m1 )
        )
        ( Dict.empty, memo )
        dict


{-| Puts an alias declaration of the module `own` in normal form. The body of one
without parameters is the body every use of it is given.
-}
normaliseAlias : ModuleName.Canonical -> Name -> Can.Alias -> Memo -> ( Can.Alias, Memo )
normaliseAlias own name (Can.Alias vars body) memo =
    case vars of
        [] ->
            case normaliseType own True (Can.TAlias own name [] (Can.Holey body)) memo of
                ( Can.TAlias _ _ _ (Can.Holey body1), memo1 ) ->
                    ( Can.Alias [] body1, memo1 )

                ( _, memo1 ) ->
                    ( Can.Alias [] body, memo1 )

        _ ->
            normaliseType own True body memo
                |> Tuple.mapFirst (Can.Alias vars)


{-| Puts the constructor arguments of a custom type in normal form.
-}
normaliseUnion : ModuleName.Canonical -> Name -> Can.Union -> Memo -> ( Can.Union, Memo )
normaliseUnion own _ (Can.Union u) memo =
    let
        ( alts, memo1 ) =
            normaliseList
                (\(Can.Ctor c) m ->
                    normaliseList (normaliseType own True) c.args m
                        |> Tuple.mapFirst (\args -> Can.Ctor { c | args = args })
                )
                u.alts
                memo
    in
    ( Can.Union { u | alts = alts }, memo1 )


{-| Puts an annotation's type in normal form.
-}
normaliseAnnotation : ModuleName.Canonical -> Name -> Can.Annotation Name -> Memo -> ( Can.Annotation Name, Memo )
normaliseAnnotation own _ (Can.Forall freeVars tipe) memo =
    normaliseType own True tipe memo
        |> Tuple.mapFirst (Can.Forall freeVars)


{-| Puts the type of an operator's function in normal form.
-}
normaliseBinop : ModuleName.Canonical -> Name -> Binop -> Memo -> ( Binop, Memo )
normaliseBinop own name (Binop data) memo =
    normaliseAnnotation own name data.annotation memo
        |> Tuple.mapFirst (\annotation -> Binop { data | annotation = annotation })


{-| Returns `list` with `f` applied to each element in order, threading the memo.
-}
normaliseList : (a -> Memo -> ( a, Memo )) -> List a -> Memo -> ( List a, Memo )
normaliseList f list memo =
    List.foldl
        (\x ( acc, m ) ->
            let
                ( x1, m1 ) =
                    f x m
            in
            ( x1 :: acc, m1 )
        )
        ( [], memo )
        list
        |> Tuple.mapFirst List.reverse


{-| Puts a type of the module `own` in normal form.

An arrow's slot becomes `Can.noArrow`. It holds the type checker's number for
the arrow, which changes with unrelated edits, and a module that imports the
type drops it.

A use of an alias without arguments becomes the memo's use of that alias, or,
the first time the alias is met, is put in normal form and remembered. A use of
an alias with arguments keeps its body as it is written, `Holey` or `Filled`.

A record field's index orders the arguments of a record alias's constructor,
which an importing module reads from the declaring module's interface.
`keepIndices` says whether to keep them. They are kept for this module's own
types and are 0 inside another module's alias, where they are never read: a type
that was written has them there and a type that was inferred does not, and the
two must not differ.

-}
normaliseType : ModuleName.Canonical -> Bool -> Can.Type Name -> Memo -> ( Can.Type Name, Memo )
normaliseType own keepIndices tipe memo =
    let
        go : Can.Type Name -> Memo -> ( Can.Type Name, Memo )
        go =
            normaliseType own keepIndices
    in
    case tipe of
        Can.TLambda _ a b ->
            let
                ( a1, memo1 ) =
                    go a memo

                ( b1, memo2 ) =
                    go b memo1
            in
            ( Can.tLambda a1 b1, memo2 )

        Can.TVar _ ->
            ( tipe, memo )

        Can.TType home name args ->
            case args of
                [] ->
                    ( tipe, memo )

                _ ->
                    normaliseList go args memo
                        |> Tuple.mapFirst (Can.TType home name)

        Can.TRecord fields ext ->
            normaliseDict
                (\_ (Can.FieldType index fieldType) m ->
                    go fieldType m
                        |> Tuple.mapFirst
                            (Can.FieldType
                                (if keepIndices then
                                    index

                                 else
                                    0
                                )
                            )
                )
                fields
                memo
                |> Tuple.mapFirst (\fields1 -> Can.TRecord fields1 ext)

        Can.TUnit ->
            ( tipe, memo )

        Can.TTuple a b maybeC ->
            let
                ( a1, memo1 ) =
                    go a memo

                ( b1, memo2 ) =
                    go b memo1
            in
            case maybeC of
                Nothing ->
                    ( Can.TTuple a1 b1 Nothing, memo2 )

                Just c ->
                    go c memo2
                        |> Tuple.mapFirst (\c1 -> Can.TTuple a1 b1 (Just c1))

        Can.TAlias home name [] aliasType ->
            let
                key : ( String, String )
                key =
                    ( ModuleName.toComparableCanonical home, name )
            in
            case Dict.get key memo of
                Just use ->
                    ( use, memo )

                Nothing ->
                    let
                        ( body, memo1 ) =
                            normaliseType own (home == own) (unfilled aliasType) memo

                        use : Can.Type Name
                        use =
                            Can.TAlias home name [] (Can.Holey body)
                    in
                    ( use, Dict.insert key use memo1 )

        Can.TAlias home name args aliasType ->
            let
                ( args1, memo1 ) =
                    normaliseList
                        (\( argName, arg ) m -> go arg m |> Tuple.mapFirst (Tuple.pair argName))
                        args
                        memo

                ( body, memo2 ) =
                    normaliseType own (keepIndices && home == own) (unfilled aliasType) memo1
            in
            ( Can.TAlias home
                name
                args1
                (case aliasType of
                    Can.Holey _ ->
                        Can.Holey body

                    Can.Filled _ ->
                        Can.Filled body
                )
            , memo2
            )


{-| Returns an alias's body, `Holey` or `Filled`.
-}
unfilled : Can.AliasType Name -> Can.Type Name
unfilled aliasType =
    case aliasType of
        Can.Holey body ->
            body

        Can.Filled body ->
            body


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



-- ====== PACKED INTERFACES ======


{-| An interface with each type replaced by the id of its row in a type table,
and the table's rows.

The ids depend only on the structure of the interface's types, so two
interfaces in normal form are equal exactly when their packed forms are, and
comparing those takes time linear in the number of distinct types. Comparing the
interfaces with `==` would walk every alias body at every use.

-}
type alias Packed =
    { rows : List TypeTable.Entry
    , home : Pkg.Name
    , values : Dict Name PackedAnnotation
    , unions : Dict Name PackedUnion
    , aliases : Dict Name PackedAlias
    , binops : Dict Name PackedBinop
    }


{-| An annotation: its type variables and the id of its type.
-}
type alias PackedAnnotation =
    { freeVars : Can.FreeVars
    , tipe : Int
    }


{-| A custom type: the tag of its visibility, and its declaration.
-}
type alias PackedUnion =
    { visibility : Int
    , vars : List Name
    , alts : List PackedCtor
    , numAlts : Int
    , opts : Can.CtorOpts
    }


{-| A constructor, with the ids of its argument types.
-}
type alias PackedCtor =
    { name : Name
    , index : Index.ZeroBased
    , numArgs : Int
    , args : List Int
    }


{-| A type alias: the tag of its visibility, its parameters and the id of its
body.
-}
type alias PackedAlias =
    { visibility : Int
    , vars : List Name
    , body : Int
    }


{-| An operator, with its function's annotation packed.
-}
type alias PackedBinop =
    { name : Name
    , annotation : PackedAnnotation
    , associativity : Binop.Associativity
    , precedence : Binop.Precedence
    }


{-| Tells whether two interfaces are equal.

Each is packed with a builder of its own. One builder for both would be wrong:
it gives every use of an alias the id of the first body it saw, so a changed
alias body in the second interface would go unnoticed.

-}
same : Interface -> Interface -> Bool
same a b =
    Tuple.first (pack a) == Tuple.first (pack b)


{-| Packs an interface, with the builder that holds its types.

The types are interned with `TypeTable.internShared`, so they must be in the
normal form `fromModule` gives them. An interface read back from its encoding
has it too.

-}
pack : Interface -> ( Packed, TypeTable.Builder )
pack (Interface i) =
    let
        ( values, b1 ) =
            packDict packAnnotation i.values TypeTable.empty

        ( unions, b2 ) =
            packDict packUnion i.unions b1

        ( aliases, b3 ) =
            packDict packAlias i.aliases b2

        ( binops, b4 ) =
            packDict packBinop i.binops b3
    in
    ( { rows = TypeTable.rows b4
      , home = i.home
      , values = values
      , unions = unions
      , aliases = aliases
      , binops = binops
      }
    , b4
    )


{-| Returns `dict` with each value packed by `f`, in key order.
-}
packDict : (a -> TypeTable.Builder -> ( b, TypeTable.Builder )) -> Dict Name a -> TypeTable.Builder -> ( Dict Name b, TypeTable.Builder )
packDict f dict builder =
    Dict.foldl
        (\k v ( acc, b ) ->
            let
                ( v1, b1 ) =
                    f v b
            in
            ( Dict.insert k v1 acc, b1 )
        )
        ( Dict.empty, builder )
        dict


{-| Returns `list` with each element packed by `f`, in order.
-}
packList : (a -> TypeTable.Builder -> ( b, TypeTable.Builder )) -> List a -> TypeTable.Builder -> ( List b, TypeTable.Builder )
packList f list builder =
    List.foldl
        (\x ( acc, b ) ->
            let
                ( x1, b1 ) =
                    f x b
            in
            ( x1 :: acc, b1 )
        )
        ( [], builder )
        list
        |> Tuple.mapFirst List.reverse


{-| Packs an annotation.
-}
packAnnotation : Can.Annotation Name -> TypeTable.Builder -> ( PackedAnnotation, TypeTable.Builder )
packAnnotation (Can.Forall freeVars tipe) builder =
    TypeTable.internShared tipe builder
        |> Tuple.mapFirst (\id -> { freeVars = freeVars, tipe = id })


{-| Packs a custom type, with visibility tag 0 for open, 1 for closed and 2 for
private.
-}
packUnion : Union -> TypeTable.Builder -> ( PackedUnion, TypeTable.Builder )
packUnion union builder =
    let
        (Can.Union u) =
            extractUnion union

        ( alts, builder1 ) =
            packList
                (\(Can.Ctor c) b ->
                    packList TypeTable.internShared c.args b
                        |> Tuple.mapFirst (\args -> { name = c.name, index = c.index, numArgs = c.numArgs, args = args })
                )
                u.alts
                builder
    in
    ( { visibility =
            case union of
                OpenUnion _ ->
                    0

                ClosedUnion _ ->
                    1

                PrivateUnion _ ->
                    2
      , vars = u.vars
      , alts = alts
      , numAlts = u.numAlts
      , opts = u.opts
      }
    , builder1
    )


{-| Packs a type alias, with visibility tag 0 for public and 1 for private.
-}
packAlias : Alias -> TypeTable.Builder -> ( PackedAlias, TypeTable.Builder )
packAlias alias_ builder =
    let
        (Can.Alias vars body) =
            extractAlias alias_
    in
    TypeTable.internShared body builder
        |> Tuple.mapFirst
            (\id ->
                { visibility =
                    case alias_ of
                        PublicAlias _ ->
                            0

                        PrivateAlias _ ->
                            1
                , vars = vars
                , body = id
                }
            )


{-| Packs an operator.
-}
packBinop : Binop -> TypeTable.Builder -> ( PackedBinop, TypeTable.Builder )
packBinop (Binop data) builder =
    packAnnotation data.annotation builder
        |> Tuple.mapFirst
            (\annotation ->
                { name = data.name
                , annotation = annotation
                , associativity = data.associativity
                , precedence = data.precedence
                }
            )


{-| Gives the collector every string the body of a packed interface writes. The
strings of the type table are collected by `TypeTable.collectStrings`.
-}
collectStrings : Packed -> StringTable.Collector -> StringTable.Collector
collectStrings packed acc0 =
    let
        addAll : List Name -> StringTable.Collector -> StringTable.Collector
        addAll names acc =
            List.foldl StringTable.add acc names

        addAnnotation : PackedAnnotation -> StringTable.Collector -> StringTable.Collector
        addAnnotation annotation acc =
            addAll (Dict.keys annotation.freeVars) acc

        withValues : StringTable.Collector
        withValues =
            Dict.foldl (\name annotation acc -> addAnnotation annotation (StringTable.add name acc))
                (Pkg.collectStringsFromName packed.home acc0)
                packed.values

        withUnions : StringTable.Collector
        withUnions =
            Dict.foldl
                (\name union acc ->
                    addAll (List.map .name union.alts) (addAll union.vars (StringTable.add name acc))
                )
                withValues
                packed.unions

        withAliases : StringTable.Collector
        withAliases =
            Dict.foldl (\name alias_ acc -> addAll alias_.vars (StringTable.add name acc)) withUnions packed.aliases
    in
    Dict.foldl
        (\op binop acc -> addAnnotation binop.annotation (StringTable.add binop.name (StringTable.add op acc)))
        withAliases
        packed.binops



-- ====== ENCODERS and DECODERS ======


{-| Encodes an interface as `interfaceFormatVersion`, a string table, a type
table, and then its package, its values, custom types, type aliases and
operators, each of the last four as a dictionary keyed by name. Every name is
written as an index into the string table, and every type as a reference into
the type table.

The types must be in the normal form `fromModule` gives them (see `pack`).

-}
interfaceEncoder : Interface -> Bytes.Encode.Encoder
interfaceEncoder interface =
    let
        ( packed, builder ) =
            pack interface

        strings : StringTable
        strings =
            StringTable.collectAll
                |> TypeTable.collectStrings builder
                |> collectStrings packed
                |> StringTable.collected
                |> StringTable.build

        types : TypeTable.TypeTable
        types =
            TypeTable.freeze builder

        name : Name -> Bytes.Encode.Encoder
        name =
            StringTable.string strings

        annotation : PackedAnnotation -> Bytes.Encode.Encoder
        annotation a =
            Bytes.Encode.sequence
                [ Can.freeVarsEncoderS strings a.freeVars
                , TypeTable.reference types a.tipe
                ]
    in
    Bytes.Encode.sequence
        [ Bytes.Encode.unsignedInt8 interfaceFormatVersion
        , StringTable.tableEncoder strings
        , TypeTable.encoder strings types
        , Pkg.nameEncoderS strings packed.home
        , BE.stdDict name annotation packed.values
        , BE.stdDict name (unionEncoder name (TypeTable.reference types)) packed.unions
        , BE.stdDict name
            (\alias_ ->
                Bytes.Encode.sequence
                    [ Bytes.Encode.unsignedInt8 alias_.visibility
                    , BE.list name alias_.vars
                    , TypeTable.reference types alias_.body
                    ]
            )
            packed.aliases
        , BE.stdDict name
            (\binop ->
                Bytes.Encode.sequence
                    [ name binop.name
                    , annotation binop.annotation
                    , Binop.associativityEncoder binop.associativity
                    , Binop.precedenceEncoder binop.precedence
                    ]
            )
            packed.binops
        ]


{-| Encodes a custom type as its one-byte visibility tag, 0 for open, 1 for
closed and 2 for private, its parameters, its constructors, the number of
constructors and its `Can.CtorOpts`. `name` writes a name and `reference` the id
of a type.
-}
unionEncoder : (Name -> Bytes.Encode.Encoder) -> (Int -> Bytes.Encode.Encoder) -> PackedUnion -> Bytes.Encode.Encoder
unionEncoder name reference union =
    Bytes.Encode.sequence
        [ Bytes.Encode.unsignedInt8 union.visibility
        , BE.list name union.vars
        , BE.list
            (\c ->
                Bytes.Encode.sequence
                    [ name c.name
                    , Index.zeroBasedEncoder c.index
                    , BE.int c.numArgs
                    , BE.list reference c.args
                    ]
            )
            union.alts
        , BE.int union.numAlts
        , Can.ctorOptsEncoder union.opts
        ]


{-| A decoder for an interface as `interfaceEncoder` writes it. It fails on an
interface stored in another format version, and on a visibility tag
`interfaceEncoder` does not write. Each distinct type is decoded once, and every
use of it is that one object.
-}
interfaceDecoder : Bytes.Decode.Decoder Interface
interfaceDecoder =
    formatVersionDecoder
        |> Bytes.Decode.andThen (\() -> StringTable.tableDecoder)
        |> Bytes.Decode.andThen
            (\strings ->
                TypeTable.decoder strings
                    |> Bytes.Decode.andThen (\types -> bodyDecoder strings (TypeTable.refDecoder types))
            )


{-| A decoder for the part of an interface that follows its two tables, reading
strings with `strings` and types with `tipe`.
-}
bodyDecoder : StringTable -> Bytes.Decode.Decoder (Can.Type Name) -> Bytes.Decode.Decoder Interface
bodyDecoder strings tipe =
    let
        name : Bytes.Decode.Decoder Name
        name =
            StringTable.stringDec strings

        annotation : Bytes.Decode.Decoder (Can.Annotation Name)
        annotation =
            Bytes.Decode.map2 Can.Forall (Can.freeVarsDecoderS strings) tipe
    in
    Bytes.Decode.map5 (\home_ values_ unions_ aliases_ binops_ -> Interface { home = home_, values = values_, unions = unions_, aliases = aliases_, binops = binops_ })
        (Pkg.nameDecoderS strings)
        (BD.stdDict name annotation)
        (BD.stdDict name (unionDecoder name tipe))
        (BD.stdDict name (aliasDecoder name tipe))
        (BD.stdDict name
            (Bytes.Decode.map4
                (\name_ annotation_ associativity precedence ->
                    Binop { name = name_, annotation = annotation_, associativity = associativity, precedence = precedence }
                )
                name
                annotation
                Binop.associativityDecoder
                Binop.precedenceDecoder
            )
        )


{-| A decoder for a custom type as `unionEncoder` writes it, reading a name with
`name` and a type with `tipe`. It fails on a tag other than 0, 1 or 2.
-}
unionDecoder : Bytes.Decode.Decoder Name -> Bytes.Decode.Decoder (Can.Type Name) -> Bytes.Decode.Decoder Union
unionDecoder name tipe =
    let
        declaration : Bytes.Decode.Decoder Can.Union
        declaration =
            Bytes.Decode.map4 (\vars alts numAlts opts -> Can.Union { vars = vars, alts = alts, numAlts = numAlts, opts = opts })
                (BD.list name)
                (BD.list
                    (Bytes.Decode.map4 (\name_ index numArgs args -> Can.Ctor { name = name_, index = index, numArgs = numArgs, args = args })
                        name
                        Index.zeroBasedDecoder
                        BD.int
                        (BD.list tipe)
                    )
                )
                BD.int
                Can.ctorOptsDecoder
    in
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\tag ->
                case tag of
                    0 ->
                        Bytes.Decode.map OpenUnion declaration

                    1 ->
                        Bytes.Decode.map ClosedUnion declaration

                    2 ->
                        Bytes.Decode.map PrivateUnion declaration

                    _ ->
                        Bytes.Decode.fail
            )


{-| A decoder for a type alias as `interfaceEncoder` writes it: a one-byte
visibility tag, 0 for public and 1 for private, its parameters and its body. It
fails on another tag.
-}
aliasDecoder : Bytes.Decode.Decoder Name -> Bytes.Decode.Decoder (Can.Type Name) -> Bytes.Decode.Decoder Alias
aliasDecoder name tipe =
    let
        declaration : Bytes.Decode.Decoder Can.Alias
        declaration =
            Bytes.Decode.map2 Can.Alias (BD.list name) tipe
    in
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\tag ->
                case tag of
                    0 ->
                        Bytes.Decode.map PublicAlias declaration

                    1 ->
                        Bytes.Decode.map PrivateAlias declaration

                    _ ->
                        Bytes.Decode.fail
            )


{-| The version of the binary format of interfaces, written as the first byte
of an interface. It must change with any change to the layout of the canonical
types and declarations they hold, so that an interface stored in an older layout
(in a module's `.eci`, `i.dat`, `d.dat` or a package's artifacts) fails to decode
rather than decoding into the wrong values. `Builder.Deps.Details`'s
`detailsFormatVersion` changes with it.

Version 2 added the string table and the type table.

-}
interfaceFormatVersion : Int
interfaceFormatVersion =
    2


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


{-| Encodes a dependency interface as a one-byte tag, 0 for `Public` and 1 for
`Private`, and an interface as `interfaceEncoder` writes it. That of a `Private`
one has no values and no operators, and calls every custom type open and every
alias public, which the decoder drops again.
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
                , interfaceEncoder
                    (Interface
                        { home = pkg
                        , values = Dict.empty
                        , unions = Dict.map (\_ -> OpenUnion) unions
                        , aliases = Dict.map (\_ -> PublicAlias) aliases
                        , binops = Dict.empty
                        }
                    )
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
                        Bytes.Decode.map private interfaceDecoder

                    _ ->
                        Bytes.Decode.fail
            )
