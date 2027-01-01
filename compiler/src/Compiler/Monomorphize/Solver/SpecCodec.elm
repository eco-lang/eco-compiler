module Compiler.Monomorphize.Solver.SpecCodec exposing
    ( Row(..), Ctx, Tables, emptyTables, tablesOf, badRow
    , addRow, addString, filingRow, memberRows
    , Item, encodeItem
    , Val(..), importRow, importRowWith, importRowsFor, importRowsWith, isOpenRow, plainRow
    , Env, Decoded, decodeItem
    , Acc, encodeWith, typeE, memberE, specE, lambdaE, nodeE, exprE, paramE, containerE, stampE, homeE, str, int, bool, lst, may
    , typeD, memberD, specD, lambdaD, nodeD, exprD, paramD, containerD, stampD, homeD, strD, intD, boolD, mayD
    , rowEncoder, rowDecoder, u, listE, listD, tok, stringE, stringD, wideE, wideD
    , globalIn, namesIn, globalNamed, isMember, memberHashOf
    )

{-| Lets a build take a specialized node from the state file of an earlier build
(`Compiler.Monomorphize.Solver.SpecState`) in place of translating it again.
This module defines the stored form of one finished work item, and reads it back
into a run whose numbers are different.

A finished item is a node with the type its spec ended with and the writes its
translation made to tables of the run. It holds numbers that mean something only
in that run: `SpecId`s, member ids, type variables, closure numbers and
source-lambda ids. The stored form replaces them.

The types of an item and the members of its lambda sets are _rows_ (`Row`) of
one table for each section of the file (`SpecState.Section`), which has the
specs of one module. A row names the rows it is made of by their index:

  - a type names its parts, and its lambda sets name their members;
  - a member is written by its key (`Engine.MemberKey`), and a source lambda by
    its holder name (`MonoKeys`);
  - most type variables are written by their number within the item, their
    constraint and the class the type checker gave them (`Row`).

The node itself is a _blob_ of bytes. It names rows, strings and specs by
numbers of the item's own, given in the order the encoder meets them, and the
item keeps the lists that lead from those numbers to the section's tables
(`Item`), and for a spec to its place in the section.
So a blob does not depend on where its rows are in the tables, and can be copied
from one file to the next without being decoded.

Closures are numbered within the item in the order they are first mentioned, and
`Env.uidOf` gives each its number in the run that reads the item. Source
positions are left out and come back as `A.zero`.

A row gets its index when it is first met, after the rows it is made of, and the
members of a set are written in the order of their stable keys
(`MonoKeys.memberKey`), not of their ids.

The encoders and decoders repeat the same tag numbers by hand. A change of the
layout needs a new `SpecState.formatVersion`.


# Tables

@docs Row, Ctx, Tables, emptyTables, tablesOf, badRow
@docs addRow, addString, filingRow, memberRows


# Writing an item

@docs Item, encodeItem


# Reading rows and items

The decoders of this module are in the style of `Bytes.Decode`. The modules of `Compiler.Facts` read their files with them. The state file and
the definitions file are read with the decoders of the same names in `Compiler.Monomorphize.Solver.SpecDecode`, which are faster and read the
same bytes to the same values. Whoever changes a decoder here changes the one there. When no module reads with the decoders here, they go.

@docs Val, importRow, importRowWith, importRowsFor, importRowsWith, isOpenRow, plainRow
@docs Env, Decoded, decodeItem


# Parts of an item

For a module that stores something else than a node in the same form (`Compiler.Facts.Rows`).

@docs Acc, encodeWith, typeE, memberE, specE, lambdaE, nodeE, exprE, paramE, containerE, stampE, homeE, str, int, bool, lst, may
@docs typeD, memberD, specD, lambdaD, nodeD, exprD, paramD, containerD, stampD, homeD, strD, intD, boolD, mayD


# Bytes

@docs rowEncoder, rowDecoder, u, listE, listD, tok, stringE, stringD, wideE, wideD


# What a row names

@docs globalIn, namesIn, globalNamed, isMember, memberHashOf

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DTest
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Monomorphize.Solver.Engine as Engine exposing (MonoKeys, S)
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)
import Set
import Utils.Bytes.Decode as UD
import Utils.Bytes.Encode as UE



-- ====== TABLES ======


{-| A type, a lambda-set member or a lambda family. `Row` holds a tag that says
what it is, then its numbers, its strings (by index) and the rows it is made of
(by index).

    0 .. 5   Int, Float, Bool, Char, String, ()   at these indexes in every table
    6        a type variable                      numbers: its number, constraint, class
    7        List                                 rows: the element
    8        a tuple                              rows: the elements
    10       a record                             strings: field names; rows: field types
    11       a custom type                        strings: as KeyGlobal; rows: arguments
    12       a function                           numbers: its lambda set, see below
                                                  rows: members, arguments, result
    20       KeyGlobal                            strings: author, project, module, name
    21       KeyCtor                              strings: as KeyGlobal
    22       KeyGround                            strings: as KeyGlobal; rows: the qualifier type
    23       KeyKernel                            strings: prefix, home, name
    24       KeyAccessor                          strings: field
    25       KeyPap                               numbers: argument count; strings: as KeyGlobal
    26       KeyLambda                            numbers: the signature's shape (SigParts)
                                                  strings: its names; rows: family, members
    27       a source lambda's own id             strings: holder
    28       a member by its hash                 numbers: the upper and lower half of its hash
                                                  (`Ctx.memberHashes`)
    30       a family                             numbers: tag; strings: holder
                                                  rows: the qualifier type
    31       something with no stable form        read as `VBad`

The constraint of a type variable is 0 for a boxed one and 1 for a number.
Constraint 2 marks the variable that stands for the boxed variables of a filing
type. The class is 0 for none, 1 number, 2 comparable, 3 appendable, 4
compappend.

The two numbers of a function are 0 and the code of a ⊤, 1 and the number of an
annotation variable, 2 and the size of a complete set, or 3 and the size of a
partial set. The code, the annotation variable and a family's tag are
zigzag-encoded, so that they are not negative.

-}
type Row
    = Row Int (List Int) (List Int) (List Int)


{-| What the encoder reads of the run: the registry, the recorded sources of
members and the recorded classes of type variables.

After the solver has ended, the keys of members are gone and only the hashes of them are left
(`lssMemberHashes` of the graph). With `memberHashes` a member is written by its hash.

A type variable that is left then is fixed by nothing. One that stands for any value is a boxed
value whatever its number, and which two of them are the same variable depends on how the build
came by its records: a build that reads two records from the state file gives each its own
variables, where a build that makes them shares one. So with `memberHashes` every such variable
is written as the one that stands for them all (`TypeIds.boxedMVarId`), as it is in the name of a
specialization (`Mono.specKeyType`) and in the types of a unit
(`Compiler.GenerateMlir.UnitRecord`).

-}
type alias Ctx =
    { reg : Mono.SpecializationRegistry
    , sources : Kv Int Engine.MemberSource
    , classes : Dict Int Vars.SuperType
    , memberHashes : Maybe (Dict Int Int)
    }


{-| The tables being filled. Each distinct row and string is in them once,
newest first in the lists. `typeOf`, `memberOf` and `familyOf` lead from the
run's types, member ids and family numbers to their rows; `typeOf` has only
types without a variable numbered in an item, whose row is the same for every
item. `keys` holds the memos of the stable keys.
-}
type alias Tables =
    { rowOf : Kv Row Int
    , rows : List Row
    , rowCount : Int
    , stringOf : Dict String Int
    , strings : List String
    , stringCount : Int
    , typeOf : Kv (Hashed Mono.MonoType) Int
    , memberOf : Dict Int Int
    , familyOf : Dict Int Int
    , keys : MonoKeys
    }


{-| Returns tables with only the rows of tags 0 to 5 (`Row`), at the indexes 0
to 5.
-}
emptyTables : MonoKeys -> Tables
emptyTables keys =
    List.foldl (\tag t -> Tuple.second (addRow (Row tag [] [] []) t))
        { rowOf = Kv.empty, rows = [], rowCount = 0, stringOf = Dict.empty, strings = [], stringCount = 0, typeOf = Kv.empty, memberOf = Dict.empty, familyOf = Dict.empty, keys = keys }
        [ 0, 1, 2, 3, 4, 5 ]


{-| Returns tables with these strings and rows, at the indexes they have in the lists. A
type that is added gets the row it has there, if it has one.
-}
tablesOf : List String -> List Row -> MonoKeys -> Tables
tablesOf strings rows keys =
    let
        withStrings : Tables
        withStrings =
            List.foldl (\s t -> Tuple.second (addString s t))
                { rowOf = Kv.empty, rows = [], rowCount = 0, stringOf = Dict.empty, strings = [], stringCount = 0, typeOf = Kv.empty, memberOf = Dict.empty, familyOf = Dict.empty, keys = keys }
                strings
    in
    List.foldl (\row t -> Tuple.second (addRow row t)) withStrings rows


{-| The row of something that has no stable form. It imports as `VBad`, and so
does a row that names it.
-}
badRow : Row
badRow =
    Row 31 [] [] []


{-| Returns the index of a row, adding it if it is new.
-}
addRow : Row -> Tables -> ( Int, Tables )
addRow row t =
    case Kv.get row t.rowOf of
        Just i ->
            ( i, t )

        Nothing ->
            ( t.rowCount, { t | rowOf = Kv.insert row t.rowCount t.rowOf, rows = row :: t.rows, rowCount = t.rowCount + 1 } )


{-| Returns the index of a string, adding it if it is new.
-}
addString : String -> Tables -> ( Int, Tables )
addString s t =
    case Dict.get s t.stringOf of
        Just i ->
            ( i, t )

        Nothing ->
            ( t.stringCount, { t | stringOf = Dict.insert s t.stringCount t.stringOf, strings = s :: t.strings, stringCount = t.stringCount + 1 } )


{-| Returns the indexes of the strings, adding those that are new.
-}
addStrings : List String -> Tables -> ( List Int, Tables )
addStrings ss t =
    case ss of
        [] ->
            ( [], t )

        s :: rest ->
            let
                ( i, t1 ) =
                    addString s t

                ( is, t2 ) =
                    addStrings rest t1
            in
            ( i :: is, t2 )


{-| Returns the index of the row with the strings `ss` and the rows `kids`,
which are already in the table, adding what is new.
-}
makeRow : Int -> List Int -> List String -> List Int -> Tables -> ( Int, Tables )
makeRow tag nums ss kids t =
    case addStrings ss t of
        ( is, t1 ) ->
            addRow (Row tag nums is kids) t1


{-| Returns the strings that name something defined in a module: author,
project, module and name.
-}
homeStrings : ModuleName.Canonical -> String -> List String
homeStrings (ModuleName.Canonical ( author, project ) moduleName) name =
    [ author, project, moduleName, name ]


{-| Returns the strings that name a global: author, project, module and name.
-}
globalStrings : TOpt.Global -> List String
globalStrings (TOpt.Global home name) =
    homeStrings home name



-- ====== TYPES AS ROWS ======


{-| The tables with the numbering of one item's type variables.
-}
type alias Scope =
    { t : Tables
    , vars : Dict Int Int
    , varCount : Int
    }


{-| Puts the tables of a result back into the scope they were taken from.
-}
within : ( a, Tables ) -> Scope -> ( a, Scope )
within ( a, t ) sc =
    ( a, { sc | t = t } )


