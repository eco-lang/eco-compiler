module Compiler.IR.InterfaceAskedPartTest exposing (suite)

{-| Tests what `Compiler.IR.Canonical.Interface.askedPart` keeps of an interface
(CANON\_007).

An importer is compiled against the asked part and is reused while it stays the
same, so the part must hold everything a use of a name can depend on, and should
hold nothing more. A case therefore gives an interface before and after an edit
and says whether the part that is asked for differs. The encoded parts are
compared, since a build compares hashes of those. A few cases look at what a part
holds.

-}

import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Index as Index
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Source.Binop as Binop
import Dict
import Eco.Hash
import Expect
import Test exposing (Test)


{-| All the cases.
-}
suite : Test
suite =
    Test.describe "The part of an interface that an importer asks for (CANON_007)"
        [ Test.describe "values" valueCases
        , Test.describe "aliases" aliasCases
        , Test.describe "custom types" unionCases
        , Test.describe "operators" operatorCases
        , Test.describe "all together" wholeCases
        ]



-- ====== BUILDING INTERFACES ======


{-| An interface of `elm/core` with nothing in it.
-}
empty : I.InterfaceData
empty =
    { home = Pkg.core, values = Dict.empty, unions = Dict.empty, aliases = Dict.empty, binops = Dict.empty }


{-| No names. Cases update it.
-}
none : I.Asked
none =
    I.nothingAsked


{-| The type `Int`.
-}
int : Can.Type Name
int =
    Can.TType ModuleName.basics "Int" []


{-| The type `Float`.
-}
float : Can.Type Name
float =
    Can.TType ModuleName.basics "Float" []


{-| The annotation of a type that is written with one variable.
-}
forall : Name -> Can.Type Name -> Can.Annotation Name
forall var tipe =
    Can.Forall (Dict.singleton var ()) tipe


{-| The annotation of a type without variables.
-}
mono : Can.Type Name -> Can.Annotation Name
mono =
    Can.Forall Dict.empty


{-| A custom type with the given parameters and constructors.
-}
union : List Name -> List ( Name, List (Can.Type Name) ) -> Can.Union
union vars ctors =
    Can.Union
        { vars = vars
        , alts =
            Index.indexedMap
                (\i ( name, args ) -> Can.Ctor { name = name, index = i, numArgs = List.length args, args = args })
                ctors
        , numAlts = List.length ctors
        , opts =
            if List.all (Tuple.second >> List.isEmpty) ctors then
                Can.Enum

            else
                Can.Normal
        }


{-| A record alias with fields of the given types.
-}
record : List ( Name, Can.Type Name ) -> Can.Alias
record fields =
    Can.Alias [] (Can.TRecord (Dict.fromList (List.indexedMap (\i ( name, tipe ) -> ( name, Can.FieldType i tipe )) fields)) Nothing)


{-| An operator with the fields that a case leaves alone.
-}
operator : I.BinopData
operator =
    { name = "plus", annotation = mono int, associativity = Binop.Left, precedence = 6 }



-- ====== CHECKS ======


{-| The encoded part of an interface that `names` asks for.
-}
part : I.Asked -> I.InterfaceData -> String
part names data =
    I.askedPart names (I.Interface data)
        |> I.interfaceEncoder
        |> Bytes.Encode.encode
        |> Eco.Hash.bytes128


{-| The part of `before` and that of `after` are the same.
-}
same : String -> I.Asked -> I.InterfaceData -> I.InterfaceData -> Test
same title names before after =
    Test.test title <|
        \_ -> part names after |> Expect.equal (part names before)


{-| The part of `before` and that of `after` differ.
-}
differs : String -> I.Asked -> I.InterfaceData -> I.InterfaceData -> Test
differs title names before after =
    Test.test title <|
        \_ -> part names after |> Expect.notEqual (part names before)



-- ====== CASES ======


{-| Values are compared by their whole annotation.
-}
valueCases : List Test
valueCases =
    let
        with values =
            { empty | values = Dict.fromList values }

        asksX =
            { none | values = [ "x" ] }
    in
    [ same "another value is added" asksX (with [ ( "x", mono int ) ]) (with [ ( "x", mono int ), ( "y", mono int ) ])
    , same "another value has another type" asksX (with [ ( "x", mono int ), ( "y", mono int ) ]) (with [ ( "x", mono int ), ( "y", mono float ) ])
    , differs "the value has another type" asksX (with [ ( "x", mono int ) ]) (with [ ( "x", mono float ) ])
    , differs "its type variable has another name" asksX (with [ ( "x", forall "a" (Can.TVar "a") ) ]) (with [ ( "x", forall "number" (Can.TVar "number") ) ])
    , differs "the value appears" asksX (with []) (with [ ( "x", mono int ) ])
    , same "a value of that name is asked for only as a type" { none | types = [ "x" ] } (with []) (with [ ( "x", mono int ) ])
    ]


{-| Aliases are kept whole.
-}
aliasCases : List Test
aliasCases =
    let
        with alias_ =
            { empty | aliases = Dict.singleton "R" alias_ }

        before =
            with (I.PublicAlias (record [ ( "x", int ) ]))

        after =
            with (I.PublicAlias (record [ ( "x", int ), ( "y", int ) ]))
    in
    [ differs "asked as a type" { none | types = [ "R" ] } before after
    , differs "asked as a constructor" { none | ctors = [ "R" ] } before after
    , differs "listed as R(..), which is an error" { none | openTypes = [ "R" ] } before after
    , differs "with its parameters" { none | types = [ "R" ] } (with (I.PublicAlias (Can.Alias [ "a" ] int))) (with (I.PublicAlias (Can.Alias [ "a", "b" ] int)))
    , same "not asked for" { none | types = [ "S" ], values = [ "R" ] } before after
    , same "private" { none | types = [ "R" ], ctors = [ "R" ] } empty (with (I.PrivateAlias (record [ ( "x", int ) ])))
    , differs "made public" { none | types = [ "R" ] } (with (I.PrivateAlias (record [ ( "x", int ) ]))) before
    ]


