module Compiler.Facts.Parts exposing
    ( Name, nameOf, Stored
    , Part, SpecRows, Offers, Ask, encodePart, decodePart
    , Index, PartRow, SpecRow, encodeIndex, decodeIndex, FileHashes, withFiles
    , formatVersion, nameE, nameD, memberHashE, memberHashD, versioned
    )

{-| The files in which a build leaves facts about its specializations and lambdas for the next one
(`Compiler.Facts.Assemble` makes them, `Compiler.GenerateMlir.Store` holds them).

The program is cut in _parts_: the specializations of an output unit are a part, with those of its module that were
inlined everywhere and dropped. There is one file for each part, named by a hash of its bytes, and one _index_, which names
the files of all parts.

No file has a number of the build. A specialization is named by a hash of its symbol (`Name`), and a member of a lambda set
by its hash (`Compiler.Monomorphize.Solver.MemberNames`). Each file has tables of the strings, types and names in it, and all
else in the file refers to these by position. The tables are in the order in which the file first needs an entry. So a file's bytes
follow from what it says.

@docs Name, nameOf, Stored


# Parts

@docs Part, SpecRows, Offers, Ask, encodePart, decodePart


# The index

@docs Index, PartRow, SpecRow, encodeIndex, decodeIndex, FileHashes, withFiles


# Format

@docs formatVersion, nameE, nameD, memberHashE, memberHashD, versioned

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.StableHash as StableHash
import Compiler.Monomorphize.Solver.SpecCodec as Codec
import Set


{-| The version of both files. It has to change with their layout and with that of a row (`Compiler.Facts.Rows`).
-}
formatVersion : Int
formatVersion =
    7


{-| The name of a specialization in every build: both lanes of the hash of its symbol.
-}
type alias Name =
    ( Int, Int )


{-| Returns the name that goes with a symbol.
-}
nameOf : String -> Name
nameOf symbol =
    StableHash.finishW (StableHash.stringW symbol StableHash.initW)


{-| A row of `Compiler.Facts.Rows` as it is in a file. The numbers in `blob` are positions in the lists, and these have
positions in the tables of the file. `lambdas` has the symbols of closures as strings, with an empty one for a closure that the
final program does not have, and `vars` is the number of type variables.
-}
type alias Stored =
    { rows : List Int
    , strings : List Int
    , specs : List Int
    , lambdas : List Int
    , vars : Int
    , blob : Bytes
    }



-- ====== PARTS ======


{-| The facts of a part.

  - `label` is the label of its output unit (`Compiler.GenerateMlir.Units.unitLabel`), and `unit` the key of the unit in the
    cache, or empty when it has no unit since all of its specializations were dropped.
  - `hoisted` is the number of constants in it that were moved out of functions.
  - `specs` are its specializations, by symbol. They are the first in `names`, in the same order.
  - `asks` has, for each other part that it reads, the names it reads there and a hash of their values.
  - `through` are those of other parts that code generation reads for it although it does not refer to them: they are in bodies of others that it
    copies.
  - `layouts` are the types whose layout the slices of the unit have in them, and `layoutsHash` is one hash of
    these layouts. `erasures` are all types that its nodes had before the representations were chosen, and those of nodes copied into them.
    `tested` are the types on the paths of its `case`s then. A type is a position in `rows`.
  - `members` are the members of lambda sets in those types, also as positions in `rows`, each with what it stands for if it
    is no lambda, as text (`Compiler.Facts.Rows.originText`), or an empty text.

-}
type alias Part =
    { label : String
    , unit : String
    , hoisted : Int
    , strings : List String
    , rows : List Codec.Row
    , names : List Name
    , specs : List SpecRows
    , asks : List Ask
    , through : List Int
    , layouts : List Int
    , layoutsHash : Name
    , erasures : List Int
    , tested : List Int
    , members : List ( Int, Int )
    }


{-| The facts of a specialization: its rows, a hash of what each step sees of it, the hash of its slice (or an empty string),
and the specializations it refers to: as the monomorphizer made it, once inlining is done, and in the final program. `stamped` are
those that its calls through a function value name in the final program, `copies` those whose body the inliner copied into it, and `called` those that it
keeps in the program once inlining is done through the lambdas it calls (`Compiler.MonoOpt.AbiCloning.calledHomes`). All of these are positions in `names`.
-}
type alias SpecRows =
    { symbol : String
    , source : Maybe Stored
    , inline : Maybe Stored
    , optimize : Maybe Stored
    , closures : Maybe Stored
    , emit : Maybe Stored
    , offers : Offers
    , slice : String
    , before : List Int
    , inlined : List Int
    , final : List Int
    , stamped : List Int
    , copies : List Int
    , called : List Int
    }


{-| A hash of what each step sees of a specialization when it works on another one.
-}
type alias Offers =
    { source : Name
    , inline : Name
    , optimize : Name
    , emit : Name
    }


{-| The names that a part reads in another part, as positions in `names`, and a hash of their values.
-}
type alias Ask =
    { part : String
    , names : List Int
    , values : Name
    }


{-| Writes a part.
-}
encodePart : Part -> Bytes
encodePart part =
    BE.encode
        (BE.sequence
            [ Codec.u formatVersion
            , Codec.stringE part.label
            , hashE part.unit
            , Codec.u part.hoisted
            , Codec.listE Codec.stringE part.strings
            , Codec.listE Codec.rowEncoder part.rows
            , Codec.listE nameE part.names
            , Codec.listE specRowsE part.specs
            , Codec.listE askE part.asks
            , numbersE part.through
            , numbersE part.layouts
            , nameE part.layoutsHash
            , numbersE part.erasures
            , numbersE part.tested
            , Codec.listE (\( member, origin ) -> BE.sequence [ Codec.u member, Codec.u origin ]) part.members
            ]
        )


{-| Reads a part, or gives `Nothing` for bytes that are not one of this format.
-}
decodePart : Bytes -> Maybe Part
decodePart bytes =
    BD.decode (versioned partD) bytes


partD : BD.Decoder Part
partD =
    BD.succeed Part
        |> ap Codec.stringD
        |> ap hashD
        |> ap Codec.tok
        |> ap (Codec.listD Codec.stringD)
        |> ap (Codec.listD Codec.rowDecoder)
        |> ap (Codec.listD nameD)
        |> ap (Codec.listD specRowsD)
        |> ap (Codec.listD (BD.map3 Ask Codec.stringD numbersD nameD))
        |> ap numbersD
        |> ap numbersD
        |> ap nameD
        |> ap numbersD
        |> ap numbersD
        |> ap (Codec.listD (BD.map2 Tuple.pair Codec.tok Codec.tok))


askE : Ask -> BE.Encoder
askE ask =
    BE.sequence [ Codec.stringE ask.part, numbersE ask.names, nameE ask.values ]


specRowsE : SpecRows -> BE.Encoder
specRowsE spec =
    BE.sequence
        [ Codec.stringE spec.symbol
        , maybeE storedE spec.source
        , maybeE storedE spec.inline
        , maybeE storedE spec.optimize
        , maybeE storedE spec.closures
        , maybeE storedE spec.emit
        , nameE spec.offers.source
        , nameE spec.offers.inline
        , nameE spec.offers.optimize
        , nameE spec.offers.emit
        , hashE spec.slice
        , numbersE spec.before
        , numbersE spec.inlined
        , numbersE spec.final
        , numbersE spec.stamped
        , numbersE spec.copies
        , numbersE spec.called
        ]


specRowsD : BD.Decoder SpecRows
specRowsD =
    BD.succeed SpecRows
        |> ap Codec.stringD
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (BD.map4 Offers nameD nameD nameD nameD)
        |> ap hashD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD



-- ====== THE INDEX ======


{-| What every build reads of the facts.

  - `state` and `definitions` are the hashes of the state file and of the definitions file that the build wrote.
  - `buckets` has the number of output units of each module.
  - `strings`, `rows` and `names` are the tables, and `names` has first the specializations of the program, in the order
    of `specs`.
  - `blocked` has the hashes of the members of lambda sets that no call may be stamped with.
  - `homeTypes` has for each part, by its label, a hash of what the declared types of its functions leave open (`Compiler.IR.Mono.HomeType`).
  - `roots` are the specializations that the program starts from, as positions in `names`. What is reached from these is in the program.
  - `readers` is the hash that names the file with the readers of names, types and members (`Compiler.Facts.Readers`).
  - `erased`, `nullable` and `tagged` are the types that did not get the ordinary representation, and what they got.

-}
type alias Index =
    { state : String
    , definitions : String
    , strings : List String
    , rows : List Codec.Row
    , names : List Name
    , parts : List PartRow
    , buckets : List ( String, Int )
    , specs : List SpecRow
    , blocked : List Int
    , homeTypes : List ( String, Name )
    , roots : List Int
    , readers : String
    , erased : List Int
    , nullable : List ( Int, String )
    , tagged : List ( Int, String )
    }


{-| A part in the index: its label, the hash that names its file, the key of its unit as the file has it (or an empty string for a part without a unit), the
sections of the state file that its specializations are in, with a hash of the records of each, how many of the `specs` it
has, which follow those of the part before, and the labels of the parts that it reads.

The key of the unit is here so that a build which does not make the part again can take the unit from the fragment cache without reading the file of the
part.

-}
type alias PartRow =
    { label : String
    , file : String
    , unit : String
    , sections : List ( String, String )
    , specs : Int
    , asks : List Int
    }


{-| A specialization in the index: its global as positions in `strings` (the home, as a unit names it, and the name), whether the final
program has it, the rows that each build needs of the whole program, and the specializations that it refers to in the
final program, as positions in `names`. From these come the users of each specialization.

  - `made` says that a step after the monomorphizer made it, `loops` that it is in a cycle of calls when the inliner runs. `madeAs` is then
    what the registry says of it (`Compiler.Facts.Rows.MadeRow`).
  - `counts` says that the number of units of its module is made from it, among others.
  - `arity` is one more than the number of its parameters in the final program, or 0 when that does not have it.
  - `shows` is what global optimization sees of its arity (`Compiler.MonoOpt.MemberArity.Facts`): 0 when it did not look at it, 1 or 2 when it shows none, and
    otherwise three more than the number of its parameters.
  - `decided` is a hash of what code generation decided for it with the help of others (`Compiler.Facts.Rows.Decided`), if that is anything.
  - `needs` are the specializations that it kept in the program although its final code does not refer to them.
  - `edges` are the specializations that its node refers to once inlining is done, with those that it keeps in the program then through the lambdas it
    calls, each once and in the order of their positions. A function in a cycle of these is not copied by code generation
    (`Compiler.MonoOpt.InlineRun.copyableBodies`). One that the final program does not have has none.
  - `holds` are the hashes of the members of lambda sets that its row of closures says something of (`Compiler.Facts.Rows.ClosuresRow`), in order. What
    the whole program says of such a member is made from the rows of all that hold it.

-}
type alias SpecRow =
    { home : Int
    , name : Int
    , live : Bool
    , made : Bool
    , loops : Bool
    , counts : Bool
    , arity : Int
    , shows : Int
    , decided : Maybe Name
    , adds : Maybe Stored
    , graph : Maybe Stored
    , chain : Maybe Stored
    , madeAs : Maybe Stored
    , refs : List Int
    , needs : List Int
    , edges : List Int
    , holds : List Int
    }


{-| Writes the index.
-}
encodeIndex : Index -> Bytes
encodeIndex index =
    BE.encode
        (BE.sequence
            [ Codec.u formatVersion
            , hashE index.state
            , hashE index.definitions
            , Codec.listE Codec.stringE index.strings
            , Codec.listE Codec.rowEncoder index.rows
            , Codec.listE nameE index.names
            , Codec.listE
                (\part -> BE.sequence [ Codec.stringE part.label, hashE part.file, hashE part.unit, Codec.listE pairE part.sections, Codec.u part.specs, numbersE part.asks ])
                index.parts
            , Codec.listE (\( home, n ) -> BE.sequence [ Codec.stringE home, Codec.u n ]) index.buckets
            , Codec.listE
                (\spec ->
                    BE.sequence
                        [ Codec.u spec.home
                        , Codec.u spec.name
                        , BE.unsignedInt8 (flag 1 spec.live + flag 2 spec.made + flag 4 spec.loops + flag 8 (spec.decided /= Nothing) + flag 16 (not (List.isEmpty spec.needs)) + flag 32 spec.counts + flag 64 (spec.madeAs /= Nothing))
                        , Codec.u spec.arity
                        , Codec.u spec.shows
                        , Maybe.withDefault nothingE (Maybe.map nameE spec.decided)
                        , maybeE storedE spec.adds
                        , maybeE storedE spec.graph
                        , maybeE storedE spec.chain
                        , Maybe.withDefault nothingE (Maybe.map storedE spec.madeAs)
                        , numbersE spec.refs
                        , if List.isEmpty spec.needs then
                            nothingE

                          else
                            numbersE spec.needs

                        -- The edges are most often the references and the needs together, so a byte says whether they are written.
                        , BE.unsignedInt8 (flag 1 (edgesDiffer spec) + flag 2 (not (List.isEmpty spec.holds)))
                        , if edgesDiffer spec then
                            numbersE spec.edges

                          else
                            nothingE
                        , if List.isEmpty spec.holds then
                            nothingE

                          else
                            Codec.listE memberHashE spec.holds
                        ]
                )
                index.specs
            , Codec.listE memberHashE index.blocked
            , Codec.listE (\( home, hash ) -> BE.sequence [ Codec.stringE home, nameE hash ]) index.homeTypes
            , numbersE index.roots
            , hashE index.readers
            , numbersE index.erased
            , Codec.listE formE index.nullable
            , Codec.listE formE index.tagged
            ]
        )


{-| The hashes of the state file and of the definitions file.
-}
type alias FileHashes =
    { state : String
    , definitions : String
    }


{-| Returns the bytes of an index with the hashes `to` of the state file and the definitions file. It is `Nothing` for bytes that are no
index of this format, and for an index that has other hashes than `from`. The rest is copied without a look at it.
-}
withFiles : { from : FileHashes, to : FileHashes } -> Bytes -> Maybe Bytes
withFiles { from, to } bytes =
    let
        rest : Int -> Int -> BD.Decoder Bytes
        rest state definitions =
            let
                head : Int
                head =
                    Bytes.width (BE.encode (BE.sequence [ Codec.u formatVersion, hashE (String.repeat state "0"), hashE (String.repeat definitions "0") ]))
            in
            BD.bytes (Bytes.width bytes - head)
    in
    BD.decode
        (versioned
            (BD.map2
                (\state definitions ->
                    if { state = state, definitions = definitions } == from then
                        rest (String.length state) (String.length definitions)

                    else
                        BD.fail
                )
                hashD
                hashD
                |> BD.andThen identity
            )
        )
        bytes
        |> Maybe.map (\body -> BE.encode (BE.sequence [ Codec.u formatVersion, hashE to.state, hashE to.definitions, BE.bytes body ]))


{-| Reads an index, or gives `Nothing` for bytes that are not one of this format.
-}
decodeIndex : Bytes -> Maybe Index
decodeIndex bytes =
    BD.decode (versioned indexD) bytes


indexD : BD.Decoder Index
indexD =
    BD.succeed Index
        |> ap hashD
        |> ap hashD
        |> ap (Codec.listD Codec.stringD)
        |> ap (Codec.listD Codec.rowDecoder)
        |> ap (Codec.listD nameD)
        |> ap (Codec.listD (BD.succeed PartRow |> ap Codec.stringD |> ap hashD |> ap hashD |> ap (Codec.listD pairD) |> ap Codec.tok |> ap numbersD))
        |> ap (Codec.listD (BD.map2 Tuple.pair Codec.stringD Codec.tok))
        |> ap (Codec.listD specRowD)
        |> ap (Codec.listD memberHashD)
        |> ap (Codec.listD (BD.map2 Tuple.pair Codec.stringD nameD))
        |> ap numbersD
        |> ap hashD
        |> ap numbersD
        |> ap (Codec.listD formD)
        |> ap (Codec.listD formD)


specRowD : BD.Decoder SpecRow
specRowD =
    BD.map3 (\home name flags -> ( home, name, flags )) Codec.tok Codec.tok BD.unsignedInt8
        |> BD.andThen
            (\( home, name, flags ) ->
                let
                    has : Int -> Bool
                    has bit =
                        modBy 2 (flags // bit) == 1
                in
                if flags > 127 then
                    BD.fail

                else
                    BD.succeed (SpecRow home name (has 1) (has 2) (has 4) (has 32))
                        |> ap Codec.tok
                        |> ap Codec.tok
                        |> ap
                            (if has 8 then
                                BD.map Just nameD

                             else
                                BD.succeed Nothing
                            )
                        |> ap (Codec.mayD storedD)
                        |> ap (Codec.mayD storedD)
                        |> ap (Codec.mayD storedD)
                        |> ap
                            (if has 64 then
                                BD.map Just storedD

                             else
                                BD.succeed Nothing
                            )
                        |> ap numbersD
                        |> ap
                            (if has 16 then
                                numbersD

                             else
                                BD.succeed []
                            )
                        |> BD.andThen
                            (\row ->
                                BD.unsignedInt8
                                    |> BD.andThen
                                        (\more ->
                                            if more > 3 then
                                                BD.fail

                                            else
                                                BD.map2 (\edges holds -> row (Maybe.withDefault (bothOf (row [] [])) edges) holds)
                                                    (if modBy 2 more == 1 then
                                                        BD.map Just numbersD

                                                     else
                                                        BD.succeed Nothing
                                                    )
                                                    (if more >= 2 then
                                                        Codec.listD memberHashD

                                                     else
                                                        BD.succeed []
                                                    )
                                        )
                            )
            )


{-| The references and the needs of a row together, each once, in the order of their positions.
-}
bothOf : { a | refs : List Int, needs : List Int } -> List Int
bothOf spec =
    Set.toList (Set.fromList (spec.refs ++ spec.needs))


edgesDiffer : SpecRow -> Bool
edgesDiffer spec =
    spec.edges /= bothOf spec


flag : Int -> Bool -> Int
flag bit there =
    if there then
        bit

    else
        0


nothingE : BE.Encoder
nothingE =
    BE.sequence []


{-| Writes the hash of a member, which has 52 bits, as two numbers. `Codec.tok` reads none of more than 35 bits.
-}
memberHashE : Int -> BE.Encoder
memberHashE hash =
    BE.sequence [ Codec.u (hash // 67108864), Codec.u (modBy 67108864 hash) ]


{-| Reads the hash of a member.
-}
memberHashD : BD.Decoder Int
memberHashD =
    BD.map2 (\high low -> high * 67108864 + low) Codec.tok Codec.tok


formE : ( Int, String ) -> BE.Encoder
formE ( row, form ) =
    BE.sequence [ Codec.u row, Codec.stringE form ]


formD : BD.Decoder ( Int, String )
formD =
    BD.map2 Tuple.pair Codec.tok Codec.stringD



-- ====== PIECES ======


{-| Reads the version of the format and then the rest, or fails for another version.
-}
versioned : BD.Decoder a -> BD.Decoder a
versioned decoder =
    Codec.tok
        |> BD.andThen
            (\version ->
                if version == formatVersion then
                    decoder

                else
                    BD.fail
            )


{-| Most items have no strings, closures or type variables. So a first byte says which of the three there are.
-}
storedE : Stored -> BE.Encoder
storedE item =
    let
        strings : Bool
        strings =
            not (List.isEmpty item.strings)

        lambdas : Bool
        lambdas =
            not (List.isEmpty item.lambdas)

        vars : Bool
        vars =
            item.vars /= 0

        optional : Bool -> BE.Encoder -> List BE.Encoder -> List BE.Encoder
        optional there encoder rest =
            if there then
                encoder :: rest

            else
                rest
    in
    BE.sequence
        (BE.unsignedInt8 (flag 1 strings + flag 2 lambdas + flag 4 vars)
            :: numbersE item.rows
            :: numbersE item.specs
            :: optional strings
                (numbersE item.strings)
                (optional lambdas
                    (numbersE item.lambdas)
                    (optional vars
                        (Codec.u item.vars)
                        [ Codec.u (Bytes.width item.blob), BE.bytes item.blob ]
                    )
                )
        )


storedD : BD.Decoder Stored
storedD =
    let
        optional : Bool -> a -> BD.Decoder a -> BD.Decoder a
        optional there none decoder =
            if there then
                decoder

            else
                BD.succeed none
    in
    BD.unsignedInt8
        |> BD.andThen
            (\has ->
                if has > 7 then
                    BD.fail

                else
                    BD.succeed (\rows specs strings lambdas vars blob -> { rows = rows, strings = strings, specs = specs, lambdas = lambdas, vars = vars, blob = blob })
                        |> ap numbersD
                        |> ap numbersD
                        |> ap (optional (modBy 2 has == 1) [] numbersD)
                        |> ap (optional (modBy 2 (has // 2) == 1) [] numbersD)
                        |> ap (optional (has >= 4) 0 Codec.tok)
                        |> ap (Codec.tok |> BD.andThen BD.bytes)
            )


{-| Writes a name in 13 bytes: the low 32 bits of each lane, then the high 20 bits of both.
-}
nameE : Name -> BE.Encoder
nameE ( a, b ) =
    let
        high : Int
        high =
            (a // 4294967296) * 1048576 + b // 4294967296
    in
    BE.sequence
        [ BE.unsignedInt32 Bytes.LE (modBy 4294967296 a)
        , BE.unsignedInt32 Bytes.LE (modBy 4294967296 b)
        , BE.unsignedInt32 Bytes.LE (modBy 4294967296 high)
        , BE.unsignedInt8 (high // 4294967296)
        ]


{-| Reads a name.
-}
nameD : BD.Decoder Name
nameD =
    BD.map4
        (\a b low top ->
            let
                high : Int
                high =
                    top * 4294967296 + low
            in
            ( (high // 1048576) * 4294967296 + a, modBy 1048576 high * 4294967296 + b )
        )
        (BD.unsignedInt32 Bytes.LE)
        (BD.unsignedInt32 Bytes.LE)
        (BD.unsignedInt32 Bytes.LE)
        BD.unsignedInt8


{-| Writes a hash of 32 hex digits in 16 bytes, after a byte that says that there is one. The empty text stands for none.
-}
hashE : String -> BE.Encoder
hashE hash =
    if hash == "" then
        BE.unsignedInt8 0

    else
        BE.sequence (BE.unsignedInt8 1 :: List.map (\at -> BE.unsignedInt32 Bytes.BE (hexToInt (String.slice at (at + 8) hash))) [ 0, 8, 16, 24 ])


hashD : BD.Decoder String
hashD =
    Codec.boolD
        |> BD.andThen
            (\there ->
                if there then
                    BD.map4 (\a b c d -> String.concat [ intToHex a, intToHex b, intToHex c, intToHex d ])
                        (BD.unsignedInt32 Bytes.BE)
                        (BD.unsignedInt32 Bytes.BE)
                        (BD.unsignedInt32 Bytes.BE)
                        (BD.unsignedInt32 Bytes.BE)

                else
                    BD.succeed ""
            )


hexToInt : String -> Int
hexToInt =
    String.foldl
        (\c n ->
            let
                code : Int
                code =
                    Char.toCode c
            in
            16
                * n
                + (if code >= 97 then
                    code - 87

                   else
                    code - 48
                  )
        )
        0


{-| Writes a number below 2^32 with eight hex digits.
-}
intToHex : Int -> String
intToHex n0 =
    let
        go : Int -> Int -> String -> String
        go left n acc =
            if left == 0 then
                acc

            else
                go (left - 1) (n // 16) (String.cons (digit (modBy 16 n)) acc)

        digit : Int -> Char
        digit d =
            if d < 10 then
                Char.fromCode (48 + d)

            else
                Char.fromCode (87 + d)
    in
    go 8 n0 ""


numbersE : List Int -> BE.Encoder
numbersE =
    Codec.listE Codec.u


numbersD : BD.Decoder (List Int)
numbersD =
    Codec.listD Codec.tok


pairE : ( String, String ) -> BE.Encoder
pairE ( a, b ) =
    BE.sequence [ Codec.stringE a, hashE b ]


pairD : BD.Decoder ( String, String )
pairD =
    BD.map2 Tuple.pair Codec.stringD hashD


boolE : Bool -> BE.Encoder
boolE b =
    BE.unsignedInt8
        (if b then
            1

         else
            0
        )


maybeE : (a -> BE.Encoder) -> Maybe a -> BE.Encoder
maybeE encoder maybe =
    case maybe of
        Just a ->
            BE.sequence [ boolE True, encoder a ]

        Nothing ->
            boolE False


ap : BD.Decoder a -> BD.Decoder (a -> b) -> BD.Decoder b
ap argument function =
    BD.map2 (<|) function argument
