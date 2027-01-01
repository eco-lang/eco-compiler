module Compiler.IR.Typed.ModuleFile exposing
    ( encode
    , Opened, Mode, named, shared, open, decoder, stub, node, artifact
    , formatVersion
    )

{-| The bytes of a module's `.ecot` file, of which a build can read the front alone: the module's stub (`Compiler.IR.Typed.Stub`), and behind it
the bodies of its definitions, each of which can be read by itself.

All parts are in one file, so one hash covers them, and a stub is never read with the bodies of another version of the module. A reader that keeps the bytes
that the stub came from (`Opened`) needs no check when it reads a body later.

The parts, in this order. Numbers are big-endian. An end counts from the first byte after the head.

  - The head: the format version, one byte; the end of the stub, that of the directory, and that of the bodies, four bytes each.
  - The stub: its own string table; the first part of the type table, with the types that the stub names; the globals; whether the bodies use `Debug`; the
    globals and the kernel functions that they name; the type environment.
  - The strings of the bodies, the types that only bodies name, and the directory: for each node with a body, in the order of the names, the name and the
    end of its body, counted from the end of the directory.
  - The bodies, as `Compiler.IR.Typed.Optimized.nodeEncoderD` writes a node. They refer to the types of both parts of the table by one row of numbers.

What a file does not have is what the encoding of a typed graph never had: `main`, the field counts, the dependencies of a definition and the type aliases.
It also leaves out the classes of the type variables of definitions inside others, since only those of the module's own globals are read.


# Writing

@docs encode


# Reading

@docs Opened, Mode, named, shared, open, decoder, stub, node, artifact


# Format

@docs formatVersion

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StringTable as StringTable exposing (StringTable)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.Stub as Stub exposing (Stub)
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeTable as TypeTable exposing (TypeTable)
import Compiler.IR.Typed.TypeVars as Vars
import Data.Map
import Data.Set
import Dict exposing (Dict)
import Fast
import System.Crash exposing (crash)
import Utils.Bytes.Direct as Direct
import Utils.Bytes.Encode as UBE


{-| The first byte of a file. It is the version of all encodings of typed graphs, since a build throws away the caches of a build with another one.
-}
formatVersion : Int
formatVersion =
    TOpt.typedGraphFormatVersion


-- ====== WRITING ======


{-| Makes the file of a module. The same artifact gives the same bytes.
-}
encode : { a | typedGraph : TOpt.LocalGraph Name, typeEnv : TypeEnv.ModuleTypeEnv } -> Bytes
encode made =
    let
        (TOpt.LocalGraph data) =
            made.typedGraph

        facts : Stub Name
        facts =
            Stub.of_ made

        entries : List ( Name, Stub.Entry Name )
        entries =
            Dict.toList facts.globals

        -- The nodes whose bodies the stub does not have, by name.
        bodies : List ( Name, TOpt.Node Name )
        bodies =
            Data.Map.foldl
                (\(TOpt.Global home name) body acc ->
                    if home /= made.typeEnv.home then
                        crash ("Compiler.IR.Typed.ModuleFile: a node of another module: " ++ name)

                    else
                        case Maybe.andThen Stub.nodeWithoutBody (Stub.entryOf name facts) of
                            Just _ ->
                                acc

                            Nothing ->
                                Dict.insert name body acc
                )
                Dict.empty
                data.nodes
                |> Dict.toList

        ( frontRecords, builder1 ) =
            TOpt.deferList entryE entries (TypeTable.fromIds data.typeIds)

        ( bodyRecords, builder2 ) =
            TOpt.deferList TOpt.nodeEncoderD (List.map Tuple.second bodies) builder1

        whole : TypeTable
        whole =
            TypeTable.freeze builder2

        ( frontTypes, bodyTypes ) =
            TypeTable.splitAt (TypeTable.size builder1) whole

        frontStrings : StringTable
        frontStrings =
            StringTable.collectAll
                |> TypeEnv.collectStringsFromModuleTypeEnv facts.env
                |> (\acc -> List.foldl TOpt.collectStringsFromGlobal acc facts.uses)
                |> (\acc -> List.foldl (\( prefix, home, name ) -> StringTable.add prefix >> StringTable.add home >> StringTable.add name) acc facts.kernels)
                |> (\acc -> List.foldl entryStrings acc entries)
                |> TypeTable.collectRowStrings frontTypes
                |> StringTable.collected
                |> StringTable.build

        bodyStrings : StringTable
        bodyStrings =
            StringTable.collectAll
                |> (\acc -> List.foldl (\( name, body ) -> StringTable.add name >> TOpt.collectStringsFromNode body) acc bodies)
                |> TypeTable.collectRowStrings bodyTypes
                |> StringTable.collected
                |> StringTable.build

        front : Bytes
        front =
            [ StringTable.tableEncoder frontStrings
            , TypeTable.encoder frontStrings frontTypes
            , list (\record -> record frontStrings frontTypes) frontRecords
            , flag facts.usesDebug
            , list (TOpt.globalEncoderS frontStrings) facts.uses
            , list (\( prefix, home, name ) -> BE.sequence (List.map (StringTable.string frontStrings) [ prefix, home, name ])) facts.kernels
            , TypeEnv.moduleTypeEnvBodyEncoderS frontStrings facts.env
            ]
                |> BE.sequence
                |> BE.encode

        written : List Bytes
        written =
            List.map (\record -> BE.encode (record bodyStrings whole)) bodyRecords

        ends : List Int
        ends =
            List.foldl (\body ( at, acc ) -> ( at + Bytes.width body, at + Bytes.width body :: acc )) ( 0, [] ) written
                |> Tuple.second
                |> List.reverse

        directory : Bytes
        directory =
            [ StringTable.tableEncoder bodyStrings
            , TypeTable.encoder bodyStrings bodyTypes
            , list identity (List.map2 (\( name, _ ) end -> BE.sequence [ StringTable.string bodyStrings name, u32 end ]) bodies ends)
            ]
                |> BE.sequence
                |> BE.encode

        endOfFront : Int
        endOfFront =
            Bytes.width front

        endOfDirectory : Int
        endOfDirectory =
            endOfFront + Bytes.width directory
    in
    [ BE.unsignedInt8 formatVersion
    , u32 endOfFront
    , u32 endOfDirectory
    , u32 (endOfDirectory + List.sum (List.map Bytes.width written))
    , BE.bytes front
    , BE.bytes directory
    , BE.sequence (List.map BE.bytes written)
    ]
        |> BE.sequence
        |> BE.encode


u32 : Int -> BE.Encoder
u32 =
    BE.unsignedInt32 Bytes.BE


flag : Bool -> BE.Encoder
flag on =
    BE.unsignedInt8
        (if on then
            1

         else
            0
        )


list : (a -> BE.Encoder) -> List a -> BE.Encoder
list item items =
    BE.sequence (u32 (List.length items) :: List.map item items)


entryStrings : ( Name, Stub.Entry Name ) -> StringTable.Collector -> StringTable.Collector
entryStrings ( name, entry ) acc0 =
    let
        add : List Name -> StringTable.Collector -> StringTable.Collector
        add names acc =
            List.foldl StringTable.add acc names

        ofShape : StringTable.Collector -> StringTable.Collector
        ofShape =
            case entry.shape of
                Stub.Whole it ->
                    TOpt.collectStringsFromNode it

                Stub.Body it ->
                    add it.names

                Stub.Group it ->
                    add it.members >> add (List.map .name it.values) >> add (List.map .name it.functions) >> add it.names
    in
    acc0
        |> StringTable.add name
        |> ofShape
        |> (case entry.annotation of
                Just (Can.Forall freeVars _) ->
                    TOpt.collectStringsFromFreeVars freeVars

                Nothing ->
                    identity
           )
        |> add (Maybe.withDefault [] (Maybe.map Dict.keys entry.roots))


{-| A type of a record as a reference, written once the table is ready.
-}
typeE : Can.Type Name -> TypeTable.Builder -> ( TOpt.Deferred, TypeTable.Builder )
typeE tipe builder =
    TypeTable.intern tipe builder
        |> Tuple.mapFirst (\id _ types -> TypeTable.reference types id)


{-| Puts parts of a record one after the other.
-}
inOrder : List TOpt.Deferred -> TOpt.Deferred
inOrder parts strings types =
    BE.sequence (List.map (\part -> part strings types) parts)


plain : BE.Encoder -> TOpt.Deferred
plain bytes _ _ =
    bytes


nameE : Name -> TOpt.Deferred
nameE name strings _ =
    StringTable.string strings name


namesE : List Name -> TOpt.Deferred
namesE names strings _ =
    list (StringTable.string strings) names


globalE : TOpt.Global -> TOpt.Deferred
globalE global strings _ =
    TOpt.globalEncoderS strings global


entryE : ( Name, Stub.Entry Name ) -> TypeTable.Builder -> ( TOpt.Deferred, TypeTable.Builder )
entryE ( name, entry ) builder =
    let
        ( annotation, builder1 ) =
            case entry.annotation of
                Just (Can.Forall freeVars tipe) ->
                    typeE tipe builder |> Tuple.mapFirst (\it -> inOrder [ plain (flag True), namesE (Dict.keys freeVars), it ])

                Nothing ->
                    ( plain (flag False), builder )

        roots : TOpt.Deferred
        roots =
            case entry.roots of
                Just known ->
                    \strings _ ->
                        BE.sequence
                            [ flag True
                            , list
                                (\( var, root ) ->
                                    BE.sequence
                                        [ StringTable.string strings var
                                        , BE.signedInt32 Bytes.BE ((\(Vars.Pt it) -> it) root.var)
                                        , BE.unsignedInt8 (classByte root.super)
                                        ]
                                )
                                (Dict.toList known)
                            ]

                Nothing ->
                    plain (flag False)

        ( shape, builder2 ) =
            shapeE name entry.shape builder1
    in
    ( inOrder [ nameE name, annotation, roots, shape ], builder2 )


classByte : Maybe Vars.SuperType -> Int
classByte class =
    case class of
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


calleeE : Stub.Callee -> TOpt.Deferred
calleeE callee =
    plain (BE.sequence [ UBE.uintV callee.arity, u32 callee.cost ])


{-| Writes a shape: a byte that says which it is, and what it has.
-}
shapeE : Name -> Stub.Shape Name -> TypeTable.Builder -> ( TOpt.Deferred, TypeTable.Builder )
shapeE name shape builder =
    let
        tagged : Int -> List TOpt.Deferred -> TOpt.Deferred
        tagged tag parts =
            inOrder (plain (BE.unsignedInt8 tag) :: parts)

        withType : Int -> List TOpt.Deferred -> Can.Type Name -> ( TOpt.Deferred, TypeTable.Builder )
        withType tag before tipe =
            typeE tipe builder |> Tuple.mapFirst (\it -> tagged tag (before ++ [ it ]))

        machine : Index.ZeroBased -> TOpt.Deferred
        machine index =
            plain (Index.zeroBasedEncoderV index)
    in
    case shape of
        Stub.Body it ->
            withType
                (if it.tracked then
                    1

                 else
                    0
                )
                [ calleeE it.callee, namesE it.names ]
                it.tipe

        Stub.Group it ->
            let
                memberE : Stub.Member Name -> TypeTable.Builder -> ( TOpt.Deferred, TypeTable.Builder )
                memberE member b =
                    typeE member.tipe b |> Tuple.mapFirst (\tipe -> inOrder [ nameE member.name, calleeE member.callee, tipe ])

                ( values, builder1 ) =
                    TOpt.deferList memberE it.values builder

                ( functions, builder2 ) =
                    TOpt.deferList memberE it.functions builder1

                count : List a -> TOpt.Deferred
                count items =
                    plain (u32 (List.length items))
            in
            ( tagged 2 (namesE it.members :: count values :: values ++ count functions :: functions ++ [ namesE it.names ]), builder2 )

        Stub.Whole whole ->
            case whole of
                TOpt.Ctor index arity tipe ->
                    withType 3 [ machine index, plain (UBE.uintV arity) ] tipe

                TOpt.Enum index tipe ->
                    withType 4 [ machine index ] tipe

                TOpt.Box tipe ->
                    withType 5 [] tipe

                TOpt.Link target ->
                    ( tagged 6 [ globalE target ], builder )

                TOpt.Manager ->
                    ( tagged 7 [], builder )

                TOpt.PortIncoming meta ->
                    withType 8 [] meta.tipe

                TOpt.PortOutgoing meta ->
                    withType 9 [] meta.tipe

                TOpt.Define body _ meta ->
                    leafE name 10 [] body meta builder

                TOpt.TrackedDefine region body _ meta ->
                    leafE name 11 [ plain (regionE region) ] body meta builder

                TOpt.Cycle _ _ _ _ ->
                    crash ("Compiler.IR.Typed.ModuleFile: a cycle without its bodies: " ++ name)


regionE : A.Region -> BE.Encoder
regionE (A.Region (A.Position startRow startColumn) (A.Position endRow endColumn)) =
    BE.sequence (List.map UBE.uintV [ startRow, startColumn, endRow, endColumn ])


leafE : Name -> Int -> List TOpt.Deferred -> TOpt.Expr Name -> TOpt.Meta Name -> TypeTable.Builder -> ( TOpt.Deferred, TypeTable.Builder )
leafE name tag before body meta builder =
    let
        ( kind, region, parts ) =
            case body of
                TOpt.VarGlobal at target _ ->
                    ( 0, at, [ globalE target ] )

                TOpt.VarEnum at target index _ ->
                    ( 1, at, [ globalE target, plain (Index.zeroBasedEncoderV index) ] )

                TOpt.VarBox at target _ ->
                    ( 2, at, [ globalE target ] )

                TOpt.VarKernel at prefix home kernel _ ->
                    ( 3, at, [ nameE prefix, nameE home, nameE kernel ] )

                _ ->
                    crash ("Compiler.IR.Typed.ModuleFile: a body that is more than one reference: " ++ name)

        ( leafType, builder1 ) =
            typeE (TOpt.typeOf body) builder

        ( tipe, builder2 ) =
            typeE meta.tipe builder1
    in
    ( inOrder (plain (BE.unsignedInt8 tag) :: before ++ [ plain (BE.unsignedInt8 kind), plain (regionE region) ] ++ parts ++ [ leafType, tipe ])
    , builder2
    )



-- ====== READING ======


{-| The bytes of a file after its head, with the ends of its parts.
-}
type Opened
    = Opened { bytes : Bytes, endOfFront : Int, endOfDirectory : Int }


{-| What the type variables of the types that are read are, and what is done with each type, given its row in the file's type table.
-}
type alias Mode id =
    { toVar : Name -> id
    , onRow : Int -> Can.Type id -> Can.Type id
    }


{-| Reads the types as they were written.
-}
named : Mode Name
named =
    { toVar = identity, onRow = \_ tipe -> tipe }


{-| Reads the types as id assignment takes them, with those marked that it has to rewrite only once (`Compiler.IR.Typed.SharedType`).
-}
shared : Mode SharedType.Var
shared =
    { toVar = SharedType.Named, onRow = SharedType.share }


{-| Opens a file. `Nothing` is for bytes that are not a whole file of this format, those with more after the file among them.
-}
open : Bytes -> Maybe Opened
open bytes =
    BD.decode decoder bytes
        |> Maybe.andThen
            (\((Opened file) as opened) ->
                if Bytes.width bytes == 13 + Bytes.width file.bytes then
                    Just opened

                else
                    Nothing
            )


{-| A decoder for a file that is a part of other bytes.
-}
decoder : BD.Decoder Opened
decoder =
    BD.map4 (\version endOfFront endOfDirectory end -> ( version == formatVersion && endOfFront <= endOfDirectory && endOfDirectory <= end, ( endOfFront, endOfDirectory, end ) ))
        BD.unsignedInt8
        (BD.unsignedInt32 Bytes.BE)
        (BD.unsignedInt32 Bytes.BE)
        (BD.unsignedInt32 Bytes.BE)
        |> BD.andThen
            (\( right, ( endOfFront, endOfDirectory, end ) ) ->
                if right then
                    BD.map (\parts -> Opened { bytes = parts, endOfFront = endOfFront, endOfDirectory = endOfDirectory }) (BD.bytes end)

                else
                    BD.fail
            )


{-| Reads the stub, and nothing of the bodies.
-}
stub : Mode id -> Opened -> Maybe (Stub id)
stub mode opened =
    Maybe.map Tuple.first (stubAndTypes mode opened)


stubAndTypes : Mode id -> Opened -> Maybe ( Stub id, TypeTable.Decoded id )
stubAndTypes mode (Opened file) =
    let
        bytes : Bytes
        bytes =
            file.bytes

        ( o1, strings ) =
            stringsD bytes 0

        ( o2, types ) =
            TypeTable.rowsAfter mode.toVar mode.onRow strings TypeTable.noRows bytes o1

        r : Reader id
        r =
            { strings = strings, types = types, width = TypeTable.widthOf types }

        ( o3, entries ) =
            listD (entryD r) bytes o2

        ( o4, usesDebug ) =
            Fast.unsignedInt8 bytes o3

        ( o5, uses ) =
            listD (globalD r) bytes o4

        ( o6, kernels ) =
            listD (Fast.map3 (\a b c -> ( a, b, c )) (nameD r) (nameD r) (nameD r)) bytes o5
    in
    if o6 >= Fast.bad then
        Nothing

    else
        BD.decode (BD.bytes o6 |> BD.andThen (\_ -> TypeEnv.moduleTypeEnvBodyDecoderS strings)) bytes
            |> Maybe.map
                (\env ->
                    ( { env = env, globals = Dict.fromList entries, usesDebug = usesDebug == 1, uses = uses, kernels = kernels }
                    , types
                    )
                )


{-| What the bodies are read with: their strings, the types of the whole file, and where each body starts.
-}
type alias Bodies id =
    { strings : StringTable
    , types : TypeTable.Decoded id
    , starts : Dict Name Int
    }


bodiesOf : Mode id -> TypeTable.Decoded id -> Opened -> Maybe (Bodies id)
bodiesOf mode before (Opened file) =
    let
        ( o1, strings ) =
            stringsD file.bytes file.endOfFront

        ( o2, types ) =
            TypeTable.rowsAfter mode.toVar mode.onRow strings before file.bytes o1

        r : Reader id
        r =
            { strings = strings, types = types, width = TypeTable.widthOf types }

        ( o3, directory ) =
            listD (Fast.map2 Tuple.pair (nameD r) (Fast.unsignedInt32 Bytes.BE)) file.bytes o2
    in
    if o3 /= file.endOfDirectory then
        Nothing

    else
        Just
            { strings = strings
            , types = types
            , starts =
                List.foldl (\( name, end ) ( start, acc ) -> ( file.endOfDirectory + end, Dict.insert name start acc )) ( file.endOfDirectory, Dict.empty ) directory
                    |> Tuple.second
            }


bodyOf : Bodies id -> Opened -> Name -> Maybe (TOpt.Node id)
bodyOf bodies (Opened file) name =
    Dict.get name bodies.starts
        |> Maybe.andThen (\start -> BD.decode (BD.bytes start |> BD.andThen (\_ -> TOpt.nodeDecoderS bodies.strings bodies.types)) file.bytes)


{-| Returns a function that reads one node of the file, with its body, by its name; it gives `Nothing` for a name without a node. The strings and the types
of the file are read once, when the function is made, and each call reads one body.
-}
node : Mode id -> Opened -> Maybe (Name -> Maybe (TOpt.Node id))
node mode opened =
    stubAndTypes mode opened
        |> Maybe.andThen
            (\( facts, types ) ->
                bodiesOf mode types opened
                    |> Maybe.map (\bodies name -> Stub.entryOf name facts |> Maybe.andThen (nodeWith bodies opened name))
            )


nodeWith : Bodies id -> Opened -> Name -> Stub.Entry id -> Maybe (TOpt.Node id)
nodeWith bodies opened name entry =
    case Stub.nodeWithoutBody entry of
        Just whole ->
            Just whole

        Nothing ->
            bodyOf bodies opened name


{-| Reads the whole file. `Nothing` is for a file with a part that cannot be read.
-}
artifact : Mode id -> Opened -> Maybe { typedGraph : TOpt.LocalGraph id, typeEnv : TypeEnv.ModuleTypeEnv, stub : Stub id }
artifact mode opened =
    stubAndTypes mode opened
        |> Maybe.andThen
            (\( facts, types ) ->
                bodiesOf mode types opened
                    |> Maybe.andThen
                        (\bodies ->
                            Dict.foldl
                                (\name entry acc -> Maybe.map2 (\it nodes -> ( TOpt.Global facts.env.home name, it ) :: nodes) (nodeWith bodies opened name entry) acc)
                                (Just [])
                                facts.globals
                        )
                    |> Maybe.map
                        (\nodes ->
                            { typedGraph =
                                TOpt.LocalGraph
                                    { main = Nothing
                                    , nodes = Data.Map.fromList TOpt.toComparableGlobal nodes
                                    , fields = Dict.empty
                                    , annotations = Dict.foldl (\name entry -> insertJust name entry.annotation) Dict.empty facts.globals
                                    , schemeRoots = Dict.foldl (\name entry -> insertJust name entry.roots) Dict.empty facts.globals
                                    , typeIds = TypeIntern.emptyIds
                                    }
                            , typeEnv = facts.env
                            , stub = facts
                            }
                        )
            )


insertJust : Name -> Maybe a -> Dict Name a -> Dict Name a
insertJust name value acc =
    case value of
        Just it ->
            Dict.insert name it acc

        Nothing ->
            acc


{-| What the parts of a record are read with. `width` is the number of bytes of a reference to a type.
-}
type alias Reader id =
    { strings : StringTable
    , types : TypeTable.Decoded id
    , width : Int
    }


listD : Fast.Decoder a -> Fast.Decoder (List a)
listD item bytes at =
    let
        ( o, count ) =
            Fast.unsignedInt32 Bytes.BE bytes at
    in
    Fast.list count item bytes o


{-| Reads a string table as `StringTable.tableEncoder` writes it.
-}
stringsD : Fast.Decoder StringTable
stringsD bytes at =
    let
        ( o1, width ) =
            Fast.unsignedInt8 bytes at

        ( o2, strings ) =
            listD textD bytes o1
    in
    ( o2, { strToIdx = Dict.empty, idxToStr = Array.fromList strings, width = width } )


textD : Fast.Decoder String
textD bytes at =
    let
        ( o, width ) =
            Fast.unsignedInt32 Bytes.BE bytes at
    in
    Fast.string width bytes o


numberD : Int -> Fast.Decoder Int
numberD width bytes at =
    if width == 1 then
        Fast.unsignedInt8 bytes at

    else if width == 2 then
        Fast.unsignedInt16 Bytes.BE bytes at

    else
        Fast.unsignedInt32 Bytes.BE bytes at


nameD : Reader id -> Fast.Decoder Name
nameD r bytes at =
    let
        ( o, i ) =
            numberD r.strings.width bytes at
    in
    case Array.get i r.strings.idxToStr of
        Just name ->
            ( o, name )

        Nothing ->
            ( Fast.bad, "" )


typeD : Reader id -> Fast.Decoder (Can.Type id)
typeD r bytes at =
    let
        ( o, i ) =
            numberD r.width bytes at
    in
    case TypeTable.typeOfRow r.types i of
        Just tipe ->
            ( o, tipe )

        Nothing ->
            ( Fast.bad, Can.TUnit )


metaD : Reader id -> Fast.Decoder (TOpt.Meta id)
metaD r =
    Fast.map (\tipe -> { tipe = tipe, tvar = Nothing }) (typeD r)


globalD : Reader id -> Fast.Decoder TOpt.Global
globalD r =
    Fast.map4 (\author project home name -> TOpt.Global (ModuleName.Canonical ( author, project ) home) name) (nameD r) (nameD r) (nameD r) (nameD r)


{-| Reads what `flag` says is there.
-}
maybeD : Fast.Decoder a -> Fast.Decoder (Maybe a)
maybeD item bytes at =
    let
        ( o, there ) =
            Fast.unsignedInt8 bytes at
    in
    if there == 1 then
        Fast.map Just item bytes o

    else
        ( o, Nothing )


entryD : Reader id -> Fast.Decoder ( Name, Stub.Entry id )
entryD r =
    Fast.map4 (\name annotation roots shape -> ( name, { shape = shape, annotation = annotation, roots = roots } ))
        (nameD r)
        (maybeD (Fast.map2 (\vars tipe -> Can.Forall (Dict.fromList (List.map (\var -> ( var, () )) vars)) tipe) (listD (nameD r)) (typeD r)))
        (maybeD
            (Fast.map Dict.fromList
                (listD
                    (Fast.map3 (\var root class -> ( var, { var = Vars.Pt root, super = classOf class } ))
                        (nameD r)
                        (Fast.signedInt32 Bytes.BE)
                        Fast.unsignedInt8
                    )
                )
            )
        )
        (shapeD r)


classOf : Int -> Maybe Vars.SuperType
classOf byte =
    case byte of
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


calleeD : Fast.Decoder Stub.Callee
calleeD =
    Fast.map2 Stub.Callee Direct.uintV (Fast.unsignedInt32 Bytes.BE)


regionD : Fast.Decoder A.Region
regionD =
    Fast.map4 (\a b c d -> A.Region (A.Position a b) (A.Position c d)) Direct.uintV Direct.uintV Direct.uintV Direct.uintV


memberD : Reader id -> Fast.Decoder (Stub.Member id)
memberD r =
    Fast.map3 (\name callee tipe -> { name = name, tipe = tipe, callee = callee }) (nameD r) calleeD (typeD r)


shapeD : Reader id -> Fast.Decoder (Stub.Shape id)
shapeD r bytes at =
    let
        ( o, tag ) =
            Fast.unsignedInt8 bytes at

        definition : Bool -> Fast.Decoder (Stub.Shape id)
        definition tracked =
            Fast.map3 (\callee names tipe -> Stub.Body { tipe = tipe, tracked = tracked, callee = callee, names = names }) calleeD (listD (nameD r)) (typeD r)

        whole : Fast.Decoder (TOpt.Node id) -> Fast.Decoder (Stub.Shape id)
        whole =
            Fast.map Stub.Whole
    in
    if o >= Fast.bad then
        ( Fast.bad, Stub.Whole TOpt.Manager )

    else
        case tag of
            0 ->
                definition False bytes o

            1 ->
                definition True bytes o

            2 ->
                Fast.map4 (\members values functions names -> Stub.Group { members = members, values = values, functions = functions, names = names })
                    (listD (nameD r))
                    (listD (memberD r))
                    (listD (memberD r))
                    (listD (nameD r))
                    bytes
                    o

            3 ->
                whole (Fast.map3 TOpt.Ctor Index.zeroBasedDirectV Direct.uintV (typeD r)) bytes o

            4 ->
                whole (Fast.map2 TOpt.Enum Index.zeroBasedDirectV (typeD r)) bytes o

            5 ->
                whole (Fast.map TOpt.Box (typeD r)) bytes o

            6 ->
                whole (Fast.map TOpt.Link (globalD r)) bytes o

            7 ->
                ( o, Stub.Whole TOpt.Manager )

            8 ->
                whole (Fast.map TOpt.PortIncoming (metaD r)) bytes o

            9 ->
                whole (Fast.map TOpt.PortOutgoing (metaD r)) bytes o

            10 ->
                whole (Fast.map2 (\body meta -> TOpt.Define body Data.Set.empty meta) (leafD r) (metaD r)) bytes o

            11 ->
                whole (Fast.map3 (\region body meta -> TOpt.TrackedDefine region body Data.Set.empty meta) regionD (leafD r) (metaD r)) bytes o

            _ ->
                ( Fast.bad, Stub.Whole TOpt.Manager )


leafD : Reader id -> Fast.Decoder (TOpt.Expr id)
leafD r bytes at =
    let
        ( o1, kind ) =
            Fast.unsignedInt8 bytes at

        ( o2, region ) =
            regionD bytes o1
    in
    case kind of
        0 ->
            Fast.map2 (TOpt.VarGlobal region) (globalD r) (metaD r) bytes o2

        1 ->
            Fast.map3 (TOpt.VarEnum region) (globalD r) Index.zeroBasedDirectV (metaD r) bytes o2

        2 ->
            Fast.map2 (TOpt.VarBox region) (globalD r) (metaD r) bytes o2

        _ ->
            Fast.map4 (TOpt.VarKernel region) (nameD r) (nameD r) (nameD r) (metaD r) bytes o2