{-| A custom type is kept whole only for a use of its constructors.
-}
unionCases : List Test
unionCases =
    let
        with tagged =
            { empty | unions = Dict.singleton "T" tagged }

        one =
            union [ "a" ] [ ( "A", [ int ] ) ]

        two =
            union [ "a" ] [ ( "A", [ int ] ), ( "B", [] ) ]

        enumT =
            union [ "a" ] [ ( "T", [] ) ]

        enumT2 =
            union [ "a" ] [ ( "T", [ int ] ), ( "B", [] ) ]
    in
    [ same "open, asked as a type: a new constructor" { none | types = [ "T" ] } (with (I.OpenUnion one)) (with (I.OpenUnion two))
    , same "the same, with a constructor of the type's name and other opts" { none | types = [ "T" ] } (with (I.OpenUnion enumT)) (with (I.OpenUnion enumT2))
    , differs "asked as a type: a new parameter" { none | types = [ "T" ] } (with (I.OpenUnion one)) (with (I.OpenUnion (union [ "a", "b" ] [ ( "A", [ int ] ) ])))
    , differs "a constructor is asked for: another one is new" { none | ctors = [ "A" ] } (with (I.OpenUnion one)) (with (I.OpenUnion two))
    , differs "a constructor of the type's name is asked for" { none | ctors = [ "T" ] } (with (I.OpenUnion enumT)) (with (I.OpenUnion enumT2))
    , differs "a constructor that is asked for appears" { none | ctors = [ "B" ] } (with (I.OpenUnion one)) (with (I.OpenUnion two))
    , differs "listed as T(..)" { none | openTypes = [ "T" ] } (with (I.OpenUnion one)) (with (I.OpenUnion two))
    , same "listed as T(..), but its constructors are not exposed" { none | openTypes = [ "T" ] } (with (I.ClosedUnion one)) (with (I.ClosedUnion two))
    , differs "listed as T(..), and its constructors become exposed" { none | openTypes = [ "T" ] } (with (I.ClosedUnion one)) (with (I.OpenUnion one))
    , same "asked as a type, and its constructors become exposed" { none | types = [ "T" ] } (with (I.ClosedUnion one)) (with (I.OpenUnion one))
    , same "closed, and a constructor of that name is asked for" { none | ctors = [ "A" ] } empty (with (I.ClosedUnion one))
    , same "private, whatever is asked for" { none | types = [ "T" ], openTypes = [ "T" ], ctors = [ "A" ] } empty (with (I.PrivateUnion one))
    , same "not asked for" { none | types = [ "U" ], ctors = [ "C" ], values = [ "T" ] } empty (with (I.OpenUnion one))
    , Test.test "asked as a type, it has parameters and no constructors" <|
        \_ ->
            I.askedPart { none | types = [ "T" ] } (I.Interface (with (I.OpenUnion enumT)))
                |> Expect.equal (I.Interface (with (I.ClosedUnion (Can.Union { vars = [ "a" ], alts = [], numAlts = 0, opts = Can.Normal }))))
    , Test.test "with a constructor asked for, it is whole" <|
        \_ ->
            I.askedPart { none | types = [ "T" ], ctors = [ "B" ] } (I.Interface (with (I.OpenUnion two)))
                |> Expect.equal (I.Interface (with (I.OpenUnion two)))
    ]


{-| Every field of an operator counts.
-}
operatorCases : List Test
operatorCases =
    let
        with data =
            { empty | binops = Dict.singleton "+++" (I.Binop data) }

        asksIt =
            { none | ops = [ "+++" ] }
    in
    [ differs "its function" asksIt (with operator) (with { operator | name = "add" })
    , differs "its annotation" asksIt (with operator) (with { operator | annotation = mono float })
    , differs "its associativity" asksIt (with operator) (with { operator | associativity = Binop.Right })
    , differs "its precedence" asksIt (with operator) (with { operator | precedence = 7 })
    , differs "it appears" asksIt empty (with operator)
    , same "not asked for" { none | ops = [ "***" ], values = [ "plus", "+++" ] } empty (with operator)
    ]


{-| The package, an import that is asked for nothing, and the codec of the names.
-}
wholeCases : List Test
wholeCases =
    let
        full =
            { home = Pkg.core
            , values = Dict.singleton "x" (mono int)
            , unions = Dict.singleton "T" (I.OpenUnion (union [] [ ( "A", [] ) ]))
            , aliases = Dict.singleton "R" (I.PublicAlias (record [ ( "x", int ) ]))
            , binops = Dict.singleton "+++" (I.Binop operator)
            }

        names =
            { values = [ "x", "y" ], types = [ "R" ], ctors = [ "A" ], openTypes = [ "T", "U" ], ops = [ "+++" ] }
    in
    [ Test.test "asked for nothing, only the package is left" <|
        \_ -> I.askedPart none (I.Interface full) |> Expect.equal (I.Interface empty)
    , differs "the package counts even then" none full { full | home = Pkg.bytes }
    , Test.test "asked for everything, the interface is whole" <|
        \_ -> I.askedPart names (I.Interface full) |> Expect.equal (I.Interface full)
    , Test.test "the names are decoded as they were encoded" <|
        \_ -> Bytes.Decode.decode I.askedDecoder (Bytes.Encode.encode (I.askedEncoder names)) |> Expect.equal (Just names)
    ]
