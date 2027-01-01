module Compiler.IR.Typed.TypeTable exposing
    ( Builder, empty, fromIds, intern, internMeta, add, size, collectStrings
    , TypeTable, freeze, reference, refMaybe, encoder
    , splitAt, collectRowStrings
    , Decoded, decoder, sharedDecoder, decoderWith, refDecoder, decodedTypes
    , noRows, rowsAfter, typeOfRow, widthOf
    )

{-| Each expression of a typed artifact carries a whole `Can.Type Name`, so the
same types occur again and again, and this module lets an encoding store each
distinct type once and refer to it by number.

A _type table_ is the list of the distinct types of one encoding, each
identified by its position, its _id_. An encoding that uses one writes the
table ahead of its body, and the body writes a type as its id, which is
called a _reference_.

Two types share an entry exactly when they are equal under Elm's `==`, which
compares the data a type carries. The arrow slot of a `TLambda`, a record
field's index, a record's extension variable, an alias's argument names and
whether an alias body is `Holey` or `Filled` all keep types apart. A record's
fields are a `Dict`, which `==` compares by its contents, so the order the
fields were inserted in does not matter. Two entries can still be written alike,
because `Can.arrowSlotToInt` keeps only the slot of an arrow stamped with a
solver root; the other slots are read back as `NoArrow`.

The table is filled in a `Builder` while the body is prepared: `intern` and
`internMeta` give a type its id as the body meets it, and the body keeps the id.
A type that is not yet present has its children entered first and then gets the
next id, so a row refers only to rows with smaller ids, and ids follow the order
in which the body first finishes each type. `freeze` turns the builder into a
`TypeTable`, against which `reference` writes the ids the body kept.

The rows write their strings through a `Compiler.Core.StringTable`, and
`collectStrings` gives those strings to the string collector.

On the wire the table is one byte giving the _reference width_, the number of
bytes each reference takes; an unsigned 32-bit big-endian count of rows; and
the rows in id order. The width is 1, 2 or 4 bytes, by the rule
`Compiler.Core.StringTable` uses for its index width. `decoder` reads the table
back into a `Decoded` in one forward pass, and `refDecoder` reads a reference
against it. `sharedDecoder` reads the same bytes and marks the rows that id
assignment needs to rewrite only once (`Compiler.IR.Typed.SharedType`).

A builder finds a type's id through interned types
(`Compiler.IR.Typed.TypeIntern`), which give each distinct type one _interned
id_; the builder records which row each interned id was given. The types may have
been interned before the builder is made: `TypeIds`, which `fromIds` takes, also
lists types by root solver variable, and `internMeta` looks an expression's type
up there before it interns the type part by part. Interned ids are not written:
the ids in the encoding are those of the rows.


# Building

@docs Builder, empty, fromIds, intern, internMeta, add, size, collectStrings


# Encoding

@docs TypeTable, freeze, reference, refMaybe, encoder
@docs splitAt, collectRowStrings


# Decoding

@docs Decoded, decoder, sharedDecoder, decoderWith, refDecoder, decodedTypes
@docs noRows, rowsAfter, typeOfRow, widthOf

-}

import Array exposing (Array)
import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StringTable as StringTable exposing (StringTable)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeVars as Vars
import Dict
import Fast
import Utils.Bytes.Decode as UBD
import Utils.Bytes.Direct as Direct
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
`internMeta`. It holds each `==`-distinct type once, its ids run from 0 upward
without gaps, and every type has a larger id than each of its children.

-}
type Builder
    = Builder
        { types : TypeIntern.Types
        , byVar : Array (List ( Can.Type Name, Int )) -- by root variable, with interned ids
        , rowOf : Array Int -- by interned id: the row's id, or -1 for no row
        , rev : List Entry -- the rows, last first
        , count : Int
        }


{-| The builder with no types in it.
-}
empty : Builder
empty =
    fromIds TypeIntern.emptyIds


{-| Returns a builder with no types in it that interns into `ids`, such as the
one `Compiler.Type.SolverRoots.stampAndInternNodes` makes for a module. The types
in `ids` get a row only when they are interned here.
-}
fromIds : TypeIntern.TypeIds -> Builder
fromIds ids =
    Builder { types = ids.types, byVar = ids.byVar, rowOf = Array.repeat (TypeIntern.size ids.types) (-1), rev = [], count = 0 }