{-| Returns the row of a type and whether it holds no type variable numbered in
the item, which makes the row the same in every item.
-}
typeRow : Ctx -> Mono.MonoType -> Scope -> ( Int, Bool, Scope )
typeRow ctx t sc =
    case t of
        Mono.MInt ->
            ( 0, True, sc )

        Mono.MFloat ->
            ( 1, True, sc )

        Mono.MBool ->
            ( 2, True, sc )

        Mono.MChar ->
            ( 3, True, sc )

        Mono.MString ->
            ( 4, True, sc )

        Mono.MUnit ->
            ( 5, True, sc )

        Mono.MVar id constraint ->
            varRow ctx (Id.toComparable id) constraint sc

        _ ->
            hashedRow ctx (Mono.hashChild t) sc


{-| Does what `typeRow` does for a type with parts, through the memo `typeOf`.
-}
hashedRow : Ctx -> Hashed Mono.MonoType -> Scope -> ( Int, Bool, Scope )
hashedRow ctx ht sc =
    case Kv.get ht sc.t.typeOf of
        Just i ->
            ( i, True, sc )

        Nothing ->
            let
                ( i, ground, sc1 ) =
                    compositeRow ctx (Hash.value ht) sc

                t1 : Tables
                t1 =
                    sc1.t
            in
            if ground then
                ( i, True, { sc1 | t = { t1 | typeOf = Kv.insert ht i t1.typeOf } } )

            else
                ( i, False, sc1 )


{-| Returns the row of a type variable, and whether it is the one that stands in
a filing type for the boxed variables (`Mono.specKeyType`). That one has an id
that no variable of the program has (`TypeIds.boxedMVarId`), so its row gives no
class, and it is not numbered in the item. After the solver has ended, every
variable that stands for any value is written as that one (`Ctx`).
-}
varRow : Ctx -> Int -> Mono.Constraint -> Scope -> ( Int, Bool, Scope )
varRow ctx raw constraint sc =
    let
        class : Int
        class =
            case Dict.get raw ctx.classes of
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

        c : Int
        c =
            case constraint of
                Mono.CEcoValue ->
                    0

                Mono.CNumber ->
                    1

        done : Bool -> ( ( Int, Tables ), Scope ) -> ( Int, Bool, Scope )
        done ground ( ( i, t ), sc1 ) =
            ( i, ground, { sc1 | t = t } )
    in
    if c == 0 && (raw == Id.toComparable TypeIds.boxedMVarId || (ctx.memberHashes /= Nothing && class == 0)) then
        done True ( addRow (Row 6 [ 0, 2, 0 ] [] []) sc.t, sc )

    else
        case Dict.get raw sc.vars of
            Just o ->
                done False ( addRow (Row 6 [ o, c, class ] [] []) sc.t, sc )

            Nothing ->
                done False
                    ( addRow (Row 6 [ sc.varCount, c, class ] [] []) sc.t
                    , { sc | vars = Dict.insert raw sc.varCount sc.vars, varCount = sc.varCount + 1 }
                    )


{-| Returns the rows of the types, and whether none holds a type variable
numbered in the item.
-}
childRows : Ctx -> List (Hashed Mono.MonoType) -> Scope -> ( List Int, Bool, Scope )
childRows ctx kids sc =
    case kids of
        [] ->
            ( [], True, sc )

        k :: rest ->
            let
                ( i, g1, sc1 ) =
                    typeRow ctx (Hash.value k) sc

                ( is, g2, sc2 ) =
                    childRows ctx rest sc1
            in
            ( i :: is, g1 && g2, sc2 )


{-| Adds the row of a type with parts, without looking in the memo. The result
is that of `typeRow`.
-}
compositeRow : Ctx -> Mono.MonoType -> Scope -> ( Int, Bool, Scope )
compositeRow ctx t sc =
    let
        finish : Int -> List Int -> List String -> List Int -> ( List Int, Bool, Scope ) -> ( Int, Bool, Scope )
        finish tag nums ss before ( kids, ground, sc1 ) =
            case within (makeRow tag nums ss (before ++ kids) sc1.t) sc1 of
                ( i, sc2 ) ->
                    ( i, ground, sc2 )
    in
    case t of
        Mono.MList inner ->
            finish 7 [] [] [] (childRows ctx [ inner ] sc)

        Mono.MTuple shape ->
            finish 8 [] [] [] (childRows ctx (Mono.tupleToList shape) sc)

        Mono.MRecord fields ->
            finish 10 [] (Dict.keys fields) [] (childRows ctx (Dict.values fields) sc)

        Mono.MCustom home name args ->
            finish 11 [] (homeStrings home name) [] (childRows ctx args sc)

        Mono.MFunction anno args ret ->
            case anno of
                Mono.LTop code ->
                    finish 12 [ 0, zigzag code ] [] [] (childRows ctx (args ++ [ ret ]) sc)

                Mono.LVar n ->
                    finish 12 [ 1, zigzag n ] [] [] (childRows ctx (args ++ [ ret ]) sc)

                Mono.LSet ms ->
                    case within (memberRows ctx ms sc.t) sc of
                        ( is, sc1 ) ->
                            finish 12 [ 2, List.length is ] [] is (childRows ctx (args ++ [ ret ]) sc1)

                Mono.LPartial ms ->
                    case within (memberRows ctx ms sc.t) sc of
                        ( is, sc1 ) ->
                            finish 12 [ 3, List.length is ] [] is (childRows ctx (args ++ [ ret ]) sc1)

        _ ->
            typeRow ctx t sc


{-| Returns the row of a filing type, the type a spec is registered under. The
numbering of type variables in it is its own, apart from that of any item.
-}
filingRow : Ctx -> Mono.MonoType -> Tables -> ( Int, Tables )
filingRow ctx t tables =
    case typeRow ctx t { t = tables, vars = Dict.empty, varCount = 0 } of
        ( i, _, sc ) ->
            ( i, sc.t )



-- ====== MEMBERS AS ROWS ======


{-| Returns the rows of a set's members in the order of their stable keys.
-}
memberRows : Ctx -> List Int -> Tables -> ( List Int, Tables )
memberRows ctx ms t0 =
    case ms of
        [ m ] ->
            Tuple.mapFirst List.singleton (memberRow ctx m t0)

        _ ->
            let
                keyOf : Int -> MonoKeys -> ( ( Int, Int ), MonoKeys )
                keyOf m ks =
                    case ctx.memberHashes of
                        Just hashes ->
                            ( ( Maybe.withDefault 0 (Dict.get m hashes), 0 ), ks )

                        Nothing ->
                            MonoKeys.memberKey ctx.reg m ks

                ( keyed, keys1 ) =
                    List.foldl
                        (\m ( acc, ks ) ->
                            case keyOf m ks of
                                ( k, ks1 ) ->
                                    ( ( k, m ) :: acc, ks1 )
                        )
                        ( [], t0.keys )
                        ms
            in
            memberRowsGo ctx (List.map Tuple.second (List.sort keyed)) { t0 | keys = keys1 }


{-| Returns the rows of the members in the order given.
-}
memberRowsGo : Ctx -> List Int -> Tables -> ( List Int, Tables )
memberRowsGo ctx ms t =
    case ms of
        [] ->
            ( [], t )

        m :: rest ->
            let
                ( i, t1 ) =
                    memberRow ctx m t

                ( is, t2 ) =
                    memberRowsGo ctx rest t1
            in
            ( i :: is, t2 )


{-| Returns the row of a member, through the memo `memberOf`.
-}
memberRow : Ctx -> Int -> Tables -> ( Int, Tables )
memberRow ctx mid t0 =
    case Dict.get mid t0.memberOf of
        Just i ->
            ( i, t0 )

        Nothing ->
            case memberRowNew ctx mid t0 of
                ( i, t1 ) ->
                    ( i, { t1 | memberOf = Dict.insert mid i t1.memberOf } )


