module Compiler.IR.Canonical.TypeTable exposing
    ( Builder, empty, fromIds, intern, internStamped, internShared, add, size, collectStrings
    , Entry, rows
    , TypeTable, freeze, reference, refMaybe, encoder
    , Decoded, decoder, refDecoder, decodedTypes
    )

{-| A typed artifact repeats the same types many times over, and this
module lets its encoding store each distinct type once and refer to it by
number.

Each expression of a typed artifact carries a whole `Can.Type Name`, so the
same types occur again and again in an encoding of it.
A _type table_ is the list of the distinct types of one encoding, each
identified by its position, its _id_. An encoding that uses one writes the
table ahead of its body, and the body writes each type as its id, which is
called a _reference_.

Two types share an entry exactly when they are equal under Elm's `==`, which
compares the data a type carries. The arrow slot of a `TLambda`, a record
field's index, a record's extension variable, an alias's argument names and
whether an alias body is `Holey` or `Filled` all keep types apart. A record's
fields are a `Dict`, which `==` compares by its contents, so the order the
fields were inserted in does not matter.

The table is filled in a `Builder` while the body is prepared: `intern` gives
each type of the body its id as the body meets it, and the body keeps the id.
Interning a type that is not yet present interns its children first and then
gives the type the next id, so a row refers only to rows with smaller ids, and
ids follow the order in which the body first finishes each type. `freeze`
turns the builder into a `TypeTable`, against which `reference` writes the ids
the body kept. Since every id comes from `intern`, the body cannot refer to a
type the table lacks.

The rows write their strings through a `Compiler.Core.StringTable`, and
`collectStrings` gives those strings to the string collector.

On the wire the table is one byte giving the _reference width_, the number of
bytes each reference takes; an unsigned 32-bit big-endian count of rows; and
the rows in id order. The width is 1, 2 or 4 bytes, by the rule
`Compiler.Core.StringTable` uses for its index width. `decoder` reads the table
back into a `Decoded` in one forward pass, and `refDecoder` reads a reference
against it.

A builder finds a type's id through the module's interned types
(`Compiler.IR.Canonical.TypeIntern`), which number each distinct type once: a
type's interned id says which row it is, and an `Array` maps interned ids to
row ids. The arrow-root stamping interns every node type as it stamps it and
hands the builder those types, by root solver variable, as `TypeIds`
(`fromIds`), so `internStamped` usually finds an expression's id with one pointer
compare and no walk. A type it does not find there is interned structurally.
Interned ids never reach the bytes: rows are numbered in the order the body
first finishes each type, as described above.


# Building

@docs Builder, empty, fromIds, intern, internStamped, internShared, add, size, collectStrings
@docs Entry, rows


# Encoding

@docs TypeTable, freeze, reference, refMaybe, encoder


# Decoding

@docs Decoded, decoder, refDecoder, decodedTypes

-}

import Array exposing (Array)
import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StringTable as StringTable exposing (StringTable)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.TypeIntern as TypeIntern
import Dict
import Utils.Bytes.Decode as UBD
import Utils.Bytes.Encode as UBE



-- ENTRIES


{-| One row of the table: a `Can.Type` constructor with each child type
replaced by the child's id.

`ELambda` carries the arrow slot as `Can.arrowSlotToInt` gives it, then the
ids of the argument and the result.

`ERecord` carries each field as its name, its field index and its type's id,
in field-name order, followed by the extension variable.

`ETuple` carries the ids of the first two elements, then that of the third, if
any.

`EAlias` carries the home module and the alias name, each argument's name with
its type's id, `True` for a `Filled` body and `False` for a `Holey` one, and
the body's id.

`EVar`, `EType` and `EUnit` mirror their `Can.Type` constructors.

-}
type Entry
    = ELambda Int Int Int
    | EVar Name
    | EType ModuleName.Canonical Name (List Int)
    | ERecord (List ( Name, Int, Int )) (Maybe Name)
    | EUnit
    | ETuple Int Int (Maybe Int)
    | EAlias ModuleName.Canonical Name (List ( Name, Int )) Bool Int