{-| Returns the number of distinct types in the builder. Exposed for tests.
-}
size : Builder -> Int
size (Builder r) =
    r.count


{-| Returns the builder with `t` in it, as `intern` does, without the id of `t`.
Exposed for tests.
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


{-| Returns the id of `t`, the type of an expression whose root solver
variable is `maybeVar`, and the builder with `t` in it, as `intern` does.

When `t` equals one of the types the builder's `TypeIds` lists for that variable,
the interned id listed there is used. Otherwise `t` is interned part by part.

-}
internMeta : Maybe Vars.Variable -> Can.Type Name -> Builder -> ( Int, Builder )
internMeta maybeVar t ((Builder r) as b) =
    case maybeVar of
        Just (Vars.Pt v) ->
            case findStamped t (Maybe.withDefault [] (Array.get v r.byVar)) of
                Just gid ->
                    fileGid gid b

                Nothing ->
                    intern t b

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
children's rows, and returns its id. An id the builder's interner did not give
adds nothing and returns 0.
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
    List.foldl collectEntryStrings acc0 r.rev


{-| Gives the collector the strings that one row holds.
-}
collectEntryStrings : Entry -> StringTable.Collector -> StringTable.Collector
collectEntryStrings entry acc =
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


{-| Splits a table in two that are written in different places: the first `count` rows, and those after them. A reference to
one of the first rows can be written against either part, with the width of that part; the rows of the second part go on
with the ids where the first ends, and are read with `rowsAfter`.
-}
splitAt : Int -> TypeTable -> ( TypeTable, TypeTable )
splitAt count (TypeTable r) =
    ( TypeTable { r | entries = List.take count r.entries, count = count, width = widthFor count }
    , TypeTable { r | entries = List.drop count r.entries, count = r.count - count }
    )


{-| Gives the collector every string that the rows of a table hold, those of the rows it has after `splitAt`.
-}
collectRowStrings : TypeTable -> StringTable.Collector -> StringTable.Collector
collectRowStrings (TypeTable r) acc =
    List.foldl collectEntryStrings acc r.entries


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


{-| Returns the id of `t` in the table, or `Nothing` if the table has no row for
`t`. Exposed for tests.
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


{-| Encodes `id` as a reference: an unsigned big-endian number of the table's
reference width. `id` must be one that `intern` or `internMeta` gave for the
builder this table was frozen from, which is not checked.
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
`collectStrings` gives the collector, because `StringTable.string` crashes on a
string its table does not hold.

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

It is obtained only from `decoderWith` and the decoders made with it, which
succeed only when every row refers to rows before it, so each of its types is a
complete `Can.Type`. `id` is the type of the variables in the types.

-}
type Decoded id
    = Decoded (Array (Can.Type id)) Int


{-| Returns the types of a decoded table, each at its id. Exposed for tests.
-}
decodedTypes : Decoded id -> Array (Can.Type id)
decodedTypes (Decoded arr _) =
    arr


{-| Produces a decoder for a table written by `encoder`, with the types as they
were encoded; see `decoderWith`.
-}
decoder : StringTable -> BD.Decoder (Decoded Name)
decoder =
    decoderWith identity (\_ t -> t)


{-| Produces a decoder for a table written by `encoder`, with each row that may be
shared marked with its id (`SharedType.share`); see `decoderWith`.
-}
sharedDecoder : StringTable -> BD.Decoder (Decoded SharedType.Var)
sharedDecoder =
    decoderWith SharedType.Named SharedType.share


{-| Produces a decoder for a table written by `encoder`, reading strings with
`st`, which must be the string table the encoding was written against.

`toVar` makes a variable from its name, for type variables, extension variables
and alias parameters. `onRow` is given each row's id and type and returns the type
that references to the row give, those of later rows too.

A row refers only to rows before it, so each type is rebuilt from types already
decoded, in one forward pass. The decode fails on a row with an unknown tag and
on a reference to a row not yet read, the row itself included.

-}
decoderWith : (Name -> id) -> (Int -> Can.Type id -> Can.Type id) -> StringTable -> BD.Decoder (Decoded id)
decoderWith toVar onRow st =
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
                                        entryDecoder toVar st width arr
                                            |> BD.map (\t -> BD.Loop ( remaining - 1, Array.push (onRow (Array.length arr) t) arr ))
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
resolve : Array (Can.Type id) -> Int -> BD.Decoder (Can.Type id)
resolve arr id =
    case Array.get id arr of
        Just t ->
            BD.succeed t

        Nothing ->
            BD.fail


{-| Produces a decoder for one row written by `entryEncoder`, giving the
`Can.Type` it stands for, with its references resolved against `arr`, the
types of the rows read before it, and each variable made with `toVar`.

The arrow slot is read back with `Can.arrowSlotFromInt`. An alias whose flag
byte is anything other than 1 is read as `Holey`.

-}
entryDecoder : (Name -> id) -> StringTable -> Int -> Array (Can.Type id) -> BD.Decoder (Can.Type id)
entryDecoder toVar st width arr =
    let
        varD : BD.Decoder id
        varD =
            BD.map toVar (StringTable.stringDec st)

        refD : BD.Decoder (Can.Type id)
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
                        BD.map Can.TVar varD

                    2 ->
                        BD.map3 Can.TType (ModuleName.canonicalDecoderS st) (StringTable.stringDec st) (UBD.list refD)

                    3 ->
                        BD.map2
                            (\fields ext ->
                                Can.TRecord (Dict.fromList (List.map (\( k, i, t ) -> ( k, Can.FieldType i t )) fields)) ext
                            )
                            (UBD.list (BD.map3 (\k i t -> ( k, i, t )) (StringTable.stringDec st) UBD.uintV refD))
                            (UBD.maybe varD)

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
                            (UBD.list (BD.map2 Tuple.pair varD refD))
                            BD.unsignedInt8
                            refD

                    _ ->
                        BD.fail
            )


{-| Produces a decoder for a reference written by `reference`, giving the type it
names in the decoded table. It fails on an id the table does not have.
-}
refDecoder : Decoded id -> BD.Decoder (Can.Type id)
refDecoder (Decoded arr width) =
    rawRef width |> BD.andThen (resolve arr)



-- DECODING IN DIRECT STYLE


{-| A table without rows.
-}
noRows : Decoded id
noRows =
    Decoded Array.empty 1


{-| Returns the type of a row by its id, for a reference that was read as a number, or `Nothing` if there is no such row.
-}
typeOfRow : Decoded id -> Int -> Maybe (Can.Type id)
typeOfRow (Decoded arr _) id =
    Array.get id arr


{-| Returns the number of bytes of a reference to a row of a table that was read.
-}
widthOf : Decoded id -> Int
widthOf (Decoded _ width) =
    width


{-| A decoder in the direct style of `Fast` for the rows that `encoder` writes, with `toVar`, `onRow` and `st` as `decoderWith` takes them. The rows go on
after those of `before`, which are the first part of a table that `splitAt` has split; with `noRows` it reads a whole table. The references that are read
against the result have the width of this part.
-}
rowsAfter : (Name -> id) -> (Int -> Can.Type id -> Can.Type id) -> StringTable -> Decoded id -> Fast.Decoder (Decoded id)
rowsAfter toVar onRow st (Decoded before _) b off =
    let
        ( o1, width ) =
            Fast.unsignedInt8 b off

        ( o2, count ) =
            Fast.unsignedInt32 Bytes.BE b o1
    in
    rowsGo { toVar = toVar, onRow = onRow, strings = st.idxToStr, wide = st.width, width = width } b o2 count before


type alias RowReader id =
    { toVar : Name -> id
    , onRow : Int -> Can.Type id -> Can.Type id
    , strings : Array String
    , wide : Int
    , width : Int
    }


rowsGo : RowReader id -> Bytes.Bytes -> Int -> Int -> Array (Can.Type id) -> ( Int, Decoded id )
rowsGo r b off left arr =
    if left <= 0 || off >= Fast.bad then
        ( off, Decoded arr r.width )

    else
        let
            ( o, t ) =
                rowAt r arr b off
        in
        rowsGo r b o (left - 1) (Array.push (r.onRow (Array.length arr) t) arr)


{-| Reads a number of 1, 2 or 4 bytes.
-}
numberAt : Int -> Fast.Decoder Int
numberAt width b off =
    if width == 1 then
        Fast.unsignedInt8 b off

    else if width == 2 then
        Fast.unsignedInt16 Bytes.BE b off

    else
        Fast.unsignedInt32 Bytes.BE b off


stringAt : RowReader id -> Fast.Decoder String
stringAt r b off =
    let
        ( o, i ) =
            numberAt r.wide b off
    in
    case Array.get i r.strings of
        Just s ->
            ( o, s )

        Nothing ->
            ( Fast.bad, "" )


varAt : RowReader id -> Fast.Decoder id
varAt r b off =
    let
        ( o, name ) =
            stringAt r b off
    in
    ( o, r.toVar name )


{-| Reads a reference to a row before the one that is being read.
-}
refAt : RowReader id -> Array (Can.Type id) -> Fast.Decoder (Can.Type id)
refAt r arr b off =
    let
        ( o, i ) =
            numberAt r.width b off
    in
    case Array.get i arr of
        Just t ->
            ( o, t )

        Nothing ->
            ( Fast.bad, Can.TUnit )


homeAt : RowReader id -> Fast.Decoder ModuleName.Canonical
homeAt r b off =
    let
        ( o1, author ) =
            stringAt r b off

        ( o2, project ) =
            stringAt r b o1

        ( o3, name ) =
            stringAt r b o2
    in
    ( o3, ModuleName.Canonical ( author, project ) name )


rowAt : RowReader id -> Array (Can.Type id) -> Fast.Decoder (Can.Type id)
rowAt r arr b off =
    let
        ( o0, tag ) =
            Fast.unsignedInt8 b off
    in
    if o0 >= Fast.bad then
        ( Fast.bad, Can.TUnit )

    else
        case tag of
            0 ->
                let
                    ( o1, slot ) =
                        Direct.uintV b o0

                    ( o2, from ) =
                        refAt r arr b o1

                    ( o3, to ) =
                        refAt r arr b o2
                in
                ( o3, Can.TLambda (Can.arrowSlotFromInt slot) from to )

            1 ->
                let
                    ( o1, var ) =
                        varAt r b o0
                in
                ( o1, Can.TVar var )

            2 ->
                let
                    ( o1, home ) =
                        homeAt r b o0

                    ( o2, name ) =
                        stringAt r b o1

                    ( o3, count ) =
                        Fast.unsignedInt32 Bytes.BE b o2

                    ( o4, args ) =
                        Fast.list count (refAt r arr) b o3
                in
                ( o4, Can.TType home name args )

            3 ->
                let
                    ( o1, count ) =
                        Fast.unsignedInt32 Bytes.BE b o0

                    ( o2, fields ) =
                        fieldsGo r arr b o1 count Dict.empty

                    ( o3, open ) =
                        Fast.unsignedInt8 b o2
                in
                if open == 0 then
                    ( o3, Can.TRecord fields Nothing )

                else
                    let
                        ( o4, var ) =
                            varAt r b o3
                    in
                    ( o4, Can.TRecord fields (Just var) )

            4 ->
                ( o0, Can.TUnit )

            5 ->
                let
                    ( o1, first ) =
                        refAt r arr b o0

                    ( o2, second ) =
                        refAt r arr b o1

                    ( o3, more ) =
                        Fast.unsignedInt8 b o2
                in
                if more == 0 then
                    ( o3, Can.TTuple first second Nothing )

                else
                    let
                        ( o4, third ) =
                            refAt r arr b o3
                    in
                    ( o4, Can.TTuple first second (Just third) )

            6 ->
                let
                    ( o1, home ) =
                        homeAt r b o0

                    ( o2, name ) =
                        stringAt r b o1

                    ( o3, count ) =
                        Fast.unsignedInt32 Bytes.BE b o2

                    ( o4, args ) =
                        Fast.list count (Fast.map2 Tuple.pair (varAt r) (refAt r arr)) b o3

                    ( o5, filled ) =
                        Fast.unsignedInt8 b o4

                    ( o6, body ) =
                        refAt r arr b o5
                in
                ( o6
                , Can.TAlias home
                    name
                    args
                    (if filled == 1 then
                        Can.Filled body

                     else
                        Can.Holey body
                    )
                )

            _ ->
                ( Fast.bad, Can.TUnit )


fieldsGo : RowReader id -> Array (Can.Type id) -> Bytes.Bytes -> Int -> Int -> Dict.Dict Name (Can.FieldType id) -> ( Int, Dict.Dict Name (Can.FieldType id) )
fieldsGo r arr b off left acc =
    if left <= 0 || off >= Fast.bad then
        ( off, acc )

    else
        let
            ( o1, name ) =
                stringAt r b off

            ( o2, index ) =
                Direct.uintV b o1

            ( o3, t ) =
                refAt r arr b o2
        in
        fieldsGo r arr b o3 (left - 1) (Dict.insert name (Can.FieldType index t) acc)
