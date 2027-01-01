module Compiler.Facts.RowsTest exposing (suite)

{-| Tests of how the rows of the facts are written and read (`Compiler.Facts.Rows`).

A later build makes its decisions from these rows, so a field that is written wrong, or not at all, gives wrong code without an error.

What the tests establish, for each kind of row and with random rows:

  - "reads back": the row that is read is the row that was written. For the rows of closures it is the row but for the texts of
    a debugging aid, a function, which is not written. There, writing the row that was read gives the same bytes.
  - "types with variables": such a type is read with the same structure. A variable that stands for a number stays one variable, and every
    variable that stands for any value is read as the one variable that stands for them all, since which two of them are one variable depends
    on how the build came by its records.
  - "damaged": a row that lost its last byte is not read.
  - "a type that names a later one": a type is made of types before it in the table. An item with a type that names a later one, which names it
    back, is not read, and the read comes to an end.
  - "order": a list that is in the order of the build's numbers is written in another order, so that two builds with
    other numbers write the same.
  - "members by their hashes", "a row that names a member that is not filed": such a member (`Load.NotFiled`) is told from one that the program does not
    have, wherever a row names it: directly, inside another type, or beside others.
  - "what one entry makes redundant": of all pairs of what an entry says of a member (`Rows.Said`), an entry makes another redundant only in the
    three cases that the tables of the whole program allow: a closure with the same number of parameters, a closure of a member that is known to
    have no home, and a holder of a lambda that has no home because of the first, when the key of the member says all as often as before. An
    entry that the tables read whole is never redundant and makes none so.

That the rows hold all that the steps read is tested on whole programs, by `names.facts` with the value `verify`.

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.Load as Load
import Compiler.Facts.Rows as Rows
import Compiler.GenerateMlir.ConstThunks as ConstThunks
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecCodec as Codec
import Dict
import Expect exposing (Expectation)
import Fuzz exposing (Fuzzer)
import Kv
import Set
import Test exposing (Test, describe, fuzz, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Facts.Rows"
        [ fuzz sourceRow "source row reads back" (readsBack Rows.sourceE Rows.sourceD)
        , fuzz inlineRow "inliner row reads back" (readsBack Rows.inlineE Rows.inlineD)
        , fuzz graphRow "graph row reads back" (readsBack Rows.graphE Rows.graphD)
        , fuzz optimizeRow "optimizer row reads back" (readsBack Rows.optimizeE Rows.optimizeD)
        , fuzz emitRow "code row reads back" (readsBack Rows.emitE Rows.emitD)
        , fuzz chainRow "chain row reads back" (readsBack Rows.chainE Rows.chainD)
        , fuzz closuresRow "row of closures reads back" <|
            \row ->
                case written Rows.closuresE row of
                    ( item, tables ) ->
                        Load.readBuilt numbers tables Rows.closuresD item
                            |> Result.map (\again -> ( .blob (Tuple.first (written Rows.closuresE again)) |> bytesOf, List.length again.instances.homed ))
                            |> Expect.equal (Ok ( bytesOf item.blob, List.length row.instances.homed ))
        , test "types with variables" <|
            \_ ->
                let
                    boxed : Int -> Mono.MonoType
                    boxed n =
                        Mono.MVar (Id.fromComparable n) Mono.CEcoValue

                    numeric : Int -> Mono.MonoType
                    numeric n =
                        Mono.MVar (Id.fromComparable n) Mono.CNumber

                    any : Mono.MonoType
                    any =
                        Mono.MVar TypeIds.boxedMVarId Mono.CEcoValue

                    pair : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
                    pair a b =
                        Mono.mTuple (Mono.T2 a b)
                in
                case written Codec.typeE (pair (pair (boxed 70) (numeric 80)) (pair (Mono.mList (boxed 71)) (pair (numeric 80) (numeric 90)))) of
                    ( item, tables ) ->
                        Load.readBuilt numbers tables Codec.typeD item
                            |> Expect.equal (Ok (pair (pair any (numeric numbers.nextVar)) (pair (Mono.mList any) (pair (numeric numbers.nextVar) (numeric (numbers.nextVar + 1))))))
        , fuzz sourceRow "damaged" <|
            \row ->
                case written Rows.sourceE row of
                    ( item, tables ) ->
                        Load.readBuilt numbers tables Rows.sourceD { item | blob = shorter item.blob }
                            |> Expect.equal (Err "damaged row")
        , test "a type that names a later one" <|
            \_ ->
                let
                    -- Type 1 is a pair of a type variable and type 2, and type 2 is a list of type 1.
                    rows : Array.Array Codec.Row
                    rows =
                        Array.fromList [ Codec.Row 6 [ 0, 0, 0 ] [] [], Codec.Row 8 [] [] [ 0, 2 ], Codec.Row 7 [] [] [ 1 ] ]
                in
                Load.readSome numbers
                    { rowAt = \i -> Array.get i rows, stringAt = \_ -> Nothing, specAt = \_ -> Nothing }
                    [ 0, 1, 2 ]
                    Codec.typeD
                    [ ( (), { rows = [ 1 ], strings = [], specs = [], lambdas = [], vars = 1, blob = BE.encode (BE.unsignedInt8 0) } ) ]
                    |> Expect.equal (Err "damaged row")
        , test "order" <|
            \_ ->
                -- Specialization 0 has the symbol `d` and 3 has `a`.
                case written Rows.graphE { lambdas = [], calls = Just [ 0, 1, 2, 3 ] } of
                    ( item, tables ) ->
                        Load.readBuilt numbers tables Rows.graphD item
                            |> Result.map .calls
                            |> Expect.equal (Ok (Just [ 3, 2, 1, 0 ]))
        , test "members by their hashes" <|
            \_ ->
                Expect.equal
                    [ Ok [ 3, 1 ], Ok [ 3 ], Err Load.notFiled, Err Load.notFiled ]
                    [ Load.membersAt numbers [ 77, 4111222333444 ]
                    , Load.membersAt without [ 77, 4111222333444 ]
                    , Load.membersAt unfiled [ 77, 4111222333444 ]
                    , Load.membersAt unfiled [ 4111222333444, 5 ]
                    ]
        , test "a row that names a member that is not filed" <|
            \_ ->
                let
                    calling : List Int -> Mono.MonoType
                    calling members =
                        Mono.mFunction (Mono.LSet members) [ Mono.MInt ] Mono.MInt

                    -- What reading a type gives when all members are filed, when member 1 is gone and when it is not filed.
                    three : Mono.MonoType -> List (Result String Mono.MonoType)
                    three tipe =
                        case written Codec.typeE tipe of
                            ( item, tables ) ->
                                List.map (\some -> Load.readBuilt some tables Codec.typeD item) [ numbers, without, unfiled ]

                    inside : List Mono.MonoType
                    inside =
                        [ calling [ 1 ], calling [ 1, 3 ], Mono.mList (calling [ 1 ]), Mono.mFunction (Mono.LSet [ 3 ]) [ calling [ 1 ] ] Mono.MInt ]

                    beside : Mono.MonoType
                    beside =
                        Mono.mList (calling [ 2, 3 ])
                in
                Expect.equal
                    (List.map (\tipe -> [ Ok tipe, Err "damaged row", Err Load.notFiled ]) inside ++ [ [ Ok beside, Ok beside, Ok beside ] ])
                    (List.map three (inside ++ [ beside ]))
        , test "what one entry makes redundant" <|
            \_ ->
                let
                    verdicts : List LambdaHome.Verdict
                    verdicts =
                        [ LambdaHome.Proven, LambdaHome.Standard, LambdaHome.Without ]

                    all : List Rows.Said
                    all =
                        [ Rows.Carried 0, Rows.Carried 1, Rows.Carried 2, Rows.CopiedHomeless, Rows.Whole ]
                            ++ List.concatMap (\verdict -> [ Rows.Held True verdict, Rows.Held False verdict ]) verdicts

                    expected : Rows.Said -> Rows.Said -> Bool
                    expected has other =
                        case ( has, other ) of
                            ( Rows.Carried a, Rows.Carried b ) ->
                                a == b

                            ( Rows.CopiedHomeless, Rows.CopiedHomeless ) ->
                                True

                            ( Rows.Held True LambdaHome.Without, Rows.Held complete _ ) ->
                                complete

                            ( Rows.Held False LambdaHome.Without, Rows.Held _ _ ) ->
                                True

                            _ ->
                                False
                in
                List.concatMap (\has -> List.filter (\other -> Rows.absorbs has other /= expected has other) all |> List.map (Tuple.pair has)) all
                    |> Expect.equal []
        ]


{-| Expects the row that is read to be the one that was written.
-}
readsBack : (Codec.Ctx -> a -> Codec.Acc -> Codec.Acc) -> (Codec.Env -> BD.Decoder a) -> a -> Expectation
readsBack write read row =
    case written write row of
        ( item, tables ) ->
            Expect.equal (Ok row) (Load.readBuilt numbers tables read item)


written : (Codec.Ctx -> a -> Codec.Acc -> Codec.Acc) -> a -> ( Codec.Item, Codec.Tables )
written write row =
    Codec.encodeWith (write context row) (Codec.emptyTables Engine.disabledMonoKeys)


bytesOf : Bytes -> List Int
bytesOf bytes =
    BD.decode
        (BD.loop ( Bytes.width bytes, [] )
            (\( left, acc ) ->
                if left == 0 then
                    BD.succeed (BD.Done acc)

                else
                    BD.map (\b -> BD.Loop ( left - 1, b :: acc )) BD.unsignedInt8
            )
        )
        bytes
        |> Maybe.withDefault []


shorter : Bytes -> Bytes
shorter bytes =
    BD.decode (BD.bytes (Bytes.width bytes - 1)) bytes |> Maybe.withDefault bytes



-- ====== THE BUILD ======


context : Codec.Ctx
context =
    Rows.context (Dict.fromList [ ( 1, 4111222333444 ), ( 2, 3111222333444 ), ( 3, 77 ) ])
        { nextId = 4
        , mapping = Mono.specKeyMapEmpty
        , reverseMapping = Array.fromList (List.map (\text -> Just ( Mono.Global home text, Mono.MInt )) [ "d", "c", "b", "a" ])
        , countByGlobal = Kv.empty
        , symbols = Array.fromList [ "d", "c", "b", "a" ]
        , lambdaPlaces = Dict.empty
        , unfiled = Array.empty
        , unitModules = Dict.empty
        }


numbers : Load.Numbers
numbers =
    { count = 4
    , specOf = \_ -> Nothing
    , members = Dict.fromList [ ( 4111222333444, 1 ), ( 3111222333444, 2 ), ( 77, 3 ) ]
    , unfiled = Set.empty
    , closures = Dict.empty
    , holders = Dict.empty
    , nextClosure = 1000
    , nextVar = 1048576
    }


{-| The numbers of a program that does not have member 1 any more.
-}
without : Load.Numbers
without =
    { numbers | members = Dict.remove 4111222333444 numbers.members }


{-| The numbers of a build that has not filed member 1 and knows that the state file has it.
-}
unfiled : Load.Numbers
unfiled =
    { without | unfiled = Set.singleton 4111222333444 }


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "Main"



-- ====== RANDOM ROWS ======


spec : Fuzzer Mono.SpecId
spec =
    Fuzz.intRange 0 3


member : Fuzzer Int
member =
    Fuzz.intRange 1 3


small : Fuzzer (List a) -> Fuzzer (List a)
small =
    Fuzz.map (List.take 3)


many : Fuzzer a -> Fuzzer (List a)
many =
    Fuzz.list >> small


name : Fuzzer String
name =
    Fuzz.oneOfValues [ "x", "xs", "ü", "a long name" ]


type_ : Fuzzer Mono.MonoType
type_ =
    let
        level : Int -> Fuzzer Mono.MonoType
        level depth =
            if depth == 0 then
                Fuzz.oneOfValues [ Mono.MInt, Mono.MFloat, Mono.MBool, Mono.MChar, Mono.MString, Mono.MUnit ]

            else
                let
                    part : Fuzzer Mono.MonoType
                    part =
                        level (depth - 1)
                in
                Fuzz.oneOf
                    [ part
                    , Fuzz.map Mono.mList part
                    , Fuzz.map2 (\a b -> Mono.mTuple (Mono.T2 a b)) part part
                    , Fuzz.map3 (\a b c -> Mono.mTuple (Mono.T3 a b c)) part part part
                    , Fuzz.map2 (\a b -> Mono.mRecord (Dict.fromList [ ( "a", a ), ( "b", b ) ])) part part
                    , Fuzz.map (\a -> Mono.mCustom home "Wrap" [ a ]) part
                    , Fuzz.map3 (\set a b -> Mono.mFunction set [ a ] b) annotation part part
                    ]
    in
    level 3


annotation : Fuzzer Mono.LambdaSetAnno
annotation =
    Fuzz.oneOf
        [ Fuzz.map (Set.fromList >> Set.toList >> Mono.LSet) (Fuzz.map2 (::) member (many member))
        , Fuzz.map (Set.fromList >> Set.toList >> Mono.LPartial) (Fuzz.map2 (::) member (many member))
        , Fuzz.map Mono.LTop (Fuzz.intRange 0 5)
        ]


expr : Fuzzer Mono.MonoExpr
expr =
    Fuzz.oneOf
        [ Fuzz.constant Mono.MonoUnit
        , Fuzz.map2 (\specId t -> Mono.MonoVarGlobal A.zero specId t) spec type_
        , Fuzz.map2 Mono.MonoVarLocal name type_
        , Fuzz.map3 (\specId t arg -> Mono.MonoList A.zero [ Mono.MonoVarGlobal A.zero specId t, Mono.MonoVarLocal arg t ] (Mono.mList t)) spec type_ name
        ]


parameters : Fuzzer (List ( String, Mono.MonoType ))
parameters =
    many (Fuzz.pair name type_)


number : Fuzzer Int
number =
    Fuzz.oneOf [ Fuzz.intRange -3 300, Fuzz.oneOfValues [ -2147483648, 2147483647, 9007199254740000 ] ]


shape : Fuzzer Mono.CtorShape
shape =
    Fuzz.map3 Mono.CtorShape name (Fuzz.intRange 0 300) (many type_)


sourceRow : Fuzzer Rows.SourceRow
sourceRow =
    let
        via : Fuzzer RepresentationMeets.Via
        via =
            Fuzz.oneOf [ Fuzz.constant RepresentationMeets.ViaOther, Fuzz.map2 RepresentationMeets.ViaKernelAlias name name ]

        meet : Fuzzer RepresentationMeets.Meet
        meet =
            Fuzz.map5 (\a b root site from -> { a = a, b = b, root = root, spec = -1, site = site, via = from }) type_ type_ Fuzz.bool name via

        part : Fuzzer Mono.TypePart
        part =
            Fuzz.map2 (\arrow declared -> { arrow = arrow, declaredArrow = declared, vars = Set.fromList [ 0, 1 ] }) Fuzz.bool Fuzz.bool
    in
    Fuzz.map5 (\nodeType uses meets ctor homeType -> { meets = { nodeType = nodeType, uses = uses, meets = meets }, ctor = ctor, homeType = homeType })
        (Fuzz.pair type_ via)
        (many (Fuzz.pair spec type_))
        (many meet)
        (Fuzz.maybe (Fuzz.map2 (\s t -> ( home, s, t )) shape type_))
        (Fuzz.maybe (Fuzz.oneOf [ Fuzz.constant Mono.Unfixed, Fuzz.map Mono.Parts (many part) ]))


inlineRow : Fuzzer Rows.InlineRow
inlineRow =
    let
        arity : Fuzzer InlineSimplify.Arity
        arity =
            Fuzz.oneOf [ Fuzz.map InlineSimplify.Takes (Fuzz.intRange 0 9), Fuzz.map InlineSimplify.AliasOf spec, Fuzz.constant InlineSimplify.UnknownArity ]

        body : Fuzzer InlineSimplify.InlineBody
        body =
            Fuzz.map5 InlineSimplify.InlineBody parameters expr (Fuzz.maybe member) number Fuzz.bool

        loopify : Fuzzer InlineSimplify.LoopifyInfo
        loopify =
            Fuzz.map3 InlineSimplify.LoopifyInfo parameters expr (Fuzz.map Dict.fromList (many (Fuzz.pair (Fuzz.intRange 0 5) (Fuzz.intRange 0 5))))
    in
    Fuzz.map4 (\inline takes loop made -> { summary = { inline = inline, arity = takes, loopify = loop }, constructor = made })
        (Fuzz.maybe body)
        arity
        (Fuzz.maybe loopify)
        (Fuzz.maybe (Fuzz.map2 (\n fields -> { name = n, arity = fields }) name (Fuzz.intRange 0 9)))


{-| The lists are in the order in which they are read, that of the symbols and of the hashes of the members.
-}
graphRow : Fuzzer Rows.GraphRow
graphRow =
    let
        verdict : Fuzzer LambdaHome.Verdict
        verdict =
            Fuzz.oneOfValues [ LambdaHome.Proven, LambdaHome.Standard, LambdaHome.Without ]
    in
    Fuzz.map2 (\lambdas calls -> { lambdas = lambdas, calls = calls })
        (Fuzz.oneOf
            [ Fuzz.map2 (\complete v -> [ { member = 1, complete = complete, verdict = v } ]) Fuzz.bool verdict
            , Fuzz.map3 (\complete v w -> [ { member = 3, complete = complete, verdict = v }, { member = 2, complete = True, verdict = w } ]) Fuzz.bool verdict verdict
            ]
        )
        (Fuzz.maybe (Fuzz.map (Set.fromList >> Set.toList >> List.reverse) (many spec)))


optimizeRow : Fuzzer Rows.OptimizeRow
optimizeRow =
    Fuzz.map4 (\split signature own callee -> { split = split, signature = signature, own = own, callee = callee })
        Fuzz.bool
        (Fuzz.maybe (Fuzz.pair (many type_) type_))
        (Fuzz.oneOf [ Fuzz.map Ok (Fuzz.intRange 0 9), Fuzz.map Err name ])
        (Fuzz.map3 (\model root bodies -> { model = model, rootArity = root, bodyArities = bodies })
            (Fuzz.oneOfValues [ Mono.FlattenedExternal, Mono.StageCurried ])
            (Fuzz.maybe (Fuzz.intRange 0 9))
            (Fuzz.maybe (many (Fuzz.intRange 0 9)))
        )


stamp : Fuzzer Mono.CallbackStamp
stamp =
    Fuzz.oneOf
        [ Fuzz.map Mono.CallbackSpec spec
        , Fuzz.map2 Mono.CallbackPap spec (many type_)
        , Fuzz.map3 (\uid own types -> Mono.CallbackLambda (Mono.AnonymousLambda home uid) own types) (Fuzz.intRange 0 90) (Fuzz.maybe spec) (many type_)
        ]


closuresRow : Fuzzer Rows.ClosuresRow
closuresRow =
    let
        group : Fuzzer Instances.LayoutGroup
        group =
            Fuzz.map5
                (\types uid own unanimous count ->
                    { rep =
                        { lambdaId = Mono.AnonymousLambda home uid
                        , captureTypes = types
                        , captureNames = List.map (\_ -> "c") types
                        , paramTypes = types
                        , returnType = Mono.MInt
                        , print = \() -> Reads.known { text = "", types = [] }
                        , topLevelSpec = own
                        }
                    , paramCount = List.length types
                    , unanimous = unanimous
                    , charFree = not unanimous
                    , multi = count > 1
                    , fpUnanimous = unanimous
                    , repPrint = Nothing
                    , count = count
                    }
                )
                (many type_)
                (Fuzz.intRange 0 90)
                (Fuzz.maybe spec)
                Fuzz.bool
                (Fuzz.intRange 1 9)

        copy : Fuzzer Instances.Copy
        copy =
            Fuzz.map5 (\m homeless params result captures -> { member = m, homeless = homeless, params = params, result = result, captures = captures })
                member
                Fuzz.bool
                (many type_)
                type_
                (many (Fuzz.pair (Fuzz.maybe name) type_))
    in
    Fuzz.map5 (\homed copies adopted closures given -> { instances = { homed = homed, copies = copies, adopted = adopted }, closures = closures, stamp = given })
        (many (Fuzz.map3 (\m key groups -> ( m, Dict.singleton key groups )) member name (many group)))
        (many copy)
        (many (Fuzz.map2 (\m uid -> ( m, Mono.AnonymousLambda home uid )) member (Fuzz.intRange 0 90)))
        (many (Fuzz.pair member (Fuzz.intRange 0 9)))
        (Fuzz.maybe stamp)


constructor : Fuzzer SpecFacts.Constructor
constructor =
    Fuzz.oneOf
        [ Fuzz.map SpecFacts.Enum (Fuzz.intRange 0 300)
        , Fuzz.map2 (SpecFacts.Ctor home) shape type_
        ]


emitRow : Fuzzer Rows.EmitRow
emitRow =
    Fuzz.map5 (\signature made copyable thunkBody body -> { signature = signature, constructor = made, copyable = copyable, thunkBody = thunkBody, body = body })
        (Fuzz.map3 (\params result boxes -> { paramTypes = params, returnType = result, evaluatorBoxesAll = boxes }) (many type_) type_ Fuzz.bool)
        (Fuzz.maybe constructor)
        Fuzz.bool
        (Fuzz.maybe expr)
        (Fuzz.maybe (Fuzz.pair parameters expr))


{-| The rows of `$sret`, `$psplit` and `$hashed` workers are made only by their passes. Whole programs test these.
-}
chainRow : Fuzzer Rows.ChainRow
chainRow =
    let
        ask : Fuzzer ConstThunks.Ask
        ask =
            Fuzz.oneOf [ Fuzz.map ConstThunks.Constant spec, Fuzz.map3 ConstThunks.PureCall spec (many type_) type_ ]

        hint : Fuzzer ListTemplate.Hint
        hint =
            Fuzz.oneOf
                [ Fuzz.map2 ListTemplate.Applied (Fuzz.intRange 0 5) stamp
                , Fuzz.map ListTemplate.Passed stamp
                , Fuzz.map2 ListTemplate.Into spec (many (Fuzz.intRange 0 5))
                ]
    in
    Fuzz.map4 (\made stamped thunk listTemplate -> { constructor = made, stamp = stamped, structReturn = Nothing, paramSplit = Nothing, thunk = thunk, hashed = Nothing, listTemplate = listTemplate })
        (Fuzz.maybe constructor)
        (Fuzz.maybe stamp)
        (Fuzz.maybe (many ask))
        (Fuzz.maybe (Fuzz.map3 (\params elem hints -> { params = params, resultElem = elem, hints = hints }) (many type_) (Fuzz.intRange 0 9) (many (many hint))))