-- BUILDER


{-| A type table being filled: the distinct types interned so far, each with
its id.

A builder starts as `empty` or `fromIds` and grows by `add`, `intern` and
`internStamped`. It holds each `==`-distinct type once, its ids run from 0 upward
without gaps, and every type has a larger id than each of its children.

It keeps the module's interned types, the stamped types of each root solver
variable (indexed by the variable) with their interned ids, and for each
interned id the row id it was given, or -1. `aliasIds` is the memo of
`internShared`, and stays empty in a builder that is filled only by `intern` and
`internStamped`.

-}
type Builder
    = Builder
        { types : TypeIntern.Types
        , byVar : Array (List ( Can.Type Name, Int ))
        , rowOf : Array Int
        , rev : List Entry
        , count : Int
        , aliasIds : TypeIntern.AliasIds
        }


{-| The builder with no types in it.
-}
empty : Builder
empty =
    fromIds TypeIntern.emptyIds


{-| The builder with no types in it that interns into `ids`, the interned
types and the stamped types by root variable that the arrow-root stamping made
for the module (`SolverRoots.stampAndInternNodes`).
-}
fromIds : TypeIntern.TypeIds -> Builder
fromIds ids =
    Builder { types = ids.types, byVar = ids.byVar, rowOf = Array.repeat (TypeIntern.size ids.types) (-1), rev = [], count = 0, aliasIds = Dict.empty }


{-| Returns the number of distinct types interned so far.

Test hook: no production code calls it. `TypeTableTest` measures builders with
it.

-}
size : Builder -> Int
size (Builder r) =
    r.count


{-| Returns the builder with `t` interned, as `intern` does, without its id.

Test hook: no production code calls it. `TypeTableTest` fills builders with it.

-}
add : Can.Type Name -> Builder -> Builder
add t b =
    Tuple.second (intern t b)