{-| Adds the row of a member. A member id without a key is a source lambda's own
id and is written by its holder. The row of a member with no stable form is
`badRow`, or leads to it.
-}
memberRowNew : Ctx -> Int -> Tables -> ( Int, Tables )
memberRowNew ctx mid t0 =
    case ctx.memberHashes of
        Just hashes ->
            case Dict.get mid hashes of
                Just h ->
                    addRow (Row 28 [ h // 67108864, modBy 67108864 h ] [] []) t0

                Nothing ->
                    addRow badRow t0

        Nothing ->
            memberRowByKey ctx mid t0


memberRowByKey : Ctx -> Int -> Tables -> ( Int, Tables )
memberRowByKey ctx mid t0 =
    case Dict.get mid t0.keys.keyOf of
        Nothing ->
            case Dict.get mid t0.keys.holders of
                Just holder ->
                    makeRow 27 [] [ holder ] [] t0

                Nothing ->
                    addRow badRow t0

        Just key ->
            case key of
                Engine.KeyGlobal g ->
                    makeRow 20 [] (globalStrings g) [] t0

                Engine.KeyCtor g ->
                    makeRow 21 [] (globalStrings g) [] t0

                Engine.KeyGround g (Engine.QualType q) ->
                    case filingRow ctx (Hash.value q) t0 of
                        ( i, t1 ) ->
                            makeRow 22 [] (globalStrings g) [ i ] t1

                Engine.KeyGround _ (Engine.QualSpecId _) ->
                    addRow badRow t0

                Engine.KeyKernel _ _ ->
                    case Kv.get mid ctx.sources of
                        Just (Engine.SourceKernel ( prefix, home, name )) ->
                            makeRow 23 [] [ prefix, home, name ] [] t0

                        _ ->
                            addRow badRow t0

                Engine.KeyAccessor field ->
                    makeRow 24 [] [ field ] [] t0

                Engine.KeyPap g n ->
                    makeRow 25 [ n ] (globalStrings g) [] t0

                Engine.KeyLambda fk sig ->
                    lambdaRow ctx fk sig t0


{-| Returns the row of a lambda family. It is `badRow` when the lambda has no
holder or the family is qualified by a `SpecId`.
-}
familyRow : Ctx -> Engine.FamilyKey -> Tables -> ( Int, Tables )
familyRow ctx (Engine.FamilyKey raw qualifier tag) t0 =
    case ( Dict.get raw t0.keys.holders, qualifier ) of
        ( Just holder, Engine.QualType q ) ->
            case filingRow ctx (Hash.value q) t0 of
                ( i, t1 ) ->
                    makeRow 30 [ zigzag tag ] [ holder ] [ i ] t1

        _ ->
            addRow badRow t0


{-| Returns the row of a family given its number, through the memo `familyOf`.
-}
familyNumberRow : Ctx -> Int -> Tables -> ( Int, Tables )
familyNumberRow ctx fam t0 =
    case Dict.get fam t0.familyOf of
        Just i ->
            ( i, t0 )

        Nothing ->
            case Dict.get fam t0.keys.familyKeyOf of
                Just fk ->
                    case familyRow ctx fk t0 of
                        ( i, t1 ) ->
                            ( i, { t1 | familyOf = Dict.insert fam i t1.familyOf } )

                Nothing ->
                    addRow badRow t0


{-| What the walk of a capture signature has gathered, newest first: the shape,
the names and, in `kids`, the rows of the members after that of the family.

The shape has for each entry the number of its tokens. After it comes, for each
token, 0 if it is unknown, 3 if it is a set variable, or 1 for a complete and 2
for a partial set followed by the size of the set.

-}
type alias SigParts =
    { shape : List Int
    , names : List String
    , kids : List Int
    , t : Tables
    }


{-| Adds the row of a lambda instance, given its family and its capture
signature. It is `badRow` when the signature cannot be parsed.
-}
lambdaRow : Ctx -> Engine.FamilyKey -> String -> Tables -> ( Int, Tables )
lambdaRow ctx fk sig t0 =
    let
        entries : Maybe (List Engine.CaptureSigEntry)
        entries =
            if sig == "" then
                Just []

            else
                Engine.parseCaptureSig sig

        token : Engine.SigToken -> SigParts -> SigParts
        token k p =
            case k of
                Engine.SigUnknown ->
                    { p | shape = 0 :: p.shape }

                Engine.SigVariable ->
                    { p | shape = 3 :: p.shape }

                Engine.SigSet partial ms ->
                    case sigMemberRows ctx ms p.t of
                        ( is, t1 ) ->
                            { p
                                | shape =
                                    List.length is
                                        :: (if partial then
                                                2

                                            else
                                                1
                                           )
                                        :: p.shape
                                , kids = List.foldl (::) p.kids is
                                , t = t1
                            }

        entry : Engine.CaptureSigEntry -> SigParts -> SigParts
        entry ( name, toks ) p =
            List.foldl token { p | shape = List.length toks :: p.shape, names = name :: p.names } toks
    in
    case entries of
        Nothing ->
            addRow badRow t0

        Just es ->
            case familyRow ctx fk t0 of
                ( fam, t1 ) ->
                    let
                        parts : SigParts
                        parts =
                            List.foldl entry { shape = [], names = [], kids = [ fam ], t = t1 } es
                    in
                    makeRow 26 (List.reverse parts.shape) (List.reverse parts.names) (List.reverse parts.kids) parts.t


{-| Returns the rows of a set in a capture signature, whose members can be
families, in the order of their stable keys.
-}
sigMemberRows : Ctx -> List Engine.SigMember -> Tables -> ( List Int, Tables )
sigMemberRows ctx ms t0 =
    let
        keyOf : Engine.SigMember -> MonoKeys -> ( ( Int, Int ), MonoKeys )
        keyOf m ks =
            case m of
                Engine.SigFamily fam ->
                    MonoKeys.familyNumberKey ctx.reg fam ks

                Engine.SigMember id ->
                    MonoKeys.memberKey ctx.reg id ks

        ( keyed, keys1 ) =
            List.foldl
                (\m ( acc, ks ) ->
                    case keyOf m ks of
                        ( k, ks1 ) ->
                            ( ( k, m ) :: acc, ks1 )
                )
                ( [], t0.keys )
                ms

        go : List ( ( Int, Int ), Engine.SigMember ) -> Tables -> ( List Int, Tables )
        go todo t =
            case todo of
                [] ->
                    ( [], t )

                ( _, m ) :: rest ->
                    let
                        ( i, t1 ) =
                            case m of
                                Engine.SigFamily fam ->
                                    familyNumberRow ctx fam t

                                Engine.SigMember id ->
                                    memberRow ctx id t

                        ( is, t2 ) =
                            go rest t1
                    in
                    ( i :: is, t2 )
    in
    go (List.sortBy Tuple.first keyed) { t0 | keys = keys1 }


{-| Maps an `Int` to one that is not negative: 0, -1, 1, -2 to 0, 1, 2, 3.
-}
zigzag : Int -> Int
zigzag n =
    if n >= 0 then
        2 * n

    else
        -2 * n - 1


{-| Undoes `zigzag`.
-}
unzigzag : Int -> Int
unzigzag z =
    if modBy 2 z == 0 then
        z // 2

    else
        -((z + 1) // 2)



-- ====== WRITING AN ITEM ======


{-| A finished work item, encoded. `rows`, `strings` and `specs` lead from the
numbers in `blob` to the tables and to the run's `SpecId`s.

`completed` is the row of the type the spec ended with, which `rows` has too.
`refs` are the numbers in `specs` of those that the node refers to, in the order in which it does.
`lambdas` is how many closures the item numbers and `uids` has the run's numbers
of them in that order. `vars` is how many type variables it numbers.

-}
type alias Item =
    { rows : List Int
    , strings : List Int
    , specs : List Int
    , refs : List Int
    , completed : Int
    , lambdas : Int
    , uids : List Int
    , vars : Int
    , blob : Bytes
    }


{-| The state of the encoder. `Acc` holds the encoders of the bytes so far,
newest first, and the numbers given so far.
-}
type Acc
    = Acc (List BE.Encoder) Walk


{-| The numbers given so far within an item: its type variables, rows, strings,
specs and closures, with the tables. The strings are not in the tables yet;
`encodeItem` adds them at the end.
-}
type alias Walk =
    { sc : Scope
    , rows : Links
    , strings : Dict String Int
    , stringsRev : List String
    , stringCount : Int
    , specs : Links
    , lambdas : Links
    }


{-| Numbers from 0 given in the order things are first met. `of_` leads from a
thing to its number, and `rev` has the things, newest first.
-}
type alias Links =
    { of_ : Dict Int Int
    , rev : List Int
    , count : Int
    }


{-| The numbering with nothing numbered.
-}
noLinks : Links
noLinks =
    { of_ = Dict.empty, rev = [], count = 0 }


{-| Returns the number of `x`, giving it the next one if it has none.
-}
link : Int -> Links -> ( Int, Links )
link x l =
    case Dict.get x l.of_ of
        Just i ->
            ( i, l )

        Nothing ->
            ( l.count, { of_ = Dict.insert x l.count l.of_, rev = x :: l.rev, count = l.count + 1 } )


{-| Encodes the node of a finished item, the type the registry has for it, and
the writes its translation made to tables of the run. Rows and strings that are
new are added to the tables.
-}
encodeItem : Ctx -> Mono.MonoNode -> Mono.MonoType -> List Engine.LoopWrite -> Tables -> ( Item, Tables )
encodeItem ctx node completed writes t0 =
    let
        (Acc out1 w1) =
            nodeE ctx node (Acc [] { sc = { t = t0, vars = Dict.empty, varCount = 0 }, rows = noLinks, strings = Dict.empty, stringsRev = [], stringCount = 0, specs = noLinks, lambdas = noLinks })

        (Acc out2 w2) =
            typeE ctx completed (Acc out1 w1)

        ( writes1, keys1 ) =
            canonicalWrites ctx writes w2.sc.t.keys

        ( completedRow, _, sc2 ) =
            typeRow ctx completed w2.sc

        t2 : Tables
        t2 =
            sc2.t

        (Acc out w) =
            lst (writeE ctx) writes1 (Acc out2 { w2 | sc = { sc2 | t = { t2 | keys = keys1 } } })

        ( strings, tables ) =
            addStrings (List.reverse w.stringsRev) w.sc.t
    in
    ( { rows = List.reverse w.rows.rev
      , strings = strings
      , specs = List.reverse w.specs.rev
      , refs = refsOf node w.specs
      , completed = completedRow
      , lambdas = w.lambdas.count
      , uids = List.reverse w.lambdas.rev
      , vars = w.sc.varCount
      , blob = BE.encode (BE.sequence (List.reverse out))
      }
    , tables
    )


{-| Encodes what `write` adds to an empty blob. The item's `completed` and `refs` say nothing.
-}
encodeWith : (Acc -> Acc) -> Tables -> ( Item, Tables )
encodeWith write t0 =
    let
        (Acc out w) =
            write (Acc [] { sc = { t = t0, vars = Dict.empty, varCount = 0 }, rows = noLinks, strings = Dict.empty, stringsRev = [], stringCount = 0, specs = noLinks, lambdas = noLinks })

        ( strings, tables ) =
            addStrings (List.reverse w.stringsRev) w.sc.t
    in
    ( { rows = List.reverse w.rows.rev
      , strings = strings
      , specs = List.reverse w.specs.rev
      , refs = []
      , completed = 0
      , lambdas = w.lambdas.count
      , uids = List.reverse w.lambdas.rev
      , vars = w.sc.varCount
      , blob = BE.encode (BE.sequence (List.reverse out))
      }
    , tables
    )


{-| Returns the numbers of the specs that the node refers to, in the order in which it does,
without repeats.
-}
refsOf : Mono.MonoNode -> Links -> List Int
refsOf node specs =
    List.foldl
        (\specId (( seen, acc ) as same) ->
            if Set.member specId seen then
                same

            else
                case Dict.get specId specs.of_ of
                    Just i ->
                        ( Set.insert specId seen, i :: acc )

                    Nothing ->
                        same
        )
        ( Set.empty, [] )
        (Contribution.refsInOrder node)
        |> Tuple.second
        |> List.reverse


{-| Returns the writes without repeats: tied members in the order of their stable
keys, then ports by key.
-}
canonicalWrites : Ctx -> List Engine.LoopWrite -> MonoKeys -> ( List Engine.LoopWrite, MonoKeys )
canonicalWrites ctx writes keys0 =
    let
        add : Engine.LoopWrite -> ( Dict ( Int, String, ( Int, Int ) ) Engine.LoopWrite, MonoKeys ) -> ( Dict ( Int, String, ( Int, Int ) ) Engine.LoopWrite, MonoKeys )
        add w ( acc, keys ) =
            case w of
                Engine.WroteMuTied mid ->
                    case MonoKeys.memberKey ctx.reg mid keys of
                        ( k, keys1 ) ->
                            ( Dict.insert ( 1, "", k ) w acc, keys1 )

                Engine.WrotePort reg ->
                    ( Dict.insert ( 2, reg.key, ( 0, 0 ) ) w acc, keys )
    in
    case writes of
        [] ->
            ( [], keys0 )

        [ _ ] ->
            ( writes, keys0 )

        _ ->
            List.foldl add ( Dict.empty, keys0 ) writes
                |> Tuple.mapFirst Dict.values


{-| Adds bytes to the blob.
-}
out_ : BE.Encoder -> Acc -> Acc
out_ e (Acc es w) =
    Acc (e :: es) w


{-| Writes a number that is not negative and is below 2^31, as a varint. It does
not check the range.
-}
u : Int -> BE.Encoder
u =
    UE.uintV


{-| Adds a number to the blob, as `u` writes it.
-}
n_ : Int -> Acc -> Acc
n_ n acc =
    out_ (UE.uintV n) acc


{-| Adds any `Int` to the blob: a small one as a varint, another as a string of
digits.
-}
int : Int -> Acc -> Acc
int i acc =
    if i > -500000000 && i < 500000000 then
        acc |> n_ 0 |> out_ (UE.sintV i)

    else
        acc |> n_ 1 |> str (String.fromInt i)


{-| Adds a `Bool` to the blob, as 1 or 0.
-}
bool : Bool -> Acc -> Acc
bool b acc =
    n_
        (if b then
            1

         else
            0
        )
        acc


{-| Adds a list to the blob: its length, then its elements.
-}
lst : (a -> Acc -> Acc) -> List a -> Acc -> Acc
lst f xs acc =
    List.foldl f (n_ (List.length xs) acc) xs


{-| Adds a `Maybe` to the blob: 0, or 1 and the value.
-}
may : (a -> Acc -> Acc) -> Maybe a -> Acc -> Acc
may f m acc =
    case m of
        Nothing ->
            n_ 0 acc

        Just x ->
            f x (n_ 1 acc)


{-| Adds a string to the blob, by its number in the item.
-}
str : String -> Acc -> Acc
str s (Acc es w) =
    case Dict.get s w.strings of
        Just i ->
            Acc (UE.uintV i :: es) w

        Nothing ->
            Acc (UE.uintV w.stringCount :: es) { w | strings = Dict.insert s w.stringCount w.strings, stringsRev = s :: w.stringsRev, stringCount = w.stringCount + 1 }


{-| Adds a type to the blob, by the number of its row in the item.
-}
typeE : Ctx -> Mono.MonoType -> Acc -> Acc
typeE ctx t (Acc es w) =
    case typeRow ctx t w.sc of
        ( i, _, sc ) ->
            rowLink i es { w | sc = sc }


{-| Adds a row to the blob by its number in the item, given its index in the
table.
-}
rowLink : Int -> List BE.Encoder -> Walk -> Acc
rowLink i es w =
    case Dict.get i w.rows.of_ of
        Just k ->
            Acc (UE.uintV k :: es) w

        Nothing ->
            case link i w.rows of
                ( k, rows ) ->
                    Acc (UE.uintV k :: es) { w | rows = rows }


{-| Adds a lambda-set member to the blob, by the number of its row in the item.
-}
memberE : Ctx -> Int -> Acc -> Acc
memberE ctx mid (Acc es w) =
    case within (memberRow ctx mid w.sc.t) w.sc of
        ( i, sc ) ->
            rowLink i es { w | sc = sc }


{-| Adds a spec to the blob, by its number in the item.
-}
specE : Int -> Acc -> Acc
specE sid (Acc es w) =
    case link sid w.specs of
        ( k, specs ) ->
            Acc (UE.uintV k :: es) { w | specs = specs }


{-| Adds a closure's id to the blob: its number in the item, then its module.
-}
lambdaE : Mono.LambdaId -> Acc -> Acc
lambdaE (Mono.AnonymousLambda home uid) (Acc es w) =
    case link uid w.lambdas of
        ( k, lambdas ) ->
            Acc (UE.uintV k :: es) { w | lambdas = lambdas } |> homeE home


{-| Adds a module name to the blob, as three strings.
-}
homeE : ModuleName.Canonical -> Acc -> Acc
homeE (ModuleName.Canonical ( author, project ) moduleName) acc =
    acc |> str author |> str project |> str moduleName


{-| Adds a source lambda to the blob, by its holder name. One with no holder is
written as `?`, which `srcLambdaD` does not find.
-}
srcLambdaE : TypeIds.SrcLambdaId -> Acc -> Acc
srcLambdaE lam ((Acc _ w) as acc) =
    str (Maybe.withDefault "?" (Dict.get (Id.toComparable lam) w.sc.t.keys.holders)) acc


{-| Adds a write to the blob.
-}
writeE : Ctx -> Engine.LoopWrite -> Acc -> Acc
writeE ctx w acc =
    case w of
        Engine.WroteMuTied mid ->
            acc |> n_ 1 |> memberE ctx mid

        Engine.WrotePort reg ->
            acc |> n_ 2 |> str reg.name |> str reg.key |> bool reg.incoming |> typeE ctx reg.payloadType


{-| Adds a node to the blob.
-}
nodeE : Ctx -> Mono.MonoNode -> Acc -> Acc
nodeE ctx node acc =
    case node of
        Mono.MonoDefine e t ->
            acc |> n_ 1 |> exprE ctx e |> typeE ctx t

        Mono.MonoTailFunc params e t ->
            acc |> n_ 2 |> lst (paramE ctx) params |> exprE ctx e |> typeE ctx t

        Mono.MonoCtor home shape t ->
            acc |> n_ 3 |> homeE home |> str shape.name |> int shape.tag |> lst (typeE ctx) shape.fieldTypes |> typeE ctx t

        Mono.MonoEnum home name tag t ->
            acc |> n_ 4 |> homeE home |> str name |> int tag |> typeE ctx t

        Mono.MonoExtern t ->
            acc |> n_ 5 |> typeE ctx t

        Mono.MonoManagerLeaf home t ->
            acc |> n_ 6 |> homeE home |> typeE ctx t

        Mono.MonoPortIncoming e t ->
            acc |> n_ 7 |> exprE ctx e |> typeE ctx t

        Mono.MonoPortOutgoing e t ->
            acc |> n_ 8 |> exprE ctx e |> typeE ctx t


{-| Adds a parameter to the blob: its name and type.
-}
paramE : Ctx -> ( String, Mono.MonoType ) -> Acc -> Acc
paramE ctx ( n, t ) acc =
    acc |> str n |> typeE ctx t


{-| Adds a named expression to the blob, such as a record field.
-}
namedE : Ctx -> ( String, Mono.MonoExpr ) -> Acc -> Acc
namedE ctx ( n, e ) acc =
    acc |> str n |> exprE ctx e


{-| Adds an expression to the blob, without its source position. A call whose
`CallInfo` is `Mono.defaultCallInfo` has a tag of its own and leaves that out.
-}
exprE : Ctx -> Mono.MonoExpr -> Acc -> Acc
exprE ctx expr acc =
    case expr of
        Mono.MonoLiteral lit t ->
            acc |> n_ 1 |> literalE lit |> typeE ctx t

        Mono.MonoVarLocal n t ->
            acc |> n_ 2 |> str n |> typeE ctx t

        Mono.MonoVarGlobal _ specId t ->
            acc |> n_ 3 |> specE specId |> typeE ctx t

        Mono.MonoVarKernel _ prefix home name t ->
            acc |> n_ 4 |> str prefix |> str home |> str name |> typeE ctx t

        Mono.MonoList _ es t ->
            acc |> n_ 5 |> lst (exprE ctx) es |> typeE ctx t

        Mono.MonoClosure info body t ->
            acc |> n_ 6 |> closureE ctx info |> exprE ctx body |> typeE ctx t

        Mono.MonoCall _ f args t info ->
            if info == Mono.defaultCallInfo then
                acc |> n_ 7 |> exprE ctx f |> lst (exprE ctx) args |> typeE ctx t

            else
                acc |> n_ 19 |> exprE ctx f |> lst (exprE ctx) args |> typeE ctx t |> callInfoE ctx info

        Mono.MonoTailCall n args t ->
            acc |> n_ 8 |> str n |> lst (namedE ctx) args |> typeE ctx t

        Mono.MonoIf branches final t ->
            acc |> n_ 9 |> lst (\( c, b ) a -> a |> exprE ctx c |> exprE ctx b) branches |> exprE ctx final |> typeE ctx t

        Mono.MonoLet d body t ->
            acc |> n_ 10 |> defE ctx d |> exprE ctx body |> typeE ctx t

        Mono.MonoDestruct (Mono.MonoDestructor n path dt) body t ->
            acc |> n_ 11 |> str n |> pathE ctx path |> typeE ctx dt |> exprE ctx body |> typeE ctx t

        Mono.MonoCase label root decider jumps t ->
            acc |> n_ 12 |> str label |> str root |> deciderE ctx decider |> lst (\( i, j ) a -> a |> int i |> exprE ctx j) jumps |> typeE ctx t

        Mono.MonoRecordCreate fields t ->
            acc |> n_ 13 |> lst (namedE ctx) fields |> typeE ctx t

        Mono.MonoRecordAccess rec n t ->
            acc |> n_ 14 |> exprE ctx rec |> str n |> typeE ctx t

        Mono.MonoRecordUpdate rec fields t ->
            acc |> n_ 15 |> exprE ctx rec |> lst (namedE ctx) fields |> typeE ctx t

        Mono.MonoTupleCreate _ shape t ->
            acc |> n_ 16 |> lst (exprE ctx) (Mono.tupleToList shape) |> typeE ctx t

        Mono.MonoUnit ->
            n_ 17 acc

        Mono.MonoAccessorValue _ n t ->
            acc |> n_ 18 |> str n |> typeE ctx t


{-| Adds a literal to the blob.
-}
literalE : Mono.Literal -> Acc -> Acc
literalE lit acc =
    case lit of
        Mono.LBool b ->
            acc |> n_ 1 |> bool b

        Mono.LInt i ->
            acc |> n_ 2 |> int i

        Mono.LFloat f ->
            acc |> n_ 3 |> out_ (UE.float f)

        Mono.LChar s ->
            acc |> n_ 4 |> str s

        Mono.LStr s ->
            acc |> n_ 5 |> str s


{-| Adds a local definition to the blob.
-}
defE : Ctx -> Mono.MonoDef -> Acc -> Acc
defE ctx d acc =
    case d of
        Mono.MonoDef n e ->
            acc |> n_ 1 |> str n |> exprE ctx e

        Mono.MonoTailDef n params body ->
            acc |> n_ 2 |> str n |> lst (paramE ctx) params |> exprE ctx body


{-| Adds the description of a closure to the blob.
-}
closureE : Ctx -> Mono.ClosureInfo -> Acc -> Acc
closureE ctx info acc =
    acc
        |> lambdaE info.lambdaId
        |> may srcLambdaE info.srcLambda
        |> may (memberE ctx) info.lssMember
        |> lst (\( n, ce, unboxed ) a -> a |> str n |> exprE ctx ce |> bool unboxed) info.captures
        |> lst (paramE ctx) info.params
        |> may kindE info.closureKind
        |> may (abiE ctx) info.captureAbi


{-| Adds a closure kind to the blob.
-}
kindE : Mono.ClosureKind -> Acc -> Acc
kindE (Mono.Known (Mono.ClosureKindId k)) acc =
    int k acc


{-| Adds a capture ABI to the blob.
-}
abiE : Ctx -> Mono.CaptureABI -> Acc -> Acc
abiE ctx abi acc =
    acc |> lst (typeE ctx) abi.captureTypes |> lst (typeE ctx) abi.paramTypes |> typeE ctx abi.returnType


{-| Adds the description of a call to the blob.
-}
callInfoE : Ctx -> Mono.CallInfo -> Acc -> Acc
callInfoE ctx info acc =
    acc
        |> n_
            (case info.callModel of
                Mono.FlattenedExternal ->
                    1

                Mono.StageCurried ->
                    2
            )
        |> lst int info.stageArities
        |> bool info.isSingleStageSaturated
        |> int info.initialRemaining
        |> lst int info.remainingStageArities
        |> may kindE info.closureKind
        |> may (abiE ctx) info.captureAbi
        |> may lambdaE info.fastEvaluator
        |> may specE info.fastEvaluatorSpec
        |> may int info.fastPapPrefix
        |> n_
            (case info.callKind of
                Mono.CallDirectKnownSegmentation ->
                    1

                Mono.CallDirectFlat ->
                    2

                Mono.CallGenericApply ->
                    3

                Mono.CallSegmentationUnknown ->
                    4
            )
        |> typeE ctx info.evaluatorReturnType
        |> may (typeE ctx) info.printType
        |> may int info.setArity
        |> may (stampE ctx) info.callbackStamp


{-| Adds a callback stamp to the blob.
-}
stampE : Ctx -> Mono.CallbackStamp -> Acc -> Acc
stampE ctx stamp acc =
    case stamp of
        Mono.CallbackLambda lid mspec types ->
            acc |> n_ 1 |> lambdaE lid |> may specE mspec |> lst (typeE ctx) types

        Mono.CallbackSpec specId ->
            acc |> n_ 2 |> specE specId

        Mono.CallbackPap specId types ->
            acc |> n_ 3 |> specE specId |> lst (typeE ctx) types


{-| Adds a container kind to the blob.
-}
containerE : Mono.ContainerKind -> Acc -> Acc
containerE kind acc =
    case kind of
        Mono.ListContainer ->
            n_ 1 acc

        Mono.Tuple2Container ->
            n_ 2 acc

        Mono.Tuple3Container ->
            n_ 3 acc

        Mono.CustomContainer n ->
            acc |> n_ 4 |> str n


{-| Adds a destructuring path to the blob, from the value it reads down to the
root.
-}
pathE : Ctx -> Mono.MonoPath -> Acc -> Acc
pathE ctx path acc =
    case path of
        Mono.MonoIndex i kind t rest ->
            acc |> n_ 1 |> int i |> containerE kind |> typeE ctx t |> pathE ctx rest

        Mono.MonoField n t rest ->
            acc |> n_ 2 |> str n |> typeE ctx t |> pathE ctx rest

        Mono.MonoUnbox t rest ->
            acc |> n_ 3 |> typeE ctx t |> pathE ctx rest

        Mono.MonoRoot n t ->
            acc |> n_ 4 |> str n |> typeE ctx t


{-| Adds a decision-tree path to the blob, from the value it reads down to the
root.
-}
dtPathE : Ctx -> Mono.MonoDtPath -> Acc -> Acc
dtPathE ctx path acc =
    case path of
        Mono.DtRoot n t ->
            acc |> n_ 1 |> str n |> typeE ctx t

        Mono.DtIndex i kind t rest ->
            acc |> n_ 2 |> int i |> containerE kind |> typeE ctx t |> dtPathE ctx rest

        Mono.DtUnbox t rest ->
            acc |> n_ 3 |> typeE ctx t |> dtPathE ctx rest


{-| Adds a custom type's representation (`Can.CtorOpts`) to the blob.
-}
optsE : Can.CtorOpts -> Acc -> Acc
optsE opts acc =
    n_
        (case opts of
            Can.Normal ->
                1

            Can.Enum ->
                2

            Can.Unbox ->
                3
        )
        acc


{-| Adds the test of a chain to the blob.
-}
testE : DTest.Test -> Acc -> Acc
testE test acc =
    case test of
        DTest.IsCtor home n i numAlts opts ->
            acc |> n_ 1 |> homeE home |> str n |> out_ (Index.zeroBasedEncoderV i) |> int numAlts |> optsE opts

        DTest.IsCons ->
            n_ 2 acc

        DTest.IsNil ->
            n_ 3 acc

        DTest.IsInt i ->
            acc |> n_ 4 |> int i

        DTest.IsChr s ->
            acc |> n_ 5 |> str s

        DTest.IsStr s ->
            acc |> n_ 6 |> str s

        DTest.IsBool b ->
            acc |> n_ 7 |> bool b


{-| Adds the test of a fan-out edge to the blob.
-}
fanTestE : DTest.FanTest -> Acc -> Acc
fanTestE test acc =
    case test of
        DTest.FCtor home n i numAlts opts ->
            acc |> n_ 1 |> homeE home |> str n |> out_ (Index.zeroBasedEncoderV i) |> int numAlts |> optsE opts

        DTest.FInt i ->
            acc |> n_ 2 |> int i

        DTest.FChr s ->
            acc |> n_ 3 |> str s

        DTest.FStr s ->
            acc |> n_ 4 |> str s


{-| Adds a decision tree to the blob.
-}
deciderE : Ctx -> Mono.Decider Mono.MonoChoice -> Acc -> Acc
deciderE ctx decider acc =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            acc |> n_ 1 |> exprE ctx e

        Mono.Leaf (Mono.Jump i) ->
            acc |> n_ 2 |> int i

        Mono.Chain (NE.Nonempty t0 ts) yes no ->
            acc
                |> n_ 3
                |> lst (\( p, t ) a -> a |> dtPathE ctx p |> testE t) (t0 :: ts)
                |> deciderE ctx yes
                |> deciderE ctx no

        Mono.FanOut p (NE.Nonempty e0 es) other ->
            acc
                |> n_ 4
                |> dtPathE ctx p
                |> lst (\( t, d ) a -> a |> fanTestE t |> deciderE ctx d) (e0 :: es)
                |> deciderE ctx other



-- ====== ROWS READ INTO A RUN ======


{-| What a row is in a run.

`VType` is a type, `VMember` a member's id and `VFamily` a family's key. `VOpen`
is a type that holds a type variable numbered in an item. Such a type is made
anew for each item that names it (`importRowsFor`), so that items do not share a
variable. `VBad` is a row with no meaning in the run: it had no stable form, it
names a source lambda the program does not have, or it is not as this module
writes it.

-}
type Val
    = VType Mono.MonoType
    | VMember Int
    | VFamily Engine.FamilyKey
    | VOpen
    | VBad


{-| Returns what a row is in the run `s`, given the strings, and in `vals` what
the rows before it are. `rawOf` gives a source lambda's id in this program by
its holder.

A member with a key is interned by the functions of `Engine` that the solver
uses, so that a translation that mints it later gets the same id. A global the
program no longer has is not noticed here.

-}
importRow : Dict String Int -> Array String -> Array Val -> Row -> S -> ( Val, S )
importRow rawOf strings vals =
    importRowWith rawOf strings (\i -> Array.get i vals)


{-| Does what `importRow` does, given by a function what the rows before the row are. The function
must know every row that the row names.
-}
importRowWith : Dict String Int -> Array String -> (Int -> Maybe Val) -> Row -> S -> ( Val, S )
importRowWith rawOf strings vals ((Row tag nums _ kids) as r) s =
    let
        isOpen : Int -> Bool
        isOpen i =
            vals i == Just VOpen

        isBad : Int -> Bool
        isBad i =
            vals i == Just VBad
    in
    if List.any isBad kids then
        ( VBad, s )

    else if tag == 6 && List.take 1 (List.drop 1 nums) /= [ 2 ] then
        ( VOpen, s )

    else if tag >= 7 && tag <= 12 && List.any isOpen kids then
        ( VOpen, s )

    else
        importClosed rawOf strings vals r s


{-| Returns what the rows `wanted` are in one item, given all the rows of the
file and what `importRow` made of them. An open row gets new type variables,
with the classes they had when the item was written. Within the call, one number
stands for one variable.
-}
importRowsFor : Dict String Int -> Array String -> Array Row -> Array Val -> List Int -> S -> ( List Val, S )
importRowsFor rawOf strings rows vals =
    importRowsWith rawOf strings rows (\i -> Array.get i vals)


{-| Does what `importRowsFor` does, given by a function what `importRow` made of the rows. The function
must know the rows `wanted` and every row that they are made of.
-}
importRowsWith : Dict String Int -> Array String -> Array Row -> (Int -> Maybe Val) -> List Int -> S -> ( List Val, S )
importRowsWith rawOf strings rows vals wanted s0 =
    case List.foldl (openStep rawOf strings rows vals) ( [], { vars = Dict.empty, made = Dict.empty, s = s0 } ) wanted of
        ( acc, o ) ->
            ( List.reverse acc, o.s )


{-| The type variables and the open rows made so far for one item. `vars` is by
the number of the variable, and `made` by the index of the row.
-}
type alias Opening =
    { vars : Dict Int TypeIds.MVarId
    , made : Dict Int Val
    , s : S
    }


{-| Adds what row `i` is in the item to the list, newest first.
-}
openStep : Dict String Int -> Array String -> Array Row -> (Int -> Maybe Val) -> Int -> ( List Val, Opening ) -> ( List Val, Opening )
openStep rawOf strings rows vals i ( acc, o ) =
    case openRow rawOf strings rows vals i o of
        ( v, o1 ) ->
            ( v :: acc, o1 )


{-| Returns what row `i` is in the item, making its type if the row is open and
not made yet.
-}
openRow : Dict String Int -> Array String -> Array Row -> (Int -> Maybe Val) -> Int -> Opening -> ( Val, Opening )
openRow rawOf strings rows vals i o =
    case ( vals i, Dict.get i o.made ) of
        ( Just VOpen, Just v ) ->
            ( v, o )

        ( Just VOpen, Nothing ) ->
            case Array.get i rows of
                Just (Row 6 [ ordinal, constraint, class ] _ _) ->
                    let
                        ( id, o1 ) =
                            openVar ordinal class o

                        v : Val
                        v =
                            VType
                                (Mono.MVar id
                                    (if constraint == 1 then
                                        Mono.CNumber

                                     else
                                        Mono.CEcoValue
                                    )
                                )
                    in
                    ( v, { o1 | made = Dict.insert i v o1.made } )

                Just ((Row _ _ _ kids) as r) ->
                    let
                        ( _, o1 ) =
                            List.foldl (openStep rawOf strings rows vals) ( [], o ) kids

                        at : Int -> Maybe Val
                        at k =
                            case Dict.get k o1.made of
                                Just v ->
                                    Just v

                                Nothing ->
                                    vals k
                    in
                    case importClosed rawOf strings at r o1.s of
                        ( v, s1 ) ->
                            ( v, { o1 | made = Dict.insert i v o1.made, s = s1 } )

                Nothing ->
                    ( VBad, o )

        ( Just v, _ ) ->
            ( v, o )

        ( Nothing, _ ) ->
            ( VBad, o )


{-| Returns the item's type variable number `ordinal`, making it if there is
none yet.
-}
openVar : Int -> Int -> Opening -> ( TypeIds.MVarId, Opening )
openVar ordinal class o =
    case Dict.get ordinal o.vars of
        Just id ->
            ( id, o )

        Nothing ->
            case freshVar class o.s of
                ( id, s1 ) ->
                    ( id, { o | vars = Dict.insert ordinal id o.vars, s = s1 } )


{-| Returns what a row is in the run, given by `vals` what the rows it names
are. A type variable is taken to be the one that stands for the boxed variables
of a filing type.
-}
importClosed : Dict String Int -> Array String -> (Int -> Maybe Val) -> Row -> S -> ( Val, S )
importClosed rawOf strings vals (Row tag nums ss kids) s =
    let
        types : List Int -> Maybe (List Mono.MonoType)
        types is =
            mapAll (typeAt vals) is

        names : Maybe (List String)
        names =
            mapAll (\i -> Array.get i strings) ss

        composed : Maybe Mono.MonoType -> ( Val, S )
        composed mt =
            case mt of
                Just t ->
                    Tuple.mapFirst VType (Engine.consS t s)

                Nothing ->
                    ( VBad, s )

        member : ( Int, S ) -> ( Val, S )
        member ( mid, s1 ) =
            ( VMember mid, s1 )
    in
    case ( tag, names, nums ) of
        ( 0, _, _ ) ->
            ( VType Mono.MInt, s )

        ( 1, _, _ ) ->
            ( VType Mono.MFloat, s )

        ( 2, _, _ ) ->
            ( VType Mono.MBool, s )

        ( 3, _, _ ) ->
            ( VType Mono.MChar, s )

        ( 4, _, _ ) ->
            ( VType Mono.MString, s )

        ( 5, _, _ ) ->
            ( VType Mono.MUnit, s )

        ( 6, _, _ ) ->
            ( VType (Mono.MVar TypeIds.boxedMVarId Mono.CEcoValue), s )

        ( 7, _, _ ) ->
            composed (types kids |> Maybe.andThen (\ts -> Maybe.map Mono.mList (List.head ts)))

        ( 8, _, _ ) ->
            composed
                (types kids
                    |> Maybe.andThen
                        (\ts ->
                            case ts of
                                [ a, b ] ->
                                    Just (Mono.mTuple (Mono.T2 a b))

                                [ a, b, c ] ->
                                    Just (Mono.mTuple (Mono.T3 a b c))

                                _ ->
                                    Nothing
                        )
                )

        ( 10, Just fields, _ ) ->
            composed (Maybe.map (\ts -> Mono.mRecord (Dict.fromList (List.map2 Tuple.pair fields ts))) (types kids))

        ( 11, Just [ author, project, moduleName, name ], _ ) ->
            composed (Maybe.map (Mono.mCustom (ModuleName.Canonical ( author, project ) moduleName) name) (types kids))

        ( 12, _, [ kind, n ] ) ->
            composed (importFunction vals kind n kids)

        ( 20, Just [ author, project, moduleName, name ], _ ) ->
            let
                g : TOpt.Global
                g =
                    TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name
            in
            member (Engine.standaloneMemberIdFor (Engine.KeyGlobal g) g s)

        ( 21, Just [ author, project, moduleName, name ], _ ) ->
            let
                g : TOpt.Global
                g =
                    TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name
            in
            member (Engine.standaloneMemberIdFor (Engine.KeyCtor g) g s)

        ( 22, Just [ author, project, moduleName, name ], _ ) ->
            case types kids of
                Just [ q ] ->
                    let
                        ( mid, table, next ) =
                            Engine.groundStandaloneMemberIdFor (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) (Mono.hashChild q) s.lssMemberTable s.nextMemberId
                    in
                    ( VMember mid, { s | lssMemberTable = table, nextMemberId = next } )

                _ ->
                    ( VBad, s )

        ( 23, Just [ prefix, home, name ], _ ) ->
            member (Engine.kernelMemberIdFor ( prefix, home, name ) s)

        ( 24, Just [ field ], _ ) ->
            member (Engine.memberIdFor (Engine.KeyAccessor field) s)

        ( 25, Just [ author, project, moduleName, name ], [ n ] ) ->
            member (Engine.papMemberIdFor (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) n s)

        ( 26, Just entryNames, _ ) ->
            importLambda vals nums entryNames kids s

        ( 27, Just [ holder ], _ ) ->
            case Dict.get holder rawOf of
                Just raw ->
                    ( VMember raw, s )

                Nothing ->
                    ( VBad, s )

        ( 30, Just [ holder ], [ instance ] ) ->
            case ( Dict.get holder rawOf, types kids ) of
                ( Just raw, Just [ q ] ) ->
                    ( VFamily (Engine.FamilyKey raw (Engine.QualType (Mono.hashChild q)) (unzigzag instance)), s )

                _ ->
                    ( VBad, s )

        _ ->
            ( VBad, s )


{-| Tells whether a row is a type with a type variable that is written by its number in the item, given what the rows it names are.
-}
isOpenRow : (Int -> Maybe Val) -> Row -> Bool
isOpenRow vals (Row tag nums _ kids) =
    if tag == 6 then
        List.take 1 (List.drop 1 nums) /= [ 2 ]

    else
        tag >= 7 && tag <= 12 && List.any (\i -> vals i == Just VOpen) kids


{-| Returns what a row is, without a run of the solver. So a member is looked up by its hash, which it is written with when
`Ctx.memberHashes` is there, and must exist. The type variables of an item get the numbers from `firstVar` on.
-}
plainRow : (Int -> Maybe Int) -> Int -> Array String -> (Int -> Maybe Val) -> Row -> Val
plainRow memberOf firstVar strings vals (Row tag nums ss kids) =
    let
        types : Maybe (List Mono.MonoType)
        types =
            mapAll (typeAt vals) kids

        names : Maybe (List String)
        names =
            mapAll (\i -> Array.get i strings) ss

        found : (a -> Val) -> Maybe a -> Val
        found toVal maybe =
            Maybe.withDefault VBad (Maybe.map toVal maybe)
    in
    case ( tag, nums, names ) of
        ( 0, _, _ ) ->
            VType Mono.MInt

        ( 1, _, _ ) ->
            VType Mono.MFloat

        ( 2, _, _ ) ->
            VType Mono.MBool

        ( 3, _, _ ) ->
            VType Mono.MChar

        ( 4, _, _ ) ->
            VType Mono.MString

        ( 5, _, _ ) ->
            VType Mono.MUnit

        ( 6, [ _, 2, _ ], _ ) ->
            VType (Mono.MVar TypeIds.boxedMVarId Mono.CEcoValue)

        ( 6, [ ordinal, constraint, _ ], _ ) ->
            VType
                (Mono.MVar (Id.fromComparable (firstVar + ordinal))
                    (if constraint == 1 then
                        Mono.CNumber

                     else
                        Mono.CEcoValue
                    )
                )

        ( 7, _, _ ) ->
            found (Mono.mList >> VType) (Maybe.andThen List.head types)

        ( 8, _, _ ) ->
            case types of
                Just [ a, b ] ->
                    VType (Mono.mTuple (Mono.T2 a b))

                Just [ a, b, c ] ->
                    VType (Mono.mTuple (Mono.T3 a b c))

                _ ->
                    VBad

        ( 10, _, Just fields ) ->
            found (\ts -> VType (Mono.mRecord (Dict.fromList (List.map2 Tuple.pair fields ts)))) types

        ( 11, _, Just [ author, project, moduleName, name ] ) ->
            found (Mono.mCustom (ModuleName.Canonical ( author, project ) moduleName) name >> VType) types

        ( 12, [ kind, n ], _ ) ->
            found VType (importFunction vals kind n kids)

        ( 28, [ high, low ], _ ) ->
            found VMember (memberOf (high * 67108864 + low))

        _ ->
            VBad


{-| Returns the name (`BodyHash.globalName`) of the global that a member row stands for,
or that has the source lambda of a member or family row in it, or `Nothing` for another
row. `strings` has the strings of the row's section.
-}
globalIn : Array String -> Row -> Maybe String
globalIn strings row =
    namesIn row
        |> Maybe.andThen (\( holder, names ) -> globalNamed strings holder names)


{-| Returns the strings by which a row names a global, or `Nothing` for a row that names none.
The `Bool` says that the row names the global by the holder of a source lambda, which is its
only string then. Otherwise the strings are those of the global itself. `globalNamed` reads them.
-}
namesIn : Row -> Maybe ( Bool, List Int )
namesIn (Row tag _ names _) =
    if tag == 20 || tag == 21 || tag == 22 || tag == 25 then
        Just ( False, names )

    else if tag == 27 || tag == 30 then
        Just ( True, List.take 1 names )

    else
        Nothing


{-| Returns the name (`BodyHash.globalName`) of the global that a row names by these strings
(`namesIn`), or `Nothing` when they are not as a row has them.
-}
globalNamed : Array String -> Bool -> List Int -> Maybe String
globalNamed strings holder names =
    if holder then
        List.head names
            |> Maybe.andThen (\i -> Array.get i strings)
            |> Maybe.map FreeLocals.holderGlobalName

    else
        case List.filterMap (\i -> Array.get i strings) names of
            [ author, project, moduleName, name ] ->
                Just (author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name)

            _ ->
                Nothing


{-| Tells whether a row can be a lambda-set member that has a key: one of the tags 20 to 26.
-}
isMember : Row -> Bool
isMember (Row tag _ _ _) =
    (tag >= 20 && tag <= 26) || tag == 28


{-| Returns the hash of the member that a row stands for, if it was written by its hash (`Ctx.memberHashes`).
-}
memberHashOf : Row -> Maybe Int
memberHashOf row =
    case row of
        Row 28 [ high, low ] _ _ ->
            Just (high * 67108864 + low)

        _ ->
            Nothing


{-| Returns a new type variable of the class that `varRow` writes as `class`. A
class other than 0 is recorded in `superStatic`.
-}
freshVar : Int -> S -> ( TypeIds.MVarId, S )
freshVar class s =
    let
        super : Maybe Vars.SuperType
        super =
            case class of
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

        env : Engine.Env
        env =
            s.env
    in
    ( s.nextMVarId
    , case super of
        Just c ->
            { s | nextMVarId = Id.succ s.nextMVarId, env = { env | superStatic = Dict.insert (Id.toComparable s.nextMVarId) c env.superStatic } }

        Nothing ->
            { s | nextMVarId = Id.succ s.nextMVarId }
    )


{-| Returns the function type of a row of tag 12, given its two numbers and the
rows it names, or `Nothing` when one of them is not what is needed. The member
ids are sorted, as in any lambda set.
-}
importFunction : (Int -> Maybe Val) -> Int -> Int -> List Int -> Maybe Mono.MonoType
importFunction vals kind n kids =
    let
        memberCount : Int
        memberCount =
            if kind >= 2 then
                n

            else
                0

        members : Maybe (List Int)
        members =
            Maybe.map List.sort (mapAll (memberAt vals) (List.take memberCount kids))

        anno : Maybe Mono.LambdaSetAnno
        anno =
            case kind of
                0 ->
                    Just (Mono.LTop (unzigzag n))

                1 ->
                    Just (Mono.LVar (unzigzag n))

                2 ->
                    Maybe.map Mono.LSet members

                3 ->
                    Maybe.map Mono.LPartial members

                _ ->
                    Nothing
    in
    case ( anno, Maybe.map List.reverse (mapAll (typeAt vals) (List.drop memberCount kids)) ) of
        ( Just a, Just (ret :: argsRev) ) ->
            Just (Mono.mFunction a (List.reverse argsRev) ret)

        _ ->
            Nothing


{-| Interns a lambda instance and records its family. When the member table has
no raw key for it in `lambdaQualified`, it records one with -1 in place of the
spec that minted it first.
-}
importLambda : (Int -> Maybe Val) -> List Int -> List String -> List Int -> S -> ( Val, S )
importLambda vals shape names kids s0 =
    case kids of
        famRow :: members ->
            case ( vals famRow, importSig vals shape names members [] s0 ) of
                ( Just (VFamily ((Engine.FamilyKey raw _ tag) as fk)), Just ( entries, s1 ) ) ->
                    let
                        ( mid, s2 ) =
                            Engine.memberIdFor
                                (Engine.KeyLambda fk
                                    (if List.isEmpty entries then
                                        ""

                                     else
                                        Engine.printCaptureSig entries
                                    )
                                )
                                s1

                        ( fam, table ) =
                            Engine.familyNumber fk s2.lssMemberTable
                    in
                    ( VMember mid
                    , { s2
                        | lssMemberTable =
                            { table
                                | familyOf = Kv.insert mid fam table.familyOf
                                , lambdaQualified =
                                    if Kv.member mid table.lambdaQualified then
                                        table.lambdaQualified

                                    else
                                        Kv.insert mid ( Engine.qualifiedRawKey raw tag, -1 ) table.lambdaQualified
                            }
                      }
                    )

                _ ->
                    ( VBad, s0 )

        [] ->
            ( VBad, s0 )


{-| Reads back a capture signature from its shape, names and member rows
(`SigParts`). `Nothing` means that they are not as `lambdaRow` writes them.
-}
importSig : (Int -> Maybe Val) -> List Int -> List String -> List Int -> List Engine.CaptureSigEntry -> S -> Maybe ( List Engine.CaptureSigEntry, S )
importSig vals shape names members acc s =
    case ( names, shape ) of
        ( [], [] ) ->
            if List.isEmpty members then
                Just ( List.reverse acc, s )

            else
                Nothing

        ( name :: names1, tokens :: shape1 ) ->
            case importTokens vals tokens shape1 members [] s of
                Just r ->
                    importSig vals r.shape names1 r.members (( name, r.tokens ) :: acc) r.s

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| The tokens of one entry of a capture signature, with what is left of the
shape and of the member rows.
-}
type alias Tokens =
    { tokens : List Engine.SigToken
    , shape : List Int
    , members : List Int
    , s : S
    }


{-| Reads `count` tokens of a capture signature from the front of the shape and
of the member rows.
-}
importTokens : (Int -> Maybe Val) -> Int -> List Int -> List Int -> List Engine.SigToken -> S -> Maybe Tokens
importTokens vals count shape members acc s =
    if count <= 0 then
        Just { tokens = List.reverse acc, shape = shape, members = members, s = s }

    else
        case shape of
            0 :: rest ->
                importTokens vals (count - 1) rest members (Engine.SigUnknown :: acc) s

            3 :: rest ->
                importTokens vals (count - 1) rest members (Engine.SigVariable :: acc) s

            kind :: size :: rest ->
                case importSigMembers vals (List.take size members) [] s of
                    Just ( ms, s1 ) ->
                        importTokens vals (count - 1) rest (List.drop size members) (Engine.SigSet (kind == 2) (List.sortBy sigMemberText ms) :: acc) s1

                    Nothing ->
                        Nothing

            _ ->
                Nothing


{-| Returns the members of a set in a capture signature, in reverse order,
giving a family its number in this run.
-}
importSigMembers : (Int -> Maybe Val) -> List Int -> List Engine.SigMember -> S -> Maybe ( List Engine.SigMember, S )
importSigMembers vals members acc s =
    case members of
        [] ->
            Just ( acc, s )

        m :: rest ->
            case vals m of
                Just (VMember mid) ->
                    importSigMembers vals rest (Engine.SigMember mid :: acc) s

                Just (VFamily fk) ->
                    case Engine.familyNumber fk s.lssMemberTable of
                        ( fam, table ) ->
                            importSigMembers vals rest (Engine.SigFamily fam :: acc) { s | lssMemberTable = table }

                _ ->
                    Nothing


{-| Returns the text a member has in a capture signature. `Engine.memberTokens`
writes a set sorted by it.
-}
sigMemberText : Engine.SigMember -> String
sigMemberText m =
    case m of
        Engine.SigFamily f ->
            "f" ++ String.fromInt f

        Engine.SigMember id ->
            String.fromInt id


{-| Returns the type a row is, if it is one.
-}
typeAt : (Int -> Maybe Val) -> Int -> Maybe Mono.MonoType
typeAt vals i =
    case vals i of
        Just (VType t) ->
            Just t

        _ ->
            Nothing


{-| Returns the member id a row is, if it is one.
-}
memberAt : (Int -> Maybe Val) -> Int -> Maybe Int
memberAt vals i =
    case vals i of
        Just (VMember mid) ->
            Just mid

        _ ->
            Nothing


{-| Applies `f` to every element, or returns `Nothing` if one of the results is
`Nothing`.
-}
mapAll : (a -> Maybe b) -> List a -> Maybe (List b)
mapAll f xs =
    mapAllGo f xs []


{-| Does the work of `mapAll`, with the results so far, newest first, in `acc`.
-}
mapAllGo : (a -> Maybe b) -> List a -> List b -> Maybe (List b)
mapAllGo f xs acc =
    case xs of
        [] ->
            Just (List.reverse acc)

        x :: rest ->
            case f x of
                Just y ->
                    mapAllGo f rest (y :: acc)

                Nothing ->
                    Nothing



-- ====== READING AN ITEM ======


{-| What the numbers of an item are in the run: its rows, its strings, its specs
and, by `uidOf`, its closures. `rawOf` is as for `importRow`.
-}
type alias Env =
    { vals : Array Val
    , strings : Array String
    , specs : Array Int
    , uidOf : Int -> Int
    , rawOf : Dict String Int
    }


{-| An item read back: the node, the type the registry had for its spec, and the
writes its translation made.
-}
type alias Decoded =
    { node : Mono.MonoNode
    , completed : Mono.MonoType
    , writes : List Engine.LoopWrite
    }


{-| Reads the blob of an item. It returns `Nothing` when the bytes are cut
short, have a tag it does not know, or name something that `env` does not have
or that is not of the kind needed. Bytes after the item are not noticed.
-}
decodeItem : Env -> Bytes -> Maybe Decoded
decodeItem env blob =
    BD.decode (BD.map3 Decoded (nodeD env) (typeD env) (listD (writeD env))) blob


{-| A decoder for a number that is not negative, as `u` writes it.
-}
tok : BD.Decoder Int
tok =
    UD.uintV


{-| Produces a decoder for a list written by `listE`.
-}
listD : BD.Decoder a -> BD.Decoder (List a)
listD d =
    tok
        |> BD.andThen
            (\n ->
                BD.loop ( n, [] )
                    (\( left, acc ) ->
                        if left <= 0 then
                            BD.succeed (BD.Done (List.reverse acc))

                        else
                            BD.map (\x -> BD.Loop ( left - 1, x :: acc )) d
                    )
            )


{-| Writes a list as its length and its elements.

A list of 64 elements or more is encoded to bytes 64 elements at a time. The encoders of
a block are then garbage as soon as the block is encoded, where the encoders of a whole
file would live until the file is encoded. The bytes are the same either way.

-}
listE : (a -> BE.Encoder) -> List a -> BE.Encoder
listE f xs =
    BE.sequence (UE.uintV (List.length xs) :: blocks f xs 0 [] [])


{-| Returns the encoders of a list's elements, given the encoders of the block being filled, newest first, their
number, and the blocks that are full, newest first.
-}
blocks : (a -> BE.Encoder) -> List a -> Int -> List BE.Encoder -> List BE.Encoder -> List BE.Encoder
blocks f xs n block done =
    case xs of
        [] ->
            case done of
                [] ->
                    List.reverse block

                _ ->
                    List.reverse
                        (if n == 0 then
                            done

                         else
                            seal block :: done
                        )

        x :: rest ->
            if n == 63 then
                blocks f rest 0 [] (seal (f x :: block) :: done)

            else
                blocks f rest (n + 1) (f x :: block) done


{-| Encodes a block of encoders, newest first, and returns an encoder of its bytes.
-}
seal : List BE.Encoder -> BE.Encoder
seal block =
    BE.bytes (BE.encode (BE.sequence (List.reverse block)))


{-| Writes a string as its length in bytes and its UTF-8 bytes.
-}
stringE : String -> BE.Encoder
stringE s =
    BE.sequence [ UE.uintV (BE.getStringWidth s), BE.string s ]


{-| A decoder for a string written by `stringE`.
-}
stringD : BD.Decoder String
stringD =
    tok |> BD.andThen BD.string


{-| Writes the two parts of a hash as floats. Each part is below 2^52, so a
float holds it exactly.
-}
wideE : ( Int, Int ) -> BE.Encoder
wideE ( a, b ) =
    BE.sequence [ BE.float64 Bytes.LE (toFloat a), BE.float64 Bytes.LE (toFloat b) ]


{-| A decoder for a hash written by `wideE`.
-}
wideD : BD.Decoder ( Int, Int )
wideD =
    BD.map2 (\a b -> ( floor a, floor b )) (BD.float64 Bytes.LE) (BD.float64 Bytes.LE)


{-| Writes a row.
-}
rowEncoder : Row -> BE.Encoder
rowEncoder (Row tag nums ss kids) =
    BE.sequence [ u tag, listE u nums, listE u ss, listE u kids ]


{-| A decoder for a row.
-}
rowDecoder : BD.Decoder Row
rowDecoder =
    BD.map4 Row tok (listD tok) (listD tok) (listD tok)


{-| Produces a decoder for a `Maybe` written by `may`.
-}
mayD : BD.Decoder a -> BD.Decoder (Maybe a)
mayD d =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    0 ->
                        BD.succeed Nothing

                    1 ->
                        BD.map Just d

                    _ ->
                        BD.fail
            )


{-| Produces a decoder that reads nothing, and gives the value or fails if there
is none.
-}
orFail : Maybe a -> BD.Decoder a
orFail m =
    case m of
        Just x ->
            BD.succeed x

        Nothing ->
            BD.fail


{-| Produces a decoder for a string written by `str`.
-}
strD : Env -> BD.Decoder String
strD env =
    tok |> BD.andThen (\i -> orFail (Array.get i env.strings))


{-| Produces a decoder for a type. It fails when the row is not a type in this
run.
-}
typeD : Env -> BD.Decoder Mono.MonoType
typeD env =
    tok
        |> BD.andThen
            (\i ->
                case Array.get i env.vals of
                    Just (VType t) ->
                        BD.succeed t

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a lambda-set member's id. It fails when the row is
not a member in this run.
-}
memberD : Env -> BD.Decoder Int
memberD env =
    tok |> BD.andThen (\i -> orFail (memberAt (\k -> Array.get k env.vals) i))


{-| Produces a decoder for a spec's id in this run.
-}
specD : Env -> BD.Decoder Int
specD env =
    tok |> BD.andThen (\i -> orFail (Array.get i env.specs))


{-| Produces a decoder for an `Int` written by `int`.
-}
intD : Env -> BD.Decoder Int
intD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    0 ->
                        UD.sintV

                    1 ->
                        strD env |> BD.andThen (\s -> orFail (String.toInt s))

                    _ ->
                        BD.fail
            )


