module Compiler.Monomorphize.Solver.SpecCodec exposing
    ( Row(..), Ctx, Tables, emptyTables, badRow
    , addRow, addString, filingRow
    , Item, encodeItem
    , Val(..), importRow, importRowsFor
    , Env, Decoded, decodeItem
    , rowEncoder, rowDecoder, u, listE, listD, tok
    )

{-| The stored form of a specialised node
(plans/incremental-front-end-05-skip-global-phase.md, S6): how the state file of
`Compiler.Monomorphize.Solver.SpecState` writes one finished work item, and how
a later build reads it back into another run, whose numbers are all different.

A finished item holds the run's `SpecId`s, member ids, type variables, closure
numbers and source-lambda ids. None is written. Everything an item shares with
others, its types and their lambda-set members, is a `Row` of one table that
the whole file has, a row naming other rows by their index:

  - a type names its parts, its members by their keys;
  - a member is written by its full key (`Engine.MemberKey`), a source lambda by
    its holder name (`FreeLocals.lambdaHolders`);
  - a type variable is written by its number within its item, its constraint and
    the class the type checker gave it.

The node itself is a _blob_ of varints that names rows, strings and specs by
their number within the item, in the order the walk meets them; the item keeps
the lists that lead from those numbers to the file's tables (`Item`). So the
blob of an item that did not change is the same bytes in any build, and can be
copied from one file to the next without being read.

Closures are numbered within the item in the order of their first mention, and
a build that reads the item numbers them from its own supply. Source positions
are left out: they reach no output (`Compiler.IR.Typed.BodyHash`), and come back
as `A.zero`.

**Order.** Rows get their index in the order they are first met, parts before
the whole and rows before strings, and the members of a set are written in the
order of their keys (`MonoKeys.memberKey`). So the tables depend only on the
items and the order these are encoded in.


# Tables

@docs Row, Ctx, Tables, emptyTables, badRow
@docs addRow, addString, filingRow


# Writing an item

@docs Item, encodeItem


# Reading rows and items

@docs Val, importRow, importRowsFor
@docs Env, Decoded, decodeItem


# Bytes

@docs rowEncoder, rowDecoder, u, listE, listD, tok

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
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.Solver.Engine as Engine exposing (MonoKeys, S)
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)
import Utils.Bytes.Decode as UD
import Utils.Bytes.Encode as UE



-- ====== TABLES ======


{-| A type, a member or a family: what it is, then its numbers, strings (by
index) and the rows it is made of (by index).

    0 .. 5   Int, Float, Bool, Char, String, ()       at these indexes in every table
    6        a type variable                          number in its item, constraint, class
    7        List
    8        a tuple
    10       a record                                 its field names
    11       a custom type                            author, project, module, name
    12       a function                               its set: 0 ⊤ and code, 1 variable and number,
                                                      2 set, 3 partial set and size; members, arguments, result
    20       KeyGlobal   21 KeyCtor   22 KeyGround    author, project, module, name
    23       KeyKernel                                prefix, home, name
    24       KeyAccessor                              field
    25       KeyPap                                   arguments; author, project, module, name
    26       KeyLambda                                the signature's shape; its names; family, members
    27       a source lambda's own id                 holder
    30       a family                                 tag; holder; qualifier
    31       something with no stable form            never read back

-}
type Row
    = Row Int (List Int) (List Int) (List Int)


{-| What the encoder reads of the run.
-}
type alias Ctx =
    { reg : Mono.SpecializationRegistry
    , sources : Kv Int Engine.MemberSource
    , classes : Dict Int Vars.SuperType
    }