{-| Returns the id of `t` and the builder with `t` in it.

The type is interned structurally (`TypeIntern.internType`), which gives
equal types one interned id. A type whose interned id already has a row keeps
that row's id and adds nothing. A new type has its children given rows first,
in the order its row lists them (a record's fields in field-name order), and
then gets the next id.

-}
intern : Can.Type Name -> Builder -> ( Int, Builder )
intern t (Builder r) =
    let
        ( gid, types1 ) =
            TypeIntern.internType t r.types
    in
    fileGid gid (Builder { r | types = types1 })


{-| Returns the id of `t` and the builder with `t` in it, as `intern` does, but
walks the body of an alias without arguments only the first time the builder
meets the alias (`TypeIntern.internTypeShared`), so that aliases nested in one
another do not cost their expanded size.

It is right only for types in which every use of such an alias has an equal
body, as in an interface made by `Compiler.IR.Canonical.Interface.fromModule`,
and only while one builder is given the types of one interface. Of two bodies
for one alias, the second would silently get the first one's id.

-}
internShared : Can.Type Name -> Builder -> ( Int, Builder )
internShared t (Builder r) =
    let
        ( gid, ( aliasIds1, types1 ) ) =
            TypeIntern.internTypeShared t ( r.aliasIds, r.types )
    in
    fileGid gid (Builder { r | types = types1, aliasIds = aliasIds1 })


{-| Returns the rows of the builder in id order. A row depends only on the
structure of its type and on the types interned before it, so two builders given
equal lists of types in one order have equal rows.
-}
rows : Builder -> List Entry
rows (Builder r) =
    List.reverse r.rev


{-| Returns the id of `t`, the type of an expression whose root solver
variable is number `v`, and the builder with `t` in it, as `intern` does.

When `t` is one of the types the stamping made for that variable, their
interned id is used, found with `==`, which is one pointer compare when `t` is
that very object, as it is for an expression the stamping typed. Otherwise
`t` is interned structurally.

-}
internStamped : Int -> Can.Type Name -> Builder -> ( Int, Builder )
internStamped v t ((Builder r) as b) =
    case findStamped t (Maybe.withDefault [] (Array.get v r.byVar)) of
        Just gid ->
            fileGid gid b

        Nothing ->
            intern t b


{-| Returns the interned id of the first of `entries` whose type is `t`.
-}
findStamped : Can.Type Name -> List ( Can.Type Name, Int ) -> Maybe Int
findStamped t entries =
    case entries of
        [] ->
            Nothing

        ( t0, gid ) :: rest ->
            if t0 == t then
                Just gid

            else
                findStamped t rest


{-| Returns the row id of the interned type `gid` and the builder with it,
adding its row, children first, if it has none yet.
-}
fileGid : Int -> Builder -> ( Int, Builder )
fileGid gid ((Builder r) as b) =
    case Array.get gid r.rowOf of
        Just lid ->
            if lid >= 0 then
                ( lid, b )

            else
                fileNew gid b

        Nothing ->
            fileNew gid b


{-| Adds the row of the interned type `gid`, which has none yet, after its
children's rows, and returns its id. Every id the interner gave has a type, so
the `Nothing` case never happens.
-}
fileNew : Int -> Builder -> ( Int, Builder )
fileNew gid ((Builder r) as b) =
    case TypeIntern.row gid r.types of
        Just rw ->
            let
                ( entry, Builder r1 ) =
                    fileChildren rw b

                id : Int
                id =
                    r1.count
            in
            ( id, Builder { r1 | rowOf = setGrow gid id r1.rowOf, rev = entry :: r1.rev, count = id + 1 } )

        Nothing ->
            ( 0, b )


{-| Returns `arr` with `v` at index `i`, first growing it with -1s if it is
shorter than `i + 1`: types interned after the stamping have ids past its end.
-}
setGrow : Int -> Int -> Array Int -> Array Int
setGrow i v arr =
    let
        n : Int
        n =
            Array.length arr
    in
    if i < n then
        Array.set i v arr

    else
        Array.set i v (Array.append arr (Array.repeat (i + 1 - n) (-1)))


{-| Returns the row ids of the interned types `gids`, in order, adding rows as
`fileGid` does.
-}
fileList : List Int -> Builder -> ( List Int, Builder )
fileList gids b =
    let
        ( rev, b1 ) =
            List.foldl (\g ( acc, bb ) -> let ( l, bb1 ) = fileGid g bb in ( l :: acc, bb1 )) ( [], b ) gids
    in
    ( List.reverse rev, b1 )


{-| Gives the children of the interned row `rw` their rows, in the order the
table's row lists them, and returns that row with the children's row ids.
-}
fileChildren : TypeIntern.Row -> Builder -> ( Entry, Builder )
fileChildren rw b =
    case rw of
        TypeIntern.RLambda slot x y ->
            let
                ( ix, b1 ) =
                    fileGid x b

                ( iy, b2 ) =
                    fileGid y b1
            in
            ( ELambda (Can.arrowSlotToInt slot) ix iy, b2 )

        TypeIntern.RVar n ->
            ( EVar n, b )

        TypeIntern.RType home name args ->
            let
                ( is, b1 ) =
                    fileList args b
            in
            ( EType home name is, b1 )

        TypeIntern.RRecord fields ext ->
            let
                ( rev, b1 ) =
                    List.foldl (\( k, i, g ) ( acc, bb ) -> let ( l, bb1 ) = fileGid g bb in ( ( k, i, l ) :: acc, bb1 )) ( [], b ) fields
            in
            ( ERecord (List.reverse rev) ext, b1 )

        TypeIntern.RUnit ->
            ( EUnit, b )

        TypeIntern.RTuple x y cs ->
            let
                ( ix, b1 ) =
                    fileGid x b

                ( iy, b2 ) =
                    fileGid y b1

                ( ic, b3 ) =
                    case cs of
                        Just c ->
                            Tuple.mapFirst Just (fileGid c b2)

                        Nothing ->
                            ( Nothing, b2 )
            in
            ( ETuple ix iy ic, b3 )

        TypeIntern.RAlias home name args filled body ->
            let
                ( rev, b1 ) =
                    List.foldl (\( n, g ) ( acc, bb ) -> let ( l, bb1 ) = fileGid g bb in ( ( n, l ) :: acc, bb1 )) ( [], b ) args

                ( ib, b2 ) =
                    fileGid body b1
            in
            ( EAlias home name (List.reverse rev) filled ib, b2 )


{-| Returns the collector after giving it the strings the rows of the builder
write: type variable names, the home modules and names of types and aliases,
record field names and extension variables, and alias argument names.

Each distinct type is visited once, however many times it was interned.

-}
collectStrings : Builder -> StringTable.Collector -> StringTable.Collector
collectStrings (Builder r) acc0 =
    List.foldl
        (\entry acc ->
            case entry of
                EVar n ->
                    StringTable.add n acc

                EType home name _ ->
                    acc
                        |> ModuleName.collectStringsFromCanonical home
                        |> StringTable.add name

                ERecord fields ext ->
                    let
                        withFields : StringTable.Collector
                        withFields =
                            List.foldl (\( k, _, _ ) a -> StringTable.add k a) acc fields
                    in
                    case ext of
                        Just e ->
                            StringTable.add e withFields

                        Nothing ->
                            withFields

                EAlias home name args _ _ ->
                    List.foldl (\( n, _ ) a -> StringTable.add n a)
                        (acc
                            |> ModuleName.collectStringsFromCanonical home
                            |> StringTable.add name
                        )
                        args

                ELambda _ _ _ ->
                    acc

                EUnit ->
                    acc

                ETuple _ _ _ ->
                    acc
        )
        acc0
        r.rev



-- FROZEN TABLE


{-| A finished type table, against which the types of a body are written as
references.

It is made by `freeze`, and holds the types of the builder it was made from,
with the same ids.

-}
type TypeTable
    = TypeTable
        { types : TypeIntern.Types
        , rowOf : Array Int
        , entries : List Entry
        , count : Int
        , width : Int
        }


{-| Returns the finished table for a builder, with the same ids.

Its reference width is the smallest of 1, 2 and 4 bytes that can hold every
id: 1 byte for up to 256 types, 2 bytes for up to 65,536, and 4 bytes beyond
that, the rule `Compiler.Core.StringTable` uses for its index width.

-}
freeze : Builder -> TypeTable
freeze (Builder r) =
    TypeTable
        { types = r.types
        , rowOf = r.rowOf
        , entries = List.reverse r.rev
        , count = r.count
        , width = widthFor r.count
        }


{-| Returns the number of bytes a reference takes in a table of `count` types:
1 for up to 256, 2 for up to 65,536, and 4 beyond that.
-}
widthFor : Int -> Int
widthFor count =
    if count <= 256 then
        1

    else if count <= 65536 then
        2

    else
        4


{-| Returns the id of `t` in the table, or `Nothing` if `t` was never interned.

Test hook: no production code calls it. `TypeTableTest` checks ids with it.

-}
refMaybe : TypeTable -> Can.Type Name -> Maybe Int
refMaybe (TypeTable r) t =
    let
        ( gid, _ ) =
            TypeIntern.internType t r.types
    in
    case Array.get gid r.rowOf of
        Just lid ->
            if lid >= 0 then
                Just lid

            else
                Nothing

        Nothing ->
            Nothing


{-| Encodes the id `id`, as `intern` gave it for the builder this table was
frozen from, as a reference: an unsigned big-endian number of the table's
reference width.
-}
reference : TypeTable -> Int -> BE.Encoder
reference (TypeTable r) id =
    refEncoder r.width id


{-| Encodes `id` as an unsigned big-endian number of `width` bytes. A `width`
other than 1 or 2 is taken as 4.
-}
refEncoder : Int -> Int -> BE.Encoder
refEncoder width id =
    if width == 1 then
        BE.unsignedInt8 id

    else if width == 2 then
        BE.unsignedInt16 Bytes.BE id

    else
        BE.unsignedInt32 Bytes.BE id


{-| Encodes the table: one byte giving the reference width, the number of rows
as an unsigned 32-bit big-endian number, and then the rows in id order.

The strings in the rows are written with `StringTable.string` against the
given string table. Unless that table is `disabled`, it must hold every string
`collectStrings` gave the collector: a string it does not hold is written,
without error, as index 0, which belongs to another string or to none.

-}
encoder : StringTable -> TypeTable -> BE.Encoder
encoder st (TypeTable r) =
    BE.sequence
        [ BE.unsignedInt8 r.width
        , BE.unsignedInt32 Bytes.BE r.count
        , BE.sequence (List.map (entryEncoder st r.width) r.entries)
        ]


{-| Encodes one row: a tag byte from 0 to 6, in the order of `Entry`'s
constructors as `ELambda`, `EVar`, `EType`, `ERecord`, `EUnit`, `ETuple`,
`EAlias`, then the row's data in the order the constructor holds it.

Child ids are written as references `width` bytes wide. The arrow slot and a
field index are varints, every list has a 32-bit length prefix, the extension
variable is a `Utils.Bytes.Encode.maybe`, and an alias's `Filled` flag is the
byte 1 and `Holey` the byte 0.

-}
entryEncoder : StringTable -> Int -> Entry -> BE.Encoder
entryEncoder st width entry =
    let
        refE : Int -> BE.Encoder
        refE =
            refEncoder width
    in
    case entry of
        ELambda slot a b ->
            BE.sequence [ BE.unsignedInt8 0, UBE.uintV slot, refE a, refE b ]

        EVar n ->
            BE.sequence [ BE.unsignedInt8 1, StringTable.string st n ]

        EType home name args ->
            BE.sequence
                [ BE.unsignedInt8 2
                , ModuleName.canonicalEncoderS st home
                , StringTable.string st name
                , UBE.list refE args
                ]

        ERecord fields ext ->
            BE.sequence
                [ BE.unsignedInt8 3
                , UBE.list
                    (\( k, i, id ) -> BE.sequence [ StringTable.string st k, UBE.uintV i, refE id ])
                    fields
                , UBE.maybe (StringTable.string st) ext
                ]

        EUnit ->
            BE.unsignedInt8 4

        ETuple a b cs ->
            BE.sequence [ BE.unsignedInt8 5, refE a, refE b, UBE.maybe refE cs ]

        EAlias home name args filled body ->
            BE.sequence
                [ BE.unsignedInt8 6
                , ModuleName.canonicalEncoderS st home
                , StringTable.string st name
                , UBE.list (\( n, id ) -> BE.sequence [ StringTable.string st n, refE id ]) args
                , BE.unsignedInt8
                    (if filled then
                        1

                     else
                        0
                    )
                , refE body
                ]



-- DECODING


{-| A type table read back from its encoding, against which `refDecoder`
reads references.

It is obtained only from `decoder`, which succeeds only when every row refers
to rows before it, so each of its types is a complete `Can.Type`.

-}
type Decoded
    = Decoded (Array (Can.Type Name)) Int


{-| Returns the types of a decoded table, each at its id.

Test hook: no production code calls it. `TypeTableTest` and
`TypedOptimizedCodecTest` read decoded tables through it.

-}
decodedTypes : Decoded -> Array (Can.Type Name)
decodedTypes (Decoded arr _) =
    arr


{-| Produces a decoder for a table written by `encoder`, reading strings with
`st`, which must be the string table the encoding was written against.

A row refers only to rows before it, so each type is rebuilt from types already
decoded, in one forward pass. The decode fails on a row with an unknown tag and
on a reference to a row not yet read, the row itself included.

-}
decoder : StringTable -> BD.Decoder Decoded
decoder st =
    BD.unsignedInt8
        |> BD.andThen
            (\width ->
                BD.unsignedInt32 Bytes.BE
                    |> BD.andThen
                        (\count ->
                            BD.loop ( count, Array.empty )
                                (\( remaining, arr ) ->
                                    if remaining <= 0 then
                                        BD.succeed (BD.Done (Decoded arr width))

                                    else
                                        entryDecoder st width arr
                                            |> BD.map (\t -> BD.Loop ( remaining - 1, Array.push t arr ))
                                )
                        )
            )


{-| Produces a decoder for an id written as an unsigned big-endian number of
`width` bytes. A `width` other than 1 or 2 is read as 4.
-}
rawRef : Int -> BD.Decoder Int
rawRef width =
    if width == 1 then
        BD.unsignedInt8

    else if width == 2 then
        BD.unsignedInt16 Bytes.BE

    else
        BD.unsignedInt32 Bytes.BE


{-| Produces a decoder that gives the type at `id` in `arr`, and fails if `arr`
has nothing at `id`.
-}
resolve : Array (Can.Type Name) -> Int -> BD.Decoder (Can.Type Name)
resolve arr id =
    case Array.get id arr of
        Just t ->
            BD.succeed t

        Nothing ->
            BD.fail


{-| Produces a decoder for one row written by `entryEncoder`, giving the
`Can.Type` it stands for, with its references resolved against `arr`, the
types of the rows read before it.

The arrow slot is read back with `Can.arrowSlotFromInt`. An alias whose flag
byte is anything other than 1 is read as `Holey`.

-}
entryDecoder : StringTable -> Int -> Array (Can.Type Name) -> BD.Decoder (Can.Type Name)
entryDecoder st width arr =
    let
        refD : BD.Decoder (Can.Type Name)
        refD =
            rawRef width |> BD.andThen (resolve arr)
    in
    BD.unsignedInt8
        |> BD.andThen
            (\tag ->
                case tag of
                    0 ->
                        BD.map3 (\slot a b -> Can.TLambda (Can.arrowSlotFromInt slot) a b) UBD.uintV refD refD

                    1 ->
                        BD.map Can.TVar (StringTable.stringDec st)

                    2 ->
                        BD.map3 Can.TType (ModuleName.canonicalDecoderS st) (StringTable.stringDec st) (UBD.list refD)

                    3 ->
                        BD.map2
                            (\fields ext ->
                                Can.TRecord (Dict.fromList (List.map (\( k, i, t ) -> ( k, Can.FieldType i t )) fields)) ext
                            )
                            (UBD.list (BD.map3 (\k i t -> ( k, i, t )) (StringTable.stringDec st) UBD.uintV refD))
                            (UBD.maybe (StringTable.stringDec st))

                    4 ->
                        BD.succeed Can.TUnit

                    5 ->
                        BD.map3 Can.TTuple refD refD (UBD.maybe refD)

                    6 ->
                        BD.map5
                            (\home name args filled body ->
                                Can.TAlias home
                                    name
                                    args
                                    (if filled == 1 then
                                        Can.Filled body

                                     else
                                        Can.Holey body
                                    )
                            )
                            (ModuleName.canonicalDecoderS st)
                            (StringTable.stringDec st)
                            (UBD.list (BD.map2 Tuple.pair (StringTable.stringDec st) refD))
                            BD.unsignedInt8
                            refD

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a reference written by `reference`, giving the type it
names in the decoded table. It fails on an id the table does not have.
-}
refDecoder : Decoded -> BD.Decoder (Can.Type Name)
refDecoder (Decoded arr width) =
    rawRef width |> BD.andThen (resolve arr)