{-| A decoder for a `Bool`.
-}
boolD : BD.Decoder Bool
boolD =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    0 ->
                        BD.succeed False

                    1 ->
                        BD.succeed True

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a module name.
-}
homeD : Env -> BD.Decoder ModuleName.Canonical
homeD env =
    BD.map3 (\author project moduleName -> ModuleName.Canonical ( author, project ) moduleName) (strD env) (strD env) (strD env)


{-| Produces a decoder for a closure's id, with its number in this run.
-}
lambdaD : Env -> BD.Decoder Mono.LambdaId
lambdaD env =
    BD.map2 (\k home -> Mono.AnonymousLambda home (env.uidOf k)) tok (homeD env)


{-| Produces a decoder for a source lambda's id. It fails when the program has
no lambda with the holder name.
-}
srcLambdaD : Env -> BD.Decoder TypeIds.SrcLambdaId
srcLambdaD env =
    strD env |> BD.andThen (\holder -> orFail (Maybe.map Id.fromComparable (Dict.get holder env.rawOf)))


{-| Produces a decoder for a write.
-}
writeD : Env -> BD.Decoder Engine.LoopWrite
writeD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map Engine.WroteMuTied (memberD env)

                    2 ->
                        BD.map4 (\name key incoming t -> Engine.WrotePort { name = name, key = key, incoming = incoming, payloadType = t }) (strD env) (strD env) boolD (typeD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a node.
-}
nodeD : Env -> BD.Decoder Mono.MonoNode
nodeD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map2 Mono.MonoDefine (exprD env) (typeD env)

                    2 ->
                        BD.map3 Mono.MonoTailFunc (listD (paramD env)) (exprD env) (typeD env)

                    3 ->
                        BD.map5 (\home name tag fields t -> Mono.MonoCtor home { name = name, tag = tag, fieldTypes = fields } t) (homeD env) (strD env) (intD env) (listD (typeD env)) (typeD env)

                    4 ->
                        BD.map4 Mono.MonoEnum (homeD env) (strD env) (intD env) (typeD env)

                    5 ->
                        BD.map Mono.MonoExtern (typeD env)

                    6 ->
                        BD.map2 Mono.MonoManagerLeaf (homeD env) (typeD env)

                    7 ->
                        BD.map2 Mono.MonoPortIncoming (exprD env) (typeD env)

                    8 ->
                        BD.map2 Mono.MonoPortOutgoing (exprD env) (typeD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a parameter.
-}
paramD : Env -> BD.Decoder ( String, Mono.MonoType )
paramD env =
    BD.map2 Tuple.pair (strD env) (typeD env)