{-| The tables being filled: each distinct row and string once, newest first in
the lists, and the memos that lead from the run's types without a type
variable, members and families to their rows. `keys` holds the memos of the
stable keys.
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


{-| Tables with only the rows of the types with no parts.
-}
emptyTables : MonoKeys -> Tables
emptyTables keys =
    List.foldl (\tag t -> Tuple.second (addRow (Row tag [] [] []) t))
        { rowOf = Kv.empty, rows = [], rowCount = 0, stringOf = Dict.empty, strings = [], stringCount = 0, typeOf = Kv.empty, memberOf = Dict.empty, familyOf = Dict.empty, keys = keys }
        [ 0, 1, 2, 3, 4, 5 ]


{-| The row of something that has no stable form. It imports as `VBad`, so
nothing that names it is ever taken from the file.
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


{-| Adds a row made of `kids`, whose rows are there, and the strings `ss`.
-}
makeRow : Int -> List Int -> List String -> List Int -> Tables -> ( Int, Tables )
makeRow tag nums ss kids t =
    case addStrings ss t of
        ( is, t1 ) ->
            addRow (Row tag nums is kids) t1


homeStrings : ModuleName.Canonical -> String -> List String
homeStrings (ModuleName.Canonical ( author, project ) moduleName) name =
    [ author, project, moduleName, name ]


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


{-| The first type variable's id stands in a filing type for every boxed
variable (`Mono.specKeyType`), so it is kept as it is: constraint 2. It is also
the id of the first variable of the program, from which it cannot be told
apart, and it has that variable's class; so the file of a program is used only
where that class is the same (`SpecState.entryOf`).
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
    if raw == 0 && c == 0 then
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


{-| Returns the row of a filing type, which is a scope of its own.
-}
filingRow : Ctx -> Mono.MonoType -> Tables -> ( Int, Tables )
filingRow ctx t tables =
    case typeRow ctx t { t = tables, vars = Dict.empty, varCount = 0 } of
        ( i, _, sc ) ->
            ( i, sc.t )



-- ====== MEMBERS AS ROWS ======


{-| Returns the rows of a set's members in the order of their keys.
-}
memberRows : Ctx -> List Int -> Tables -> ( List Int, Tables )
memberRows ctx ms t0 =
    case ms of
        [ m ] ->
            Tuple.mapFirst List.singleton (memberRow ctx m t0)

        _ ->
            let
                ( keyed, keys1 ) =
                    List.foldl
                        (\m ( acc, ks ) ->
                            case MonoKeys.memberKey ctx.reg m ks of
                                ( k, ks1 ) ->
                                    ( ( k, m ) :: acc, ks1 )
                        )
                        ( [], t0.keys )
                        ms
            in
            memberRowsGo ctx (List.map Tuple.second (List.sort keyed)) { t0 | keys = keys1 }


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


memberRow : Ctx -> Int -> Tables -> ( Int, Tables )
memberRow ctx mid t0 =
    case Dict.get mid t0.memberOf of
        Just i ->
            ( i, t0 )

        Nothing ->
            case memberRowNew ctx mid t0 of
                ( i, t1 ) ->
                    ( i, { t1 | memberOf = Dict.insert mid i t1.memberOf } )


memberRowNew : Ctx -> Int -> Tables -> ( Int, Tables )
memberRowNew ctx mid t0 =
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


familyRow : Ctx -> Engine.FamilyKey -> Tables -> ( Int, Tables )
familyRow ctx (Engine.FamilyKey raw qualifier tag) t0 =
    case ( Dict.get raw t0.keys.holders, qualifier ) of
        ( Just holder, Engine.QualType q ) ->
            case filingRow ctx (Hash.value q) t0 of
                ( i, t1 ) ->
                    makeRow 30 [ zigzag tag ] [ holder ] [ i ] t1

        _ ->
            addRow badRow t0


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


{-| What the walk of a capture signature has gathered, newest first: the shape
(how many tokens each entry has; for a token 0, or 1 or 2 and the size of its
set), the names and the members.
-}
type alias SigParts =
    { shape : List Int
    , names : List String
    , kids : List Int
    , t : Tables
    }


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


zigzag : Int -> Int
zigzag n =
    if n >= 0 then
        2 * n

    else
        -2 * n - 1


unzigzag : Int -> Int
unzigzag z =
    if modBy 2 z == 0 then
        z // 2

    else
        -((z + 1) // 2)



-- ====== WRITING AN ITEM ======


{-| A finished work item, encoded. `rows`, `strings` and `specs` lead from the
numbers in `blob` to the tables and to the run's `SpecId`s. The first `edges`
of the specs are those the node references; the others are only named by a write
(`Engine.WroteFlexCtor`). `lambdas` is how many closures it numbers and
`uids` the run's numbers of them in that order; `vars` how many type variables.
-}
type alias Item =
    { rows : List Int
    , strings : List Int
    , specs : List Int
    , edges : Int
    , lambdas : Int
    , uids : List Int
    , vars : Int
    , blob : Bytes
    }


type Acc
    = Acc (List BE.Encoder) Walk


type alias Walk =
    { sc : Scope
    , rows : Links
    , strings : Dict String Int
    , stringsRev : List String
    , stringCount : Int
    , specs : Links
    , lambdas : Links
    }


{-| Numbers given in the order things are first met.
-}
type alias Links =
    { of_ : Dict Int Int
    , rev : List Int
    , count : Int
    }


noLinks : Links
noLinks =
    { of_ = Dict.empty, rev = [], count = 0 }


link : Int -> Links -> ( Int, Links )
link x l =
    case Dict.get x l.of_ of
        Just i ->
            ( i, l )

        Nothing ->
            ( l.count, { of_ = Dict.insert x l.count l.of_, rev = x :: l.rev, count = l.count + 1 } )


{-| Encodes the node of a finished item, the type the registry has for it and
the writes its translation made to the run's tables.
-}
encodeItem : Ctx -> Mono.MonoNode -> Mono.MonoType -> List Engine.LoopWrite -> Tables -> ( Item, Tables )
encodeItem ctx node completed writes t0 =
    let
        (Acc out1 w1) =
            nodeE ctx node (Acc [] { sc = { t = t0, vars = Dict.empty, varCount = 0 }, rows = noLinks, strings = Dict.empty, stringsRev = [], stringCount = 0, specs = noLinks, lambdas = noLinks })

        edges : Int
        edges =
            w1.specs.count

        (Acc out2 w2) =
            typeE ctx completed (Acc out1 w1)

        ( writes1, keys1 ) =
            canonicalWrites ctx writes w2.sc.t.keys

        sc2 : Scope
        sc2 =
            w2.sc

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
      , edges = edges
      , lambdas = w.lambdas.count
      , uids = List.reverse w.lambdas.rev
      , vars = w.sc.varCount
      , blob = BE.encode (BE.sequence (List.reverse out))
      }
    , tables
    )


{-| The writes without repeats, in an order that does not depend on the run's
ids: tied members by their keys, then constructor specs by theirs, then ports by
name.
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

                Engine.WroteFlexCtor sid ->
                    case MonoKeys.specKey ctx.reg sid keys of
                        ( k, keys1 ) ->
                            ( Dict.insert ( 2, "", k ) w acc, keys1 )

                Engine.WrotePort reg ->
                    ( Dict.insert ( 3, reg.key, ( 0, 0 ) ) w acc, keys )
    in
    case writes of
        [] ->
            ( [], keys0 )

        [ _ ] ->
            ( writes, keys0 )

        _ ->
            List.foldl add ( Dict.empty, keys0 ) writes
                |> Tuple.mapFirst Dict.values


out_ : BE.Encoder -> Acc -> Acc
out_ e (Acc es w) =
    Acc (e :: es) w


{-| Writes a number that is not negative.
-}
u : Int -> BE.Encoder
u =
    UE.uintV


n_ : Int -> Acc -> Acc
n_ n acc =
    out_ (UE.uintV n) acc


{-| Writes any `Int`: small ones as a varint, others in digits.
-}
int : Int -> Acc -> Acc
int i acc =
    if i > -500000000 && i < 500000000 then
        acc |> n_ 0 |> out_ (UE.sintV i)

    else
        acc |> n_ 1 |> str (String.fromInt i)


bool : Bool -> Acc -> Acc
bool b acc =
    n_
        (if b then
            1

         else
            0
        )
        acc


lst : (a -> Acc -> Acc) -> List a -> Acc -> Acc
lst f xs acc =
    List.foldl f (n_ (List.length xs) acc) xs


may : (a -> Acc -> Acc) -> Maybe a -> Acc -> Acc
may f m acc =
    case m of
        Nothing ->
            n_ 0 acc

        Just x ->
            f x (n_ 1 acc)


str : String -> Acc -> Acc
str s (Acc es w) =
    case Dict.get s w.strings of
        Just i ->
            Acc (UE.uintV i :: es) w

        Nothing ->
            Acc (UE.uintV w.stringCount :: es) { w | strings = Dict.insert s w.stringCount w.strings, stringsRev = s :: w.stringsRev, stringCount = w.stringCount + 1 }


typeE : Ctx -> Mono.MonoType -> Acc -> Acc
typeE ctx t (Acc es w) =
    case typeRow ctx t w.sc of
        ( i, _, sc ) ->
            rowLink i es { w | sc = sc }


rowLink : Int -> List BE.Encoder -> Walk -> Acc
rowLink i es w =
    case Dict.get i w.rows.of_ of
        Just k ->
            Acc (UE.uintV k :: es) w

        Nothing ->
            case link i w.rows of
                ( k, rows ) ->
                    Acc (UE.uintV k :: es) { w | rows = rows }


memberE : Ctx -> Int -> Acc -> Acc
memberE ctx mid (Acc es w) =
    case within (memberRow ctx mid w.sc.t) w.sc of
        ( i, sc ) ->
            rowLink i es { w | sc = sc }


specE : Int -> Acc -> Acc
specE sid (Acc es w) =
    case link sid w.specs of
        ( k, specs ) ->
            Acc (UE.uintV k :: es) { w | specs = specs }


lambdaE : Mono.LambdaId -> Acc -> Acc
lambdaE (Mono.AnonymousLambda home uid) (Acc es w) =
    case link uid w.lambdas of
        ( k, lambdas ) ->
            Acc (UE.uintV k :: es) { w | lambdas = lambdas } |> homeE home


homeE : ModuleName.Canonical -> Acc -> Acc
homeE (ModuleName.Canonical ( author, project ) moduleName) acc =
    acc |> str author |> str project |> str moduleName


{-| A source lambda by its holder; one with none makes the item unreadable.
-}
srcLambdaE : TypeIds.SrcLambdaId -> Acc -> Acc
srcLambdaE lam ((Acc _ w) as acc) =
    str (Maybe.withDefault "?" (Dict.get (Id.toComparable lam) w.sc.t.keys.holders)) acc


writeE : Ctx -> Engine.LoopWrite -> Acc -> Acc
writeE ctx w acc =
    case w of
        Engine.WroteMuTied mid ->
            acc |> n_ 1 |> memberE ctx mid

        Engine.WroteFlexCtor sid ->
            acc |> n_ 2 |> specE sid

        Engine.WrotePort reg ->
            acc |> n_ 3 |> str reg.name |> str reg.key |> bool reg.incoming |> typeE ctx reg.payloadType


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


paramE : Ctx -> ( String, Mono.MonoType ) -> Acc -> Acc
paramE ctx ( n, t ) acc =
    acc |> str n |> typeE ctx t


namedE : Ctx -> ( String, Mono.MonoExpr ) -> Acc -> Acc
namedE ctx ( n, e ) acc =
    acc |> str n |> exprE ctx e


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


defE : Ctx -> Mono.MonoDef -> Acc -> Acc
defE ctx d acc =
    case d of
        Mono.MonoDef n e ->
            acc |> n_ 1 |> str n |> exprE ctx e

        Mono.MonoTailDef n params body ->
            acc |> n_ 2 |> str n |> lst (paramE ctx) params |> exprE ctx body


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


kindE : Mono.ClosureKind -> Acc -> Acc
kindE (Mono.Known (Mono.ClosureKindId k)) acc =
    int k acc


abiE : Ctx -> Mono.CaptureABI -> Acc -> Acc
abiE ctx abi acc =
    acc |> lst (typeE ctx) abi.captureTypes |> lst (typeE ctx) abi.paramTypes |> typeE ctx abi.returnType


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


stampE : Ctx -> Mono.CallbackStamp -> Acc -> Acc
stampE ctx stamp acc =
    case stamp of
        Mono.CallbackLambda lid mspec types ->
            acc |> n_ 1 |> lambdaE lid |> may specE mspec |> lst (typeE ctx) types

        Mono.CallbackSpec specId ->
            acc |> n_ 2 |> specE specId

        Mono.CallbackPap specId types ->
            acc |> n_ 3 |> specE specId |> lst (typeE ctx) types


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


dtPathE : Ctx -> Mono.MonoDtPath -> Acc -> Acc
dtPathE ctx path acc =
    case path of
        Mono.DtRoot n t ->
            acc |> n_ 1 |> str n |> typeE ctx t

        Mono.DtIndex i kind t rest ->
            acc |> n_ 2 |> int i |> containerE kind |> typeE ctx t |> dtPathE ctx rest

        Mono.DtUnbox t rest ->
            acc |> n_ 3 |> typeE ctx t |> dtPathE ctx rest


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


{-| What a row is in a run: a type, a member's id, a family's key, or nothing,
because the program no longer has what the row names or it had no stable form.
`VOpen` is a type that holds a type variable numbered in an item. No two items
of a run share a variable, and later passes substitute by a variable's id, so
such a type is made anew for each item that names it (`importRowsFor`).
-}
type Val
    = VType Mono.MonoType
    | VMember Int
    | VFamily Engine.FamilyKey
    | VOpen
    | VBad


{-| Returns what a row is in the run `s`, given the strings and the rows before
it, interning its member or type in `s`. `rawOf` gives a source lambda's id in
this program by its holder.

A member is interned as the solver interns one with this key
(`Engine.standaloneMemberIdFor` and the like), so that a translation that
mints it later gets the same id.

-}
importRow : Dict String Int -> Array String -> Array Val -> Row -> S -> ( Val, S )
importRow rawOf strings vals ((Row tag nums _ kids) as r) s =
    let
        isOpen : Int -> Bool
        isOpen i =
            Array.get i vals == Just VOpen

        isBad : Int -> Bool
        isBad i =
            Array.get i vals == Just VBad
    in
    if List.any isBad kids then
        ( VBad, s )

    else if tag == 6 && List.take 1 (List.drop 1 nums) /= [ 2 ] then
        ( VOpen, s )

    else if tag >= 7 && tag <= 12 && List.any isOpen kids then
        ( VOpen, s )

    else
        importClosed rawOf strings (\i -> Array.get i vals) r s


{-| Returns what the rows `wanted` are in one item, given all the rows of the
file and what they are in the run: the open ones with new type variables, the
same for the same number throughout the item, with the classes they had.
-}
importRowsFor : Dict String Int -> Array String -> Array Row -> Array Val -> List Int -> S -> ( List Val, S )
importRowsFor rawOf strings rows vals wanted s0 =
    case List.foldl (openStep rawOf strings rows vals) ( [], { vars = Dict.empty, made = Dict.empty, s = s0 } ) wanted of
        ( acc, o ) ->
            ( List.reverse acc, o.s )


{-| The variables and the open rows made so far for one item.
-}
type alias Opening =
    { vars : Dict Int TypeIds.MVarId
    , made : Dict Int Val
    , s : S
    }


openStep : Dict String Int -> Array String -> Array Row -> Array Val -> Int -> ( List Val, Opening ) -> ( List Val, Opening )
openStep rawOf strings rows vals i ( acc, o ) =
    case openRow rawOf strings rows vals i o of
        ( v, o1 ) ->
            ( v :: acc, o1 )


openRow : Dict String Int -> Array String -> Array Row -> Array Val -> Int -> Opening -> ( Val, Opening )
openRow rawOf strings rows vals i o =
    case ( Array.get i vals, Dict.get i o.made ) of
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
                                    Array.get k vals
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


openVar : Int -> Int -> Opening -> ( TypeIds.MVarId, Opening )
openVar ordinal class o =
    case Dict.get ordinal o.vars of
        Just id ->
            ( id, o )

        Nothing ->
            case freshVar class o.s of
                ( id, s1 ) ->
                    ( id, { o | vars = Dict.insert ordinal id o.vars, s = s1 } )


{-| `importRow` for a row whose types `vals` gives, with no open type among them.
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
            ( VType (Mono.MVar TypeIds.firstMVarId Mono.CEcoValue), s )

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


{-| Returns a new type variable of the class `varRow` writes as `class`.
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


{-| Interns a lambda instance with the entries its first mint makes in the member
table, as `LoopCheck.importLambda` does.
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


type alias Tokens =
    { tokens : List Engine.SigToken
    , shape : List Int
    , members : List Int
    , s : S
    }


importTokens : (Int -> Maybe Val) -> Int -> List Int -> List Int -> List Engine.SigToken -> S -> Maybe Tokens
importTokens vals count shape members acc s =
    if count <= 0 then
        Just { tokens = List.reverse acc, shape = shape, members = members, s = s }

    else
        case shape of
            0 :: rest ->
                importTokens vals (count - 1) rest members (Engine.SigUnknown :: acc) s

            kind :: size :: rest ->
                case importSigMembers vals (List.take size members) [] s of
                    Just ( ms, s1 ) ->
                        importTokens vals (count - 1) rest (List.drop size members) (Engine.SigSet (kind == 2) (List.sortBy sigMemberText ms) :: acc) s1

                    Nothing ->
                        Nothing

            _ ->
                Nothing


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


{-| A set's members are written sorted by their text (`Engine.memberTokens`).
-}
sigMemberText : Engine.SigMember -> String
sigMemberText m =
    case m of
        Engine.SigFamily f ->
            "f" ++ String.fromInt f

        Engine.SigMember id ->
            String.fromInt id


typeAt : (Int -> Maybe Val) -> Int -> Maybe Mono.MonoType
typeAt vals i =
    case vals i of
        Just (VType t) ->
            Just t

        _ ->
            Nothing


memberAt : (Int -> Maybe Val) -> Int -> Maybe Int
memberAt vals i =
    case vals i of
        Just (VMember mid) ->
            Just mid

        _ ->
            Nothing


mapAll : (a -> Maybe b) -> List a -> Maybe (List b)
mapAll f xs =
    mapAllGo f xs []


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


{-| What an item's numbers are in the run: its rows, strings and specs, and the
number of each closure. `rawOf` is as for `importRow`.
-}
type alias Env =
    { vals : Array Val
    , strings : Array String
    , specs : Array Int
    , uidOf : Int -> Int
    , rawOf : Dict String Int
    }


{-| An item read back.
-}
type alias Decoded =
    { node : Mono.MonoNode
    , completed : Mono.MonoType
    , writes : List Engine.LoopWrite
    }


{-| Reads an item's blob. Anything that is not as `encodeItem` writes it, or
that names a row with no meaning in this run, gives `Nothing`.
-}
decodeItem : Env -> Bytes -> Maybe Decoded
decodeItem env blob =
    BD.decode (BD.map3 Decoded (nodeD env) (typeD env) (listD (writeD env))) blob


{-| Reads a number that is not negative.
-}
tok : BD.Decoder Int
tok =
    UD.uintV


{-| Reads a list written by `listE`.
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
-}
listE : (a -> BE.Encoder) -> List a -> BE.Encoder
listE f xs =
    BE.sequence (UE.uintV (List.length xs) :: List.map f xs)


{-| Writes a row.
-}
rowEncoder : Row -> BE.Encoder
rowEncoder (Row tag nums ss kids) =
    BE.sequence [ u tag, listE u nums, listE u ss, listE u kids ]


{-| Reads a row.
-}
rowDecoder : BD.Decoder Row
rowDecoder =
    BD.map4 Row tok (listD tok) (listD tok) (listD tok)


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


orFail : Maybe a -> BD.Decoder a
orFail m =
    case m of
        Just x ->
            BD.succeed x

        Nothing ->
            BD.fail


strD : Env -> BD.Decoder String
strD env =
    tok |> BD.andThen (\i -> orFail (Array.get i env.strings))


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


memberD : Env -> BD.Decoder Int
memberD env =
    tok |> BD.andThen (\i -> orFail (memberAt (\k -> Array.get k env.vals) i))


specD : Env -> BD.Decoder Int
specD env =
    tok |> BD.andThen (\i -> orFail (Array.get i env.specs))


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


homeD : Env -> BD.Decoder ModuleName.Canonical
homeD env =
    BD.map3 (\author project moduleName -> ModuleName.Canonical ( author, project ) moduleName) (strD env) (strD env) (strD env)


lambdaD : Env -> BD.Decoder Mono.LambdaId
lambdaD env =
    BD.map2 (\k home -> Mono.AnonymousLambda home (env.uidOf k)) tok (homeD env)


srcLambdaD : Env -> BD.Decoder TypeIds.SrcLambdaId
srcLambdaD env =
    strD env |> BD.andThen (\holder -> orFail (Maybe.map Id.fromComparable (Dict.get holder env.rawOf)))


writeD : Env -> BD.Decoder Engine.LoopWrite
writeD env =
    tok
        |> BD.andThen
            (\k ->
                case k of
                    1 ->
                        BD.map Engine.WroteMuTied (memberD env)

                    2 ->
                        BD.map Engine.WroteFlexCtor (specD env)

                    3 ->
                        BD.map4 (\name key incoming t -> Engine.WrotePort { name = name, key = key, incoming = incoming, payloadType = t }) (strD env) (strD env) boolD (typeD env)

                    _ ->
                        BD.fail
            )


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


paramD : Env -> BD.Decoder ( String, Mono.MonoType )
paramD env =
    BD.map2 Tuple.pair (strD env) (typeD env)


namedD : Env -> BD.Decoder ( String, Mono.MonoExpr )
namedD env =
    BD.map2 Tuple.pair (strD env) (exprD env)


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


kindD : Env -> BD.Decoder Mono.ClosureKind
kindD env =
    BD.map (\k -> Mono.Known (Mono.ClosureKindId k)) (intD env)


abiD : Env -> BD.Decoder Mono.CaptureABI
abiD env =
    BD.map3 (\cs ps r -> { captureTypes = cs, paramTypes = ps, returnType = r }) (listD (typeD env)) (listD (typeD env)) (typeD env)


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


nonempty : List a -> Maybe (NE.Nonempty a)
nonempty xs =
    case xs of
        [] ->
            Nothing

        x :: rest ->
            Just (NE.Nonempty x rest)