{-| Produces a decoder for a named expression.
-}
namedD : Env -> BD.Decoder ( String, Mono.MonoExpr )
namedD env =
    BD.map2 Tuple.pair (strD env) (exprD env)


{-| Produces a decoder for an expression, whose source positions are `A.zero`.
-}
exprD : Env -> BD.Decoder Mono.MonoExpr
exprD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map2 Mono.MonoLiteral (literalD env) (typeD env)

                    2 ->
                        BD.map2 Mono.MonoVarLocal (strD env) (typeD env)

                    3 ->
                        BD.map2 (Mono.MonoVarGlobal A.zero) (specD env) (typeD env)

                    4 ->
                        BD.map4 (Mono.MonoVarKernel A.zero) (strD env) (strD env) (strD env) (typeD env)

                    5 ->
                        BD.map2 (Mono.MonoList A.zero) (listD (exprD env)) (typeD env)

                    6 ->
                        BD.map3 Mono.MonoClosure (closureD env) (exprD env) (typeD env)

                    7 ->
                        BD.map3 (\f args t -> Mono.MonoCall A.zero f args t Mono.defaultCallInfo) (exprD env) (listD (exprD env)) (typeD env)

                    8 ->
                        BD.map3 Mono.MonoTailCall (strD env) (listD (namedD env)) (typeD env)

                    9 ->
                        BD.map3 Mono.MonoIf (listD (BD.map2 Tuple.pair (exprD env) (exprD env))) (exprD env) (typeD env)

                    10 ->
                        BD.map3 Mono.MonoLet (defD env) (exprD env) (typeD env)

                    11 ->
                        BD.map5 (\n path dt body t -> Mono.MonoDestruct (Mono.MonoDestructor n path dt) body t) (strD env) (pathD env) (typeD env) (exprD env) (typeD env)

                    12 ->
                        BD.map5 Mono.MonoCase (strD env) (strD env) (deciderD env) (listD (BD.map2 Tuple.pair (intD env) (exprD env))) (typeD env)

                    13 ->
                        BD.map2 Mono.MonoRecordCreate (listD (namedD env)) (typeD env)

                    14 ->
                        BD.map3 Mono.MonoRecordAccess (exprD env) (strD env) (typeD env)

                    15 ->
                        BD.map3 Mono.MonoRecordUpdate (exprD env) (listD (namedD env)) (typeD env)

                    16 ->
                        BD.map2 Tuple.pair (listD (exprD env)) (typeD env)
                            |> BD.andThen
                                (\( es, t ) ->
                                    case es of
                                        [ a, b ] ->
                                            BD.succeed (Mono.MonoTupleCreate A.zero (Mono.T2 a b) t)

                                        [ a, b, c ] ->
                                            BD.succeed (Mono.MonoTupleCreate A.zero (Mono.T3 a b c) t)

                                        _ ->
                                            BD.fail
                                )

                    17 ->
                        BD.succeed Mono.MonoUnit

                    18 ->
                        BD.map2 (Mono.MonoAccessorValue A.zero) (strD env) (typeD env)

                    19 ->
                        BD.map4 (Mono.MonoCall A.zero) (exprD env) (listD (exprD env)) (typeD env) (callInfoD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a literal.
-}
literalD : Env -> BD.Decoder Mono.Literal
literalD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map Mono.LBool boolD

                    2 ->
                        BD.map Mono.LInt (intD env)

                    3 ->
                        BD.map Mono.LFloat UD.float

                    4 ->
                        BD.map Mono.LChar (strD env)

                    5 ->
                        BD.map Mono.LStr (strD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a local definition.
-}
defD : Env -> BD.Decoder Mono.MonoDef
defD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map2 Mono.MonoDef (strD env) (exprD env)

                    2 ->
                        BD.map3 Mono.MonoTailDef (strD env) (listD (paramD env)) (exprD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for the description of a closure.
-}
closureD : Env -> BD.Decoder Mono.ClosureInfo
closureD env =
    BD.map2 (\f ( params, kind, abi ) -> f params kind abi)
        (BD.map4
            (\lambdaId srcLambda lssMember captures params kind abi ->
                { lambdaId = lambdaId, srcLambda = srcLambda, lssMember = lssMember, captures = captures, params = params, closureKind = kind, captureAbi = abi }
            )
            (lambdaD env)
            (mayD (srcLambdaD env))
            (mayD (memberD env))
            (listD (BD.map3 (\n e b -> ( n, e, b )) (strD env) (exprD env) boolD))
        )
        (BD.map3 (\a b c -> ( a, b, c )) (listD (paramD env)) (mayD (kindD env)) (mayD (abiD env)))


{-| Produces a decoder for a closure kind.
-}
kindD : Env -> BD.Decoder Mono.ClosureKind
kindD env =
    BD.map (\k -> Mono.Known (Mono.ClosureKindId k)) (intD env)


{-| Produces a decoder for a capture ABI.
-}
abiD : Env -> BD.Decoder Mono.CaptureABI
abiD env =
    BD.map3 (\cs ps r -> { captureTypes = cs, paramTypes = ps, returnType = r }) (listD (typeD env)) (listD (typeD env)) (typeD env)


{-| Produces a decoder for the description of a call.
-}
callInfoD : Env -> BD.Decoder Mono.CallInfo
callInfoD env =
    BD.map3 (\f g h -> h (g f))
        (BD.map5
            (\model stages saturated remaining remainingStages ->
                let
                    info : Mono.CallInfo
                    info =
                        Mono.defaultCallInfo
                in
                { info | callModel = model, stageArities = stages, isSingleStageSaturated = saturated, initialRemaining = remaining, remainingStageArities = remainingStages }
            )
            (tok
                |> BD.andThen
                    (\k ->
                        case k of
                            1 ->
                                BD.succeed Mono.FlattenedExternal

                            2 ->
                                BD.succeed Mono.StageCurried

                            _ ->
                                BD.fail
                    )
            )
            (listD (intD env))
            boolD
            (intD env)
            (listD (intD env))
        )
        (BD.map5
            (\kind abi evaluator evaluatorSpec prefix info ->
                { info | closureKind = kind, captureAbi = abi, fastEvaluator = evaluator, fastEvaluatorSpec = evaluatorSpec, fastPapPrefix = prefix }
            )
            (mayD (kindD env))
            (mayD (abiD env))
            (mayD (lambdaD env))
            (mayD (specD env))
            (mayD (intD env))
        )
        (BD.map5
            (\callKind returnType printType setArity stamp info ->
                { info | callKind = callKind, evaluatorReturnType = returnType, printType = printType, setArity = setArity, callbackStamp = stamp }
            )
            (tok
                |> BD.andThen
                    (\k ->
                        case k of
                            1 ->
                                BD.succeed Mono.CallDirectKnownSegmentation

                            2 ->
                                BD.succeed Mono.CallDirectFlat

                            3 ->
                                BD.succeed Mono.CallGenericApply

                            4 ->
                                BD.succeed Mono.CallSegmentationUnknown

                            _ ->
                                BD.fail
                    )
            )
            (typeD env)
            (mayD (typeD env))
            (mayD (intD env))
            (mayD (stampD env))
        )


{-| Produces a decoder for a callback stamp.
-}
stampD : Env -> BD.Decoder Mono.CallbackStamp
stampD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map3 Mono.CallbackLambda (lambdaD env) (mayD (specD env)) (listD (typeD env))

                    2 ->
                        BD.map Mono.CallbackSpec (specD env)

                    3 ->
                        BD.map2 Mono.CallbackPap (specD env) (listD (typeD env))

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a container kind.
-}
containerD : Env -> BD.Decoder Mono.ContainerKind
containerD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.succeed Mono.ListContainer

                    2 ->
                        BD.succeed Mono.Tuple2Container

                    3 ->
                        BD.succeed Mono.Tuple3Container

                    4 ->
                        BD.map Mono.CustomContainer (strD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a destructuring path.
-}
pathD : Env -> BD.Decoder Mono.MonoPath
pathD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map4 Mono.MonoIndex (intD env) (containerD env) (typeD env) (pathD env)

                    2 ->
                        BD.map3 Mono.MonoField (strD env) (typeD env) (pathD env)

                    3 ->
                        BD.map2 Mono.MonoUnbox (typeD env) (pathD env)

                    4 ->
                        BD.map2 Mono.MonoRoot (strD env) (typeD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a decision-tree path.
-}
dtPathD : Env -> BD.Decoder Mono.MonoDtPath
dtPathD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map2 Mono.DtRoot (strD env) (typeD env)

                    2 ->
                        BD.map4 Mono.DtIndex (intD env) (containerD env) (typeD env) (dtPathD env)

                    3 ->
                        BD.map2 Mono.DtUnbox (typeD env) (dtPathD env)

                    _ ->
                        BD.fail
            )


{-| A decoder for a custom type's representation.
-}
optsD : BD.Decoder Can.CtorOpts
optsD =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.succeed Can.Normal

                    2 ->
                        BD.succeed Can.Enum

                    3 ->
                        BD.succeed Can.Unbox

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for the test of a chain.
-}
testD : Env -> BD.Decoder DTest.Test
testD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map5 DTest.IsCtor (homeD env) (strD env) Index.zeroBasedDecoderV (intD env) optsD

                    2 ->
                        BD.succeed DTest.IsCons

                    3 ->
                        BD.succeed DTest.IsNil

                    4 ->
                        BD.map DTest.IsInt (intD env)

                    5 ->
                        BD.map DTest.IsChr (strD env)

                    6 ->
                        BD.map DTest.IsStr (strD env)

                    7 ->
                        BD.map DTest.IsBool boolD

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for the test of a fan-out edge.
-}
fanTestD : Env -> BD.Decoder DTest.FanTest
fanTestD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map5 DTest.FCtor (homeD env) (strD env) Index.zeroBasedDecoderV (intD env) optsD

                    2 ->
                        BD.map DTest.FInt (intD env)

                    3 ->
                        BD.map DTest.FChr (strD env)

                    4 ->
                        BD.map DTest.FStr (strD env)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a decision tree.
-}
deciderD : Env -> BD.Decoder (Mono.Decider Mono.MonoChoice)
deciderD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map (\e -> Mono.Leaf (Mono.Inline e)) (exprD env)

                    2 ->
                        BD.map (\i -> Mono.Leaf (Mono.Jump i)) (intD env)

                    3 ->
                        BD.map3 (\tests yes no -> Maybe.map (\ne -> Mono.Chain ne yes no) (nonempty tests))
                            (listD (BD.map2 Tuple.pair (dtPathD env) (testD env)))
                            (deciderD env)
                            (deciderD env)
                            |> BD.andThen orFail

                    4 ->
                        BD.map3 (\p edges other -> Maybe.map (\ne -> Mono.FanOut p ne other) (nonempty edges))
                            (dtPathD env)
                            (listD (BD.map2 Tuple.pair (fanTestD env) (deciderD env)))
                            (deciderD env)
                            |> BD.andThen orFail

                    _ ->
                        BD.fail
            )


{-| Returns the list as a `Nonempty`, or `Nothing` if it is empty.
-}
nonempty : List a -> Maybe (NE.Nonempty a)
nonempty xs =
    case xs of
        [] ->
            Nothing

        x :: rest ->
            Just (NE.Nonempty x rest)
